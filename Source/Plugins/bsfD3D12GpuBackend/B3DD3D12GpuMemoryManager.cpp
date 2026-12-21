//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DD3D12GpuMemoryManager.h"
#include "B3DD3D12GpuDevice.h"
#include "B3DD3D12GpuBuffer.h"
#include "B3DD3D12Texture.h"
#include "B3DD3D12Utility.h"
#include "GpuBackend/B3DGpuBackend.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "GpuBackend/B3DGpuDeviceCapabilities.h"
#include "GpuBackend/Allocators/B3DGpuTransientHeapPool.h"
#include "GpuBackend/Allocators/B3DGpuPagePool.h"
#include "Image/B3DTexture.h"

using namespace b3d;
using namespace b3d::render;

namespace
{
	/** Returns true if heaps of @p heapClass hold buffers. */
	bool IsBufferHeapClass(D3D12HeapClass heapClass)
	{
		switch(heapClass)
		{
		case D3D12HeapClass::DefaultBuffer:
		case D3D12HeapClass::GpuUploadBuffer:
		case D3D12HeapClass::GpuUploadOrDefaultBuffer:
		case D3D12HeapClass::CustomWriteBackBuffer:
		case D3D12HeapClass::CustomWriteCombineBuffer:
			return true;
		default:
			return false;
		}
	}
} // namespace

#if B3D_BUILD_TYPE_DEVELOPMENT
namespace b3d
{
	static TConfigVariable<bool> gD3D12TightAlignment("d3d12.TightAlignment",
		"Use tight alignment for buffers on devices that support it. Disabling it runs the buffer placement of devices without "
		"tight alignment. Development builds only.", true, ConfigVariableFlag::ReadOnly);
} // namespace b3d
#endif

D3D12GpuMemoryManager::D3D12GpuMemoryManager(D3D12GpuDevice& device, IGpuCompletionTracker& frameCompletionTracker)
	: mDevice(device)
{
	// Older runtimes fail the query, which counts as unsupported
	D3D12_FEATURE_DATA_TIGHT_ALIGNMENT tightAlignment = {};
	if(SUCCEEDED(device.GetD3D12Device()->CheckFeatureSupport(D3D12_FEATURE_D3D12_TIGHT_ALIGNMENT, &tightAlignment, sizeof(tightAlignment))))
		mIsTightAlignmentSupported = tightAlignment.SupportTier >= D3D12_TIGHT_ALIGNMENT_TIER_1;

	if(!mIsTightAlignmentSupported)
	{
		B3D_LOG(Warning, LogRenderBackend, "D3D12: The device doesn't support tight resource alignment, so every buffer takes at least 64 KiB of "
			"GPU memory. A newer graphics driver can add support.");
	}

#if B3D_BUILD_TYPE_DEVELOPMENT
	mIsTightAlignmentSupported = mIsTightAlignmentSupported && gD3D12TightAlignment.Get();
#endif

	// Heaps are custom heaps, in the memory of a heap type on this adapter. Unlike upload and readback heaps, custom heaps in their
	// memory are both read and written by GPU copies.
	const auto fnGetHeapMemory = [&device](D3D12_HEAP_TYPE heapType)
	{
		const D3D12_HEAP_PROPERTIES heapProperties = device.GetD3D12Device()->GetCustomHeapProperties(0, heapType);
		return D3D12HeapMemory(heapProperties.CPUPageProperty, heapProperties.MemoryPoolPreference);
	};

	mDefaultHeapMemory = fnGetHeapMemory(D3D12_HEAP_TYPE_DEFAULT);
	mGpuUploadHeapMemory = fnGetHeapMemory(D3D12_HEAP_TYPE_GPU_UPLOAD);
	mUploadHeapMemory = fnGetHeapMemory(D3D12_HEAP_TYPE_UPLOAD);
	mReadbackHeapMemory = fnGetHeapMemory(D3D12_HEAP_TYPE_READBACK);

	const GpuDeviceCapabilities& capabilities = device.GetCapabilities();
	DXGI_ADAPTER_DESC3 adapterDescription;
	if(SUCCEEDED(device.GetDXGIAdapter()->GetDesc3(&adapterDescription)))
	{
		// Shared system memory belongs to the local segment on unified adapters only.
		u64 capacity = adapterDescription.DedicatedVideoMemory + adapterDescription.DedicatedSystemMemory;
		if(capabilities.HasCapability(RSC_UNIFIED_MEMORY))
			capacity += adapterDescription.SharedSystemMemory;

		if(capacity > 0)
			mDeviceMemoryCapacity = capacity;
	}

	// GPU memory of a discrete GPU is mappable at full speed through GPU upload heaps, which need Resizable BAR. With unified memory it
	// depends on cache coherence.
	if(capabilities.HasCapability(RSC_UNIFIED_MEMORY))
	{
		// The device reports unified memory only if the query succeeds
		D3D12_FEATURE_DATA_ARCHITECTURE1 architecture = {};
		device.GetD3D12Device()->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE1, &architecture, sizeof(architecture));

		// GPU memory is mappable in custom heaps when the GPU reads CPU-cached memory at full speed (CacheCoherentUMA). Elsewhere (AMD) the GPU
		// reads every CPU-visible heap more slowly than default heaps. Without cache coherence, the CPU writes mapped GPU memory uncached, as
		// it writes upload heaps.
		mHasFullSpeedMappableGpuMemory = architecture.CacheCoherentUMA || gGpuForceDirectGpuBufferWrites.Get();

		B3D_LOG(Info, LogRenderBackend, "D3D12: Unified memory is {0}cache coherent, so buffers in GpuBufferMemory::Device memory are {1}.",
			architecture.CacheCoherentUMA ? "" : "not ", mHasFullSpeedMappableGpuMemory ? "mapped" : "updated through staging buffers");
	}
	else
		mHasFullSpeedMappableGpuMemory = capabilities.HasCapability(RSC_RESIZABLE_BAR);

	mHeapBackend = B3DMakeUnique<D3D12HeapBackend>(device);

	// Transient buffers and textures share one pool, so they share memory. A buffer in the pool is a placed resource, which
	// without tight alignment occupies a multiple of 64 KB at a 64 KB aligned offset.
	TGpuTransientHeapPool<D3D12HeapBackend>::Configuration transientConfiguration;
	transientConfiguration.HeapCreateInformation.Memory = mDefaultHeapMemory;
	transientConfiguration.HeapCreateInformation.Flags = D3D12_HEAP_FLAG_ALLOW_ALL_BUFFERS_AND_TEXTURES;
	transientConfiguration.HeapCreateInformation.Alignment = D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT;
	transientConfiguration.Granularity = mIsTightAlignmentSupported ? 1 : D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
	transientConfiguration.CompletionTracker = &frameCompletionTracker;
	mTransientHeapPool = AddTransientHeapPool(B3DMakeUnique<TGpuTransientHeapPool<D3D12HeapBackend>>(mHeapBackend.get(), transientConfiguration));

	// Pages of virtual buffers and textures share one pool
	if(capabilities.HasCapability(RSC_VIRTUAL_BUFFERS))
	{
		TGpuPagePool<D3D12HeapBackend>::Configuration pageConfiguration;
		pageConfiguration.HeapCreateInformation.Memory = mDefaultHeapMemory;
		pageConfiguration.HeapCreateInformation.Flags = D3D12_HEAP_FLAG_ALLOW_ALL_BUFFERS_AND_TEXTURES;
		pageConfiguration.CompletionTracker = &frameCompletionTracker;
		pageConfiguration.MaxEmptyHeapCount = 1;

		mPagePool = AddPagePool(B3DMakeUnique<TGpuPagePool<D3D12HeapBackend>>(mHeapBackend.get(), pageConfiguration));
	}
}

D3D12GpuMemoryManager::~D3D12GpuMemoryManager()
{
	// Transient resources are destroyed with the GpuWorkContexts that cache them, before the device
	DestroyPools();

	// Allocators and scratch page pools own the native heaps, so destroy them before their heap backend
	for(TUnique<GpuMemoryAllocator>& allocator : mGpuMemoryAllocators)
	{
		if(allocator != nullptr)
		{
			allocator->ReclaimUnused(true);
			allocator.reset();
		}
	}

	for(TUnique<LinearPagePool>& pagePool : mLinearPagePools)
		pagePool.reset();

	mHeapBackend.reset();
}

GpuMemoryRequirements D3D12GpuMemoryManager::GetMemoryRequirements(const TextureCreateInformation& createInformation) const
{
	GpuMemoryRequirements output;

	D3D12_RESOURCE_DESC resourceDesc;
	DXGI_FORMAT viewFormat;
	if(!D3D12Texture::BuildResourceDescription(TextureProperties(createInformation), resourceDesc, viewFormat))
	{
		output.MemoryType = GpuMemoryType::Unsupported();
		return output;
	}

	const D3D12_RESOURCE_ALLOCATION_INFO allocationInfo = mDevice.GetD3D12Device()->GetResourceAllocationInfo(0, 1, &resourceDesc);
	if(allocationInfo.SizeInBytes == UINT64_MAX)
	{
		B3D_LOG(Error, LogRenderBackend, "D3D12: Unsupported texture configuration (type={0}, format={1}, usage={2}).", (u32)createInformation.Type, (u32)createInformation.Format, (u32)createInformation.Usage);
		output.MemoryType = GpuMemoryType::Unsupported();
		return output;
	}

	output.MemoryType = ToGpuMemoryType(GetTextureHeapClass(resourceDesc));
	output.Size = allocationInfo.SizeInBytes;
	output.Alignment = allocationInfo.Alignment;
	return output;
}

GpuMemoryRequirements D3D12GpuMemoryManager::GetMemoryRequirements(const GpuBufferCreateInformation& createInformation) const
{
	GpuMemoryRequirements output;

	// Reserved resources can't use tight alignment
	const bool isVirtual = createInformation.Flags.IsSet(GpuBufferFlag::Virtual);
	const u32 resourceSize = D3D12GpuBuffer::GetResourceSize(createInformation, b3d::GpuBuffer::CalculateTotalBufferSize(createInformation, mDevice));
	const D3D12_RESOURCE_DESC resourceDescription = D3D12GpuBuffer::GetResourceDescription(resourceSize, D3D12Utility::GetBufferResourceFlags(createInformation.Flags),
		mIsTightAlignmentSupported && !isVirtual);

	const D3D12_RESOURCE_ALLOCATION_INFO allocationInfo = mDevice.GetD3D12Device()->GetResourceAllocationInfo(0, 1, &resourceDescription);
	if(allocationInfo.SizeInBytes == UINT64_MAX)
	{
		B3D_LOG(Error, LogRenderBackend, "D3D12: Unsupported buffer configuration (type={0}, memory={1}, flags={2}).", (u32)createInformation.Type,
			(u32)createInformation.Memory, (u32)createInformation.Flags);
		output.MemoryType = GpuMemoryType::Unsupported();
		return output;
	}

	// Views can need more alignment than the resource: a constant buffer view's address must be 256-byte aligned
	u64 viewAlignment = createInformation.Type == GpuBufferType::Uniform ? D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT : D3D12_RAW_UAV_SRV_BYTE_ALIGNMENT;

	// Acceleration structure builds can use any GPU-only structured storage buffer with unordered access as scratch memory, whose address
	// must be a multiple of the scratch alignment
	const bool isScratchCapable = createInformation.Type == GpuBufferType::StructuredStorage && createInformation.Flags.IsSet(GpuBufferFlag::GpuWrite) &&
		createInformation.Memory == GpuBufferMemory::Device;
	if(isScratchCapable && mDevice.GetCapabilities().HasCapability(RSC_ACCELERATION_STRUCTURES))
		viewAlignment = std::max(viewAlignment, (u64)mDevice.GetCapabilities().RayTracing.ScratchOffsetAlignment);

	// Serializations write, and deserializations read, serialized acceleration structures at aligned addresses
	// TODO - Every buffer that can hold serialized data pays for this alignment, though few ever do. If the overhead proves too large, align only
	// buffers created with a separate flag for serialization data.
	const bool isSerializationCapable = isScratchCapable || (createInformation.Type == GpuBufferType::StructuredStorage && createInformation.Flags.IsSet(GpuBufferFlag::AccelerationStructureInput));
	if(isSerializationCapable && mDevice.GetCapabilities().HasCapability(RSC_ACCELERATION_STRUCTURES))
		viewAlignment = std::max(viewAlignment, (u64)mDevice.GetCapabilities().RayTracing.SerializedDataAlignment);

	output.MemoryType = ToGpuMemoryType(GetBufferHeapClass(createInformation.Type, createInformation.Memory, createInformation.Flags));
	output.Size = allocationInfo.SizeInBytes;
	output.Alignment = std::max(allocationInfo.Alignment, viewAlignment);
	return output;
}

TOptional<u64> D3D12GpuMemoryManager::GetDeviceMemoryUsage() const
{
	DXGI_QUERY_VIDEO_MEMORY_INFO information;
	if(FAILED(mDevice.GetDXGIAdapter()->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &information)))
		return std::nullopt;

	return information.CurrentUsage;
}

IGpuAllocator& D3D12GpuMemoryManager::GetPersistentAllocator(GpuMemoryType memoryType)
{
	return GetOrCreateGpuMemoryAllocator(ToD3D12HeapClass(memoryType));
}

void D3D12GpuMemoryManager::GetPersistentAllocators(TArray<IGpuAllocator*>& outAllocators)
{
	Lock lock(mGpuMemoryAllocatorMutex);
	for(const TUnique<GpuMemoryAllocator>& allocator : mGpuMemoryAllocators)
	{
		if(allocator != nullptr)
			outAllocators.Add(allocator.get());
	}
}

TUnique<IGpuAllocator> D3D12GpuMemoryManager::CreateScratchAllocator(GpuMemoryType memoryType, IGpuCompletionTracker& completionTracker, GpuScratchAllocatorFlags flags)
{
	// Scratch allocations are only supported for buffers
	const D3D12HeapClass heapClass = ToD3D12HeapClass(memoryType);
	if(!IsBufferHeapClass(heapClass))
		return nullptr;

	LinearPagePool& pagePool = GetOrCreateLinearPagePool(heapClass);

	ScratchAllocator::Configuration configuration;
	configuration.PageSize = pagePool.GetPageSize();
	configuration.HeapCreateInfo = GetHeapCreateInformation(heapClass);

	if(flags.IsSet(GpuScratchAllocatorFlag::ThreadSafe))
		return B3DMakeUnique<ThreadSafeScratchAllocator>(mHeapBackend.get(), &completionTracker, configuration, &pagePool);

	return B3DMakeUnique<ScratchAllocator>(mHeapBackend.get(), &completionTracker, configuration, &pagePool);
}

IGpuTransientHeapPool* D3D12GpuMemoryManager::GetTransientHeapPool(GpuMemoryType memoryType)
{
	switch(ToD3D12HeapClass(memoryType))
	{
	case D3D12HeapClass::DefaultTexture:
	case D3D12HeapClass::DefaultMsaaTexture:
	case D3D12HeapClass::DefaultRenderTargetTexture:
	case D3D12HeapClass::DefaultMsaaRenderTargetTexture:
	case D3D12HeapClass::DefaultBuffer:
	case D3D12HeapClass::GpuUploadOrDefaultBuffer:
	case D3D12HeapClass::CustomWriteBackBuffer:
	case D3D12HeapClass::CustomWriteCombineBuffer:
		return mTransientHeapPool;
	default:
		B3D_ASSERT(false && "Only buffers in GPU memory (GpuBufferMemory::Device) can be transient.");
		return nullptr;
	}
}

IGpuPagePool* D3D12GpuMemoryManager::GetPagePool(GpuMemoryType memoryType)
{
	// Pages of virtual buffers and textures share one pool
	switch(ToD3D12HeapClass(memoryType))
	{
	case D3D12HeapClass::DefaultBuffer:
	case D3D12HeapClass::DefaultTexture:
		return mPagePool;
	default:
		return nullptr;
	}
}

D3D12HeapClass D3D12GpuMemoryManager::GetBufferHeapClass(GpuBufferType type, GpuBufferMemory memory, GpuBufferFlags flags) const
{
	// Mapped system memory is in a class of its CPU page property. The memory of upload heaps, and of GPU upload heaps on unified memory,
	// is write-back on cache-coherent unified memory, and write-combined elsewhere.
	const auto fnGetMappedSystemMemoryClass = [](const D3D12HeapMemory& heapMemory)
	{
		return heapMemory.CpuPageProperty == D3D12_CPU_PAGE_PROPERTY_WRITE_BACK ? D3D12HeapClass::CustomWriteBackBuffer : D3D12HeapClass::CustomWriteCombineBuffer;
	};

	switch(type)
	{
	case GpuBufferType::StagingWrite:
		return memory == GpuBufferMemory::MappedCached ? D3D12HeapClass::CustomWriteBackBuffer : fnGetMappedSystemMemoryClass(mUploadHeapMemory);
	case GpuBufferType::StagingRead:
		return fnGetMappedSystemMemoryClass(mReadbackHeapMemory);
	default:
		break;
	}

	// Pages of virtual buffers come from the page pool (see GetPagePool())
	if(flags.IsSet(GpuBufferFlag::Virtual))
		return D3D12HeapClass::DefaultBuffer;

	// Unified memory is system memory, which never falls back
	const bool isUnified = mDevice.GetCapabilities().HasCapability(RSC_UNIFIED_MEMORY);
	switch(GpuBackendUtility::GetBufferPlacement(memory, flags, mHasFullSpeedMappableGpuMemory))
	{
	case GpuBufferPlacement::MappedGpuOrUnmapped:
		return isUnified ? fnGetMappedSystemMemoryClass(mGpuUploadHeapMemory) : D3D12HeapClass::GpuUploadOrDefaultBuffer;
	case GpuBufferPlacement::MappedGpuOrSystem:
		return isUnified ? fnGetMappedSystemMemoryClass(mGpuUploadHeapMemory) : D3D12HeapClass::GpuUploadBuffer;
	case GpuBufferPlacement::MappedSystem:
		return fnGetMappedSystemMemoryClass(mUploadHeapMemory);
	case GpuBufferPlacement::MappedCached:
		return D3D12HeapClass::CustomWriteBackBuffer;
	default:
		return D3D12HeapClass::DefaultBuffer;
	}
}

D3D12HeapClass D3D12GpuMemoryManager::GetTextureHeapClass(const D3D12_RESOURCE_DESC& resourceDesc)
{
	const bool isRenderTarget = (resourceDesc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) != 0;
	if(isRenderTarget)
		return resourceDesc.SampleDesc.Count > 1 ? D3D12HeapClass::DefaultMsaaRenderTargetTexture : D3D12HeapClass::DefaultRenderTargetTexture;

	return resourceDesc.SampleDesc.Count > 1 ? D3D12HeapClass::DefaultMsaaTexture : D3D12HeapClass::DefaultTexture;
}

D3D12HeapCreateInformation D3D12GpuMemoryManager::GetHeapCreateInformation(D3D12HeapClass heapClass) const
{
	D3D12HeapCreateInformation output;
	output.Memory = mDefaultHeapMemory;
	output.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;

	switch(heapClass)
	{
	case D3D12HeapClass::DefaultBuffer:
		break;
	case D3D12HeapClass::DefaultTexture:
		output.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
		break;
	case D3D12HeapClass::DefaultMsaaTexture:
		output.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
		output.Alignment = D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT;
		break;
	case D3D12HeapClass::DefaultRenderTargetTexture:
		output.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES;
		break;
	case D3D12HeapClass::DefaultMsaaRenderTargetTexture:
		output.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES;
		output.Alignment = D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT;
		break;
	case D3D12HeapClass::GpuUploadBuffer:
		output.Memory = mGpuUploadHeapMemory;
		output.FallbackMemory = mUploadHeapMemory;
		break;
	case D3D12HeapClass::GpuUploadOrDefaultBuffer:
		output.Memory = mGpuUploadHeapMemory;
		output.FallbackMemory = mDefaultHeapMemory;
		break;
	case D3D12HeapClass::CustomWriteBackBuffer:
		output.Memory = D3D12HeapMemory(D3D12_CPU_PAGE_PROPERTY_WRITE_BACK, D3D12_MEMORY_POOL_L0);
		break;
	case D3D12HeapClass::CustomWriteCombineBuffer:
		output.Memory = D3D12HeapMemory(D3D12_CPU_PAGE_PROPERTY_WRITE_COMBINE, D3D12_MEMORY_POOL_L0);
		break;
	case D3D12HeapClass::AccelerationStructure:
		// D3D12 places structures in default heaps or custom heaps with their properties, but for resources with the structure flag the runtime
		// checks the memory pool of custom heaps backwards (measured on Agility SDK 1.619.4: it requires L0 on discrete GPUs and L1 on unified
		// memory, where L1 is invalid; 1.620.2 is the same). 1.618.3 fixed this only for resources created in the structure state. Default heaps
		// work everywhere.
		output.Type = D3D12_HEAP_TYPE_DEFAULT;
		break;
	default:
		B3D_ASSERT(false && "Invalid D3D12 heap class.");
		break;
	}

	return output;
}

D3D12GpuMemoryManager::GpuMemoryAllocator& D3D12GpuMemoryManager::GetOrCreateGpuMemoryAllocator(D3D12HeapClass heapClass)
{
	B3D_ASSERT(heapClass < D3D12HeapClass::Count);

	Lock lock(mGpuMemoryAllocatorMutex);
	TUnique<GpuMemoryAllocator>& slot = mGpuMemoryAllocators[(u32)heapClass];
	if(slot != nullptr)
		return *slot;

	GpuMemoryAllocator::Configuration configuration;
	configuration.HeapCreateInfo = GetHeapCreateInformation(heapClass);

	// Mapped memory and structures hold less, since mostly small buffers the CPU writes, and few structures, are in them
	const bool isMapped = configuration.HeapCreateInfo.Memory.CpuPageProperty != D3D12_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
	const bool isSmall = isMapped || heapClass == D3D12HeapClass::AccelerationStructure;
	configuration.InitialHeapSize = isSmall ? 16ull * 1024 * 1024 : 64ull * 1024 * 1024;
	configuration.MaxHeapSize = 256ull * 1024 * 1024;
	configuration.GrowthFactor = 2;
	configuration.MaxEmptyHeapCount = 1;
	configuration.MinAllocationSize = 16;
	configuration.DeferralMode = GpuAllocatorFreeDeferralMode::ResourceLifecycle;

	slot = B3DMakeUnique<GpuMemoryAllocator>(mHeapBackend.get(), nullptr, configuration);
	return *slot;
}

D3D12GpuMemoryManager::LinearPagePool& D3D12GpuMemoryManager::GetOrCreateLinearPagePool(D3D12HeapClass heapClass)
{
	B3D_ASSERT(IsBufferHeapClass(heapClass));

	Lock lock(mGpuMemoryAllocatorMutex);
	TUnique<LinearPagePool>& slot = mLinearPagePools[(u32)heapClass];
	if(slot != nullptr)
		return *slot;

	LinearPagePool::Configuration configuration;
	configuration.PageSize = heapClass == D3D12HeapClass::DefaultBuffer ? 8ull * 1024 * 1024 : 4ull * 1024 * 1024;
	configuration.MaxRetainedPages = 4;
	configuration.HeapCreateInfo = GetHeapCreateInformation(heapClass);

	slot = B3DMakeUnique<LinearPagePool>(mHeapBackend.get(), configuration);
	return *slot;
}

HRESULT D3D12GpuMemoryManager::CreateResource(const D3D12_RESOURCE_DESC& resourceDesc, D3D12HeapClass heapClass, D3D12_BARRIER_LAYOUT initialLayout, const D3D12_CLEAR_VALUE* optimizedClearValue, ComPtr<ID3D12Resource>& outResource, GpuAllocation& outAllocation)
{
	return CreateResource(resourceDesc, GpuAllocation::CreatePending(GetOrCreateGpuMemoryAllocator(heapClass)), initialLayout, optimizedClearValue, outResource, outAllocation);
}

HRESULT D3D12GpuMemoryManager::CreateResource(const D3D12_RESOURCE_DESC& resourceDesc, const GpuAllocation& requestedAllocation, D3D12_BARRIER_LAYOUT initialLayout, const D3D12_CLEAR_VALUE* optimizedClearValue, ComPtr<ID3D12Resource>& outResource, GpuAllocation& outAllocation)
{
	B3D_ASSERT(!outAllocation.IsOwned());
	outResource.Reset();

	D3D12_RESOURCE_DESC1 enhancedResourceDescription = {};
	enhancedResourceDescription.Dimension = resourceDesc.Dimension;
	enhancedResourceDescription.Alignment = resourceDesc.Alignment;
	enhancedResourceDescription.Width = resourceDesc.Width;
	enhancedResourceDescription.Height = resourceDesc.Height;
	enhancedResourceDescription.DepthOrArraySize = resourceDesc.DepthOrArraySize;
	enhancedResourceDescription.MipLevels = resourceDesc.MipLevels;
	enhancedResourceDescription.Format = resourceDesc.Format;
	enhancedResourceDescription.SampleDesc = resourceDesc.SampleDesc;
	enhancedResourceDescription.Layout = resourceDesc.Layout;
	enhancedResourceDescription.Flags = resourceDesc.Flags;

	if(requestedAllocation.IsPending())
	{
		const D3D12_RESOURCE_ALLOCATION_INFO allocationInfo = mDevice.GetD3D12Device()->GetResourceAllocationInfo(0, 1, &resourceDesc);
		if(allocationInfo.SizeInBytes == UINT64_MAX || allocationInfo.Alignment == 0 || allocationInfo.Alignment > UINT32_MAX)
			return E_INVALIDARG;

		if(!requestedAllocation.Allocator->TryAllocate(allocationInfo.SizeInBytes, (u32)allocationInfo.Alignment, outAllocation))
			return E_OUTOFMEMORY;
	}
	else
		outAllocation = requestedAllocation;

	B3D_ASSERT(outAllocation.HasMemory());

	D3D12GpuHeap& heap = ToD3D12GpuHeap(outAllocation.Heap);
	const HRESULT hr = mDevice.GetD3D12Device10()->CreatePlacedResource2(heap.Heap.Get(), outAllocation.Offset,
		&enhancedResourceDescription, initialLayout, optimizedClearValue, 0, nullptr, IID_PPV_ARGS(&outResource));
	if(FAILED(hr))
	{
		if(requestedAllocation.IsPending())
			outAllocation.Allocator->Free(outAllocation);
		else
			outAllocation = GpuAllocation();
	}

	return hr;
}

void D3D12GpuMemoryManager::FreeMemory(GpuAllocation& allocation)
{
	if(!allocation.IsOwned())
		return;

	allocation.Allocator->Free(allocation);
}
