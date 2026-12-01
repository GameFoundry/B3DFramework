//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DD3D12GpuDevice.h"
#include "B3DD3D12BindlessHeaps.h"
#include "B3DD3D12VertexInput.h"
#include "B3DD3D12GpuQueue.h"
#include "String/B3DUnicode.h"
#include <chrono>
#include "B3DD3D12GpuCommandBuffer.h"
#include "B3DD3D12Utility.h"
#include "B3DD3D12GpuBackend.h"
#include "Managers/B3DD3D12DescriptorManager.h"

#include "B3DD3D12GpuAccelerationStructure.h"
#include "B3DD3D12GpuBuffer.h"
#include "B3DD3D12GpuParameterSet.h"
#include "B3DD3D12GpuParameterSetPool.h"
#include "B3DD3D12GpuPipelineParameterLayout.h"
#include "B3DD3D12GpuPipelineState.h"
#include "B3DD3D12GpuProgram.h"
#include "B3DD3D12GpuTimelineFence.h"
#include "B3DD3D12Queries.h"
#include "B3DD3D12ResourceManager.h"
#include "B3DD3D12SamplerState.h"
#include "B3DD3D12GpuShaderBindingTable.h"
#include "B3DD3D12Texture.h"
#include "CoreObject/B3DRenderThread.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "GpuBackend/B3DGpuPushConstants.h"
#include "GpuBackend/B3DGpuProgramParameterDescription.h"
#include "Utility/B3DBitwise.h"
#include "GpuBackend/Allocators/B3DGpuTransientHeapPool.h"
#include "GpuBackend/Allocators/B3DGpuPagePool.h"
#include "GpuBackend/B3DGpuPageMappingQueue.h"
#include "GpuBackend/B3DGpuVirtualMemory.h"

#if B3D_PLATFORM_WIN32
#	include "Private/Win32/B3DWin32VideoModeInfo.h"
#else
	static_assert(false, "DirectX 12 is only supported on Windows.");
#endif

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

	/** Range of tiles of a reserved resource, mapped to as many consecutive tiles of a heap. */
	struct D3D12TileRange
	{
		D3D12TileRange(const D3D12_TILED_RESOURCE_COORDINATE& coordinate, u32 tileCount, u32 firstHeapTileIndex)
			: Coordinate(coordinate), TileCount(tileCount), FirstHeapTileIndex(firstHeapTileIndex)
		{ }

		D3D12_TILED_RESOURCE_COORDINATE Coordinate; /**< First tile of the range. */
		u32 TileCount = 0;
		u32 FirstHeapTileIndex = 0; /**< Ignored if the range is unmapped. */
	};

	/**
	 * Adds the tile ranges of @p mapping to @p outRanges. The tiles of a buffer are its pages. The pages of a texture become one range per mip
	 * level, since a range covers the tiles of a mip level in raster order and then moves on to the next subresource, while the texture's
	 * page order has the mip levels from the smallest to the largest (see GpuVirtualTextureLayout).
	 */
	void AddTileRanges(const GpuPageMapping& mapping, FrameVector<D3D12TileRange>& outRanges)
	{
		const auto fnAddRange = [&mapping, &outRanges](u32 pageIndex, u32 endPageIndex, u32 subresource, u32 tileX, u32 tileY)
		{
			D3D12_TILED_RESOURCE_COORDINATE coordinate = {};
			coordinate.X = tileX;
			coordinate.Y = tileY;
			coordinate.Subresource = subresource;

			outRanges.push_back(D3D12TileRange(coordinate, endPageIndex - pageIndex, mapping.FirstHeapPageIndex + pageIndex - mapping.Pages.FirstPageIndex));
		};

		const u32 endPageIndex = mapping.Pages.GetEndPageIndex();
		IGpuImageResource* const imageResource = mapping.Resource->AsImage();
		if(imageResource == nullptr)
		{
			fnAddRange(mapping.Pages.FirstPageIndex, endPageIndex, 0, mapping.Pages.FirstPageIndex, 0);
			return;
		}

		const D3D12Image& image = static_cast<const D3D12Image&>(*imageResource);
		if(!B3D_ENSURE(image.IsReserved()))
			return;

		// Every array layer has a tail of its own (see D3D12GpuDevice::TryGetReservedTextureLayout())
		const GpuVirtualTextureLayout& layout = static_cast<const D3D12ReservedImage&>(image).GetPageLayout();
		u32 pageIndex = mapping.Pages.FirstPageIndex;
		while(pageIndex < endPageIndex)
		{
			const u32 arrayLayer = pageIndex / layout.PageCountPerLayer;
			const u32 firstLayerPageIndex = arrayLayer * layout.PageCountPerLayer;
			const u32 firstSubresource = arrayLayer * layout.MipLevelCount;

			// Tiles of the packed mip levels are addressed by their index in the tail, at the subresource of the first packed mip level
			const u32 tailEndPageIndex = firstLayerPageIndex + layout.TailPageCount;
			if(pageIndex < tailEndPageIndex)
			{
				const u32 rangeEndPageIndex = std::min(tailEndPageIndex, endPageIndex);
				fnAddRange(pageIndex, rangeEndPageIndex, firstSubresource + layout.FirstTailMipLevel, pageIndex - firstLayerPageIndex, 0);
				pageIndex = rangeEndPageIndex;
				continue;
			}

			// Mip levels follow the tail, from the smallest to the largest
			u32 mipLevel = layout.FirstTailMipLevel - 1;
			u32 firstMipPageIndex = tailEndPageIndex;
			Vector3I tileCount = layout.GetTileCount(mipLevel);
			while(pageIndex >= firstMipPageIndex + (u32)(tileCount.X * tileCount.Y))
			{
				firstMipPageIndex += (u32)(tileCount.X * tileCount.Y);
				mipLevel--;
				tileCount = layout.GetTileCount(mipLevel);
			}

			const u32 rangeEndPageIndex = std::min(firstMipPageIndex + (u32)(tileCount.X * tileCount.Y), endPageIndex);
			const u32 tileIndex = pageIndex - firstMipPageIndex;
			fnAddRange(pageIndex, rangeEndPageIndex, firstSubresource + mipLevel, tileIndex % (u32)tileCount.X, tileIndex / (u32)tileCount.X);
			pageIndex = rangeEndPageIndex;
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

D3D12GpuDevice::D3D12GpuDevice(IDXGIAdapter4* adapter) : mAdapter(adapter)
{
	HRESULT hr = D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&mDevice));
	if(FAILED(hr))
		B3D_LOG(Fatal, LogRenderBackend, "Failed to create the selected D3D12 device (hr={0}).", (u32)hr);

	D3D12_FEATURE_DATA_SHADER_MODEL shaderModelInformation = {};
	shaderModelInformation.HighestShaderModel = D3D_SHADER_MODEL_6_6;
	hr = mDevice->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shaderModelInformation, sizeof(shaderModelInformation));
	if(FAILED(hr) || shaderModelInformation.HighestShaderModel < D3D_SHADER_MODEL_6_6)
		B3D_LOG(Fatal, LogRenderBackend, "The selected D3D12 device does not support Shader Model 6.6 (hr={0}, highest={1}).", (u32)hr, (u32)shaderModelInformation.HighestShaderModel);

	D3D12_FEATURE_DATA_D3D12_OPTIONS12 options = {};
	hr = mDevice->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &options, sizeof(options));
	if(FAILED(hr))
		B3D_LOG(Fatal, LogRenderBackend, "Failed to query D3D12_OPTIONS12 on the selected device (hr={0}).", (u32)hr);

	if(!options.EnhancedBarriersSupported)
		B3D_LOG(Fatal, LogRenderBackend, "The selected D3D12 device does not support enhanced barriers.");

	// Transient buffers and textures share heaps, which resource heap tier 1 does not allow
	D3D12_FEATURE_DATA_D3D12_OPTIONS baseOptions = {};
	hr = mDevice->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &baseOptions, sizeof(baseOptions));
	if(FAILED(hr) || baseOptions.ResourceHeapTier < D3D12_RESOURCE_HEAP_TIER_2)
		B3D_LOG(Fatal, LogRenderBackend, "The selected D3D12 device does not support resource heap tier 2 (hr={0}).", (u32)hr);

	// Shaders index the descriptor heaps directly, which needs shader model 6.6 and resource binding tier 3
	mSupportsBindlessResources = baseOptions.ResourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_3;
	mTiledResourcesTier = baseOptions.TiledResourcesTier;

	// Older runtimes fail the query, which counts as unsupported
	D3D12_FEATURE_DATA_TIGHT_ALIGNMENT tightAlignment = {};
	if(SUCCEEDED(mDevice->CheckFeatureSupport(D3D12_FEATURE_D3D12_TIGHT_ALIGNMENT, &tightAlignment, sizeof(tightAlignment))))
		mIsTightAlignmentSupported = tightAlignment.SupportTier >= D3D12_TIGHT_ALIGNMENT_TIER_1;

	if(!mIsTightAlignmentSupported)
	{
		B3D_LOG(Warning, LogRenderBackend, "D3D12: The device doesn't support tight resource alignment, so every buffer takes at least 64 KiB of "
			"GPU memory. A newer graphics driver can add support.");
	}

#if B3D_BUILD_TYPE_DEVELOPMENT
	mIsTightAlignmentSupported = mIsTightAlignmentSupported && gD3D12TightAlignment.Get();
#endif

	hr = mDevice.As(&mEnhancedDevice);
	if(FAILED(hr))
		B3D_LOG(Fatal, LogRenderBackend, "ID3D12Device10 is unavailable on the selected D3D12 device (hr={0}).", (u32)hr);

#if B3D_BUILD_TYPE_DEVELOPMENT
	// Split barriers whose halves are in different ExecuteCommandLists() calls only transition layouts, and the debug layer warns about
	// them. Barriers order such halves with queue fences instead, so the warning is expected.
	// TODO - Replace split barriers with SignalBarrier()/WaitBarrier() fence barriers once they are out of preview (they also split global barriers)
	ComPtr<ID3D12InfoQueue> infoQueue;
	if(SUCCEEDED(mDevice.As(&infoQueue)))
	{
		D3D12_MESSAGE_ID deniedMessages[6] = { D3D12_MESSAGE_ID_DEGENERATE_SPLIT_BARRIER };
		UINT deniedMessageCount = 1;

		// Acceleration structure builds name buffers by address, and transient buffers that alias share addresses, so the debug layer reports
		// that it can't tell which buffer a build means
		deniedMessages[deniedMessageCount++] = D3D12_MESSAGE_ID_HEAP_ADDRESS_RANGE_INTERSECTS_MULTIPLE_BUFFERS;

		// Command buffers that only issue barriers, like ones that return resources to rest, are a hint some drivers optimize, not an error
		deniedMessages[deniedMessageCount++] = D3D12_MESSAGE_ID_NON_OPTIMAL_BARRIER_ONLY_EXECUTE_COMMAND_LISTS;

		// Serialized acceleration structures from another driver are rejected through GetSerializedAccelerationStructureInformation(), which
		// is an expected outcome, not a misuse
		deniedMessages[deniedMessageCount++] = D3D12_MESSAGE_ID_CHECK_DRIVER_MATCHING_IDENTIFIER_DRIVER_REPORTED_ISSUE;

		// Poisoned surfaces are cleared to values other than the ones they were created with, which the debug layer reports as slow
		if(gGpuPoisonUnloadedAttachments)
		{
			deniedMessages[deniedMessageCount++] = D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE;
			deniedMessages[deniedMessageCount++] = D3D12_MESSAGE_ID_CLEARDEPTHSTENCILVIEW_MISMATCHINGCLEARVALUE;
		}

		D3D12_INFO_QUEUE_FILTER filter = {};
		filter.DenyList.NumIDs = deniedMessageCount;
		filter.DenyList.pIDList = deniedMessages;
		infoQueue->AddStorageFilterEntries(&filter);
	}
#endif

	constexpr D3D12_COMMAND_LIST_TYPE kCommandListTypes[GQT_COUNT] = { D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_LIST_TYPE_COMPUTE, D3D12_COMMAND_LIST_TYPE_COPY };

	D3D12_COMMAND_QUEUE_DESC queueDesc = {};
	queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
	queueDesc.NodeMask = 0;

	for (u32 queueTypeIndex = 0; queueTypeIndex < GQT_COUNT; queueTypeIndex++)
	{
		queueDesc.Type = kCommandListTypes[queueTypeIndex];

		const bool isGraphicsQueue = queueTypeIndex == GQT_GRAPHICS;

		ID3D12CommandQueue* commandQueue;
		hr = mDevice->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&commandQueue));
		B3D_ASSERT((SUCCEEDED(hr) || !isGraphicsQueue) && "Failed to create the graphics command queue");

		if (FAILED(hr) && !isGraphicsQueue)
			continue;

		mQueueInfos[queueTypeIndex].Queues.push_back(B3DMakeSharedFromExisting(new (B3DAllocate<D3D12GpuQueue>()) D3D12GpuQueue(*this, (GpuQueueType)queueTypeIndex, 0, commandQueue)));
	}

	mQueueInfos[GQT_GRAPHICS].Queues[0]->GetD3D12Handle()->GetTimestampFrequency(&mTimestampFrequency);

	// GPU samples of every queue convert ticks with the graphics queue's frequency
	if (!mQueueInfos[GQT_COMPUTE].Queues.empty())
	{
		u64 computeTimestampFrequency = 0;
		mQueueInfos[GQT_COMPUTE].Queues[0]->GetD3D12Handle()->GetTimestampFrequency(&computeTimestampFrequency);
		B3D_ENSURE_LOG(computeTimestampFrequency == mTimestampFrequency, "The compute queue's timestamp frequency ({0}) differs from the graphics queue's ({1}). GPU samples of compute work report wrong times.",
			computeTimestampFrequency, mTimestampFrequency);
	}

	InitializeCapabilities();

	u32 bindlessResourceCapacity = 0;
	u32 bindlessResourceMaximumCapacity = 0;
	u32 bindlessSamplerCapacity = 0;
	if(mSupportsBindlessResources)
	{
		GetBindlessResourceCapacities(mCapabilities.MaximumBindlessResourceCount, bindlessResourceCapacity, bindlessResourceMaximumCapacity);
		bindlessSamplerCapacity = std::min(gGpuBindlessSamplerCapacity.Get(), mCapabilities.MaximumBindlessSamplerCount);
	}

	// The descriptor manager creates its shader-visible heaps through the resource manager
	mResourceManager = B3DNew<D3D12ResourceManager>(*this);
	mDescriptorManager = B3DNew<D3D12DescriptorManager>(*this, mSupportsBindlessResources, bindlessSamplerCapacity);
	mHeapBackend = B3DMakeUnique<D3D12HeapBackend>(*this);

	// Transient buffers and textures share one pool, so they share memory. A buffer in the pool is a placed resource, which
	// without tight alignment occupies a multiple of 64 KB at a 64 KB aligned offset.
	TGpuTransientHeapPool<D3D12HeapBackend>::Configuration transientConfiguration;
	transientConfiguration.HeapCreateInformation.Memory = mDefaultHeapMemory;
	transientConfiguration.HeapCreateInformation.Flags = D3D12_HEAP_FLAG_ALLOW_ALL_BUFFERS_AND_TEXTURES;
	transientConfiguration.HeapCreateInformation.Alignment = D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT;
	transientConfiguration.Granularity = mIsTightAlignmentSupported ? 1 : D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
	transientConfiguration.CompletionTracker = &mFrameCompletionTracker;
	mTransientHeapPool = AddTransientHeapPool(B3DMakeUnique<TGpuTransientHeapPool<D3D12HeapBackend>>(mHeapBackend.get(), transientConfiguration));

	// Pages of virtual buffers and textures share one pool
	if(mCapabilities.HasCapability(RSC_VIRTUAL_BUFFERS))
	{
		TGpuPagePool<D3D12HeapBackend>::Configuration pageConfiguration;
		pageConfiguration.HeapCreateInformation.Memory = mDefaultHeapMemory;
		pageConfiguration.HeapCreateInformation.Flags = D3D12_HEAP_FLAG_ALLOW_ALL_BUFFERS_AND_TEXTURES;
		pageConfiguration.CompletionTracker = &mFrameCompletionTracker;
		pageConfiguration.MaxEmptyHeapCount = 1;

		mPagePool = AddPagePool(B3DMakeUnique<TGpuPagePool<D3D12HeapBackend>>(mHeapBackend.get(), pageConfiguration));
	}

	if(mSupportsBindlessResources)
	{
		GpuBindlessHeapsCreateInformation heapsCreateInformation;
		heapsCreateInformation.ResourceCapacity = bindlessResourceCapacity;
		heapsCreateInformation.ResourceMaximumCapacity = bindlessResourceMaximumCapacity;
		heapsCreateInformation.SamplerCapacity = bindlessSamplerCapacity;
		heapsCreateInformation.MaximumResourceHeapCount = RenderThread::kMaximumFramesInFlight + 1;
		heapsCreateInformation.UpdateMethod = GpuBindlessUpdateMethod::SwitchHeap;

		const bool areHeapsCreated = CreateBindlessHeaps(B3DMakeUnique<D3D12BindlessHeaps>(*this, mFrameCompletionTracker, heapsCreateInformation));
		B3D_ASSERT(areHeapsCreated && "Failed to create the bindless heaps");
		(void)areHeapsCreated;
	}

#if B3D_PLATFORM_WIN32
	mVideoModeInfo = B3DMakeShared<Win32VideoModeInfo>();
#else
	static_assert(false, "mVideoModeInfo needs to be created.");
#endif

#if B3D_BUILD_TYPE_DEVELOPMENT
	// TODO: Replace polling with an event registered against UINT64_MAX on a monitored fence, which D3D12 signals on
	// device removal. Route that notification and failed D3D12 calls through a thread-safe log-once DRED handler.
	mWatchdogShouldExit.store(false, std::memory_order_relaxed);
	mDeviceRemovalWatchdog = std::thread([this]()
	{
		while (!mWatchdogShouldExit.load(std::memory_order_relaxed))
		{
			if (mDevice->GetDeviceRemovedReason() != S_OK)
			{
				if (!mLoggedDeviceRemoval)
				{
					mLoggedDeviceRemoval = true;
					LogDeviceRemovalBreadcrumbs();
				}

				return;
			}

			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
	});
#endif

	// All native queues and managers are ready; submissions remain owned by the device until destruction.
	IGpuSubmitThreadBackend& submitThreadBackend = *this;
	mSubmitThread = B3DMakeUnique<GpuSubmitThread>(*this, submitThreadBackend);
	CreateTransferQueue();
}

D3D12GpuDevice::~D3D12GpuDevice()
{
	if (mSubmitThread != nullptr)
	{
		WaitUntilIdle();
		DestroyTransferQueue();
		mPageMappingQueue->Clear();
		mSubmitThread = nullptr;
	}

#if B3D_BUILD_TYPE_DEVELOPMENT
	mWatchdogShouldExit.store(true, std::memory_order_relaxed);
	if (mDeviceRemovalWatchdog.joinable())
		mDeviceRemovalWatchdog.join();
#endif

	mCachedSamplerStates.clear();

	// Releases the shader-visible CBV/SRV/UAV heaps, which are manager-owned resources, and the pinned resources, while the resource manager is still alive
	mBindlessHeaps = nullptr;
	ReleaseUnpinnedResources(true);

	// Queues the cached vertex inputs for destroy while the resource manager is still alive
	mVertexInputManager = nullptr;

	for (u32 queueTypeIndex = 0; queueTypeIndex < GQT_COUNT; queueTypeIndex++)
	{
		for (TShared<D3D12GpuQueue>& queue : mQueueInfos[queueTypeIndex].Queues)
			queue = nullptr;
	}

	mLastPageMappingFence.Reset();
	mPageMappingCommandQueue.Reset();

	// Shader-visible heaps are manager-owned resources, and descriptor tables free their ranges through the descriptor manager
	mDescriptorManager->DestroyFallbackResourceHeap();

	B3DDelete(mResourceManager);
	B3DDelete(mDescriptorManager);

	// Transient resources are destroyed with the GpuWorkContexts that cache them, before the device
	DestroyTransientHeapPools();
	DestroyPagePools();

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

	mEnhancedDevice.Reset();
	mDevice.Reset();
	mAdapter.Reset();
}

TShared<GpuQueue> D3D12GpuDevice::GetQueue(GpuQueueType type, u32 index) const
{
	if (index >= GetQueueCount(type))
		return nullptr;

	return mQueueInfos[(u32)type].Queues[index];
}

TShared<GpuCommandBufferPool> D3D12GpuDevice::CreateGpuCommandBufferPool(const render::GpuCommandBufferPoolCreateInformation& createInformation)
{
	return B3DMakeSharedFromExisting(new (B3DAllocate<D3D12GpuCommandBufferPool>()) D3D12GpuCommandBufferPool(*this, createInformation));
}

TShared<render::Texture> D3D12GpuDevice::CreateTextureInternal(const TextureCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags)
{
	D3D12Texture* rawTexture = new (B3DAllocate<D3D12Texture>()) D3D12Texture(createInformation, *this, allocation, flags);

	TShared<Texture> output = flags.IsSet(GpuObjectCreateFlag::RenderThreadDestroy) ? B3DMakeSharedFromExisting(rawTexture) : MakeSharedStandalone<D3D12Texture>(rawTexture);

	output->SetShared(output);

	if (!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
		output->Initialize();

	return output;
}

TShared<render::GpuBuffer> D3D12GpuDevice::CreateGpuBufferInternal(const GpuBufferCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags)
{
	D3D12GpuBuffer* rawBuffer = new (B3DAllocate<D3D12GpuBuffer>()) D3D12GpuBuffer(createInformation, *this, allocation);

	TShared<GpuBuffer> output = flags.IsSet(GpuObjectCreateFlag::RenderThreadDestroy) ? B3DMakeSharedFromExisting(rawBuffer) : MakeSharedStandalone<D3D12GpuBuffer>(rawBuffer);

	output->SetShared(output);

	if (!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
		output->Initialize();

	return output;
}

TShared<render::GpuAccelerationStructure> D3D12GpuDevice::CreateGpuAccelerationStructureInternal(const GpuAccelerationStructureCreateInformation& createInformation)
{
	// A structure is a buffer of its own in GPU memory. Its address must be a multiple of 256, which tight alignment alone doesn't guarantee.
	const D3D12_RESOURCE_DESC resourceDescription = D3D12GpuBuffer::GetResourceDescription(createInformation.Size,
		D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS | D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE, mIsTightAlignmentSupported);

	const D3D12_RESOURCE_ALLOCATION_INFO allocationInfo = mDevice->GetResourceAllocationInfo(0, 1, &resourceDescription);
	if(!B3D_ENSURE_LOG(allocationInfo.SizeInBytes != UINT64_MAX && allocationInfo.Alignment <= UINT32_MAX, "D3D12: Unsupported acceleration structure '{0}' of {1} bytes.",
		createInformation.Name, createInformation.Size))
	{
		return nullptr;
	}

	const u32 alignment = (u32)std::max(allocationInfo.Alignment, (u64)D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT);

	GpuMemoryAllocator& allocator = GetOrCreateGpuMemoryAllocator(D3D12HeapClass::AccelerationStructure);
	GpuAllocation allocation;
	if(!allocator.TryAllocate(allocationInfo.SizeInBytes, alignment, allocation))
	{
		B3D_LOG(Error, LogRenderBackend, "D3D12: Failed to allocate {0} bytes for acceleration structure '{1}'.", allocationInfo.SizeInBytes, createInformation.Name);
		return nullptr;
	}

	ComPtr<ID3D12Resource> resource;
	GpuAllocation placedAllocation;
	const HRESULT result = CreateResource(resourceDescription, allocation, D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, resource, placedAllocation);
	if(FAILED(result))
	{
		allocator.Free(allocation);

		B3D_LOG(Error, LogRenderBackend, "D3D12: Failed to create acceleration structure '{0}' of {1} bytes (hr={2}).", createInformation.Name, createInformation.Size,
			(u32)result);
		return nullptr;
	}

	D3D12Buffer* const buffer = mResourceManager->Create<D3D12Buffer>(allocation, std::move(resource), nullptr, createInformation.Name);
	D3D12AccelerationStructure* const accelerationStructure = mResourceManager->Create<D3D12AccelerationStructure>(*buffer, createInformation.Name);
	return B3DMakeShared<D3D12GpuAccelerationStructure>(*this, createInformation, *accelerationStructure);
}

bool D3D12GpuDevice::GetAccelerationStructureSizes(const GpuAccelerationStructureInputs& inputs, GpuAccelerationStructureSizes& outSizes) const
{
	if(!GpuDevice::GetAccelerationStructureSizes(inputs, outSizes))
		return false;

	FrameAllocatorScope frameScope;

	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS nativeInputs;
	FrameVector<D3D12_RAYTRACING_GEOMETRY_DESC> geometries;
	D3D12AccelerationStructure::GetBuildInputs(inputs, nativeInputs, geometries);

	D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuildInformation = {};
	mEnhancedDevice->GetRaytracingAccelerationStructurePrebuildInfo(&nativeInputs, &prebuildInformation);

	// Buffer sizes are 32-bit
	static constexpr UINT64 kMaximumSize = std::numeric_limits<u32>::max();
	if(prebuildInformation.ResultDataMaxSizeInBytes > kMaximumSize || prebuildInformation.ScratchDataSizeInBytes > kMaximumSize || prebuildInformation.UpdateScratchDataSizeInBytes > kMaximumSize)
	{
		B3D_LOG(Error, LogRenderBackend, "An acceleration structure needs {0} bytes, its build {1} bytes of scratch memory and its refit {2}. None can exceed 4 GiB.",
			(u64)prebuildInformation.ResultDataMaxSizeInBytes, (u64)prebuildInformation.ScratchDataSizeInBytes, (u64)prebuildInformation.UpdateScratchDataSizeInBytes);
		return false;
	}

	// Without the flag the size of a refit is meaningless, as refits aren't allowed
	const u32 refitScratchSize = inputs.Flags.IsSet(GpuAccelerationStructureBuildFlag::AllowRefit) ? (u32)prebuildInformation.UpdateScratchDataSizeInBytes : 0;
	outSizes = GpuAccelerationStructureSizes((u32)prebuildInformation.ResultDataMaxSizeInBytes, (u32)prebuildInformation.ScratchDataSizeInBytes, refitScratchSize);
	return true;
}

bool D3D12GpuDevice::GetSerializedAccelerationStructureInformation(TArrayView<const u8> data, GpuSerializedAccelerationStructureInformation& outInformation) const
{
	if(!GpuDevice::GetSerializedAccelerationStructureInformation(data, outInformation))
		return false;

	D3D12_SERIALIZED_RAYTRACING_ACCELERATION_STRUCTURE_HEADER nativeHeader;
	std::memcpy(&nativeHeader, data.data(), sizeof(nativeHeader));

	if(!B3D_ENSURE_LOG(data.size() >= nativeHeader.SerializedSizeInBytesIncludingHeader, "Serialized acceleration structure data has {0} bytes, fewer than the {1} bytes its header reports.",
		data.size(), nativeHeader.SerializedSizeInBytesIncludingHeader))
		return false;

	const D3D12_DRIVER_MATCHING_IDENTIFIER_STATUS status = mEnhancedDevice->CheckDriverMatchingIdentifier(D3D12_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE, &nativeHeader.DriverMatchingIdentifier);
	if(status != D3D12_DRIVER_MATCHING_IDENTIFIER_COMPATIBLE_WITH_DEVICE)
		return false;

	if(nativeHeader.SerializedSizeInBytesIncludingHeader > std::numeric_limits<u32>::max() || nativeHeader.DeserializedSizeInBytes > std::numeric_limits<u32>::max())
		return false;

	outInformation.SerializedSize = (u32)nativeHeader.SerializedSizeInBytesIncludingHeader;
	outInformation.AccelerationStructureSize = (u32)nativeHeader.DeserializedSizeInBytes;

	return true;
}

bool D3D12GpuDevice::WriteRayTracingInstances(TArrayView<const GpuRayTracingInstance> instances, void* destination) const
{
	if(!GpuDevice::WriteRayTracingInstances(instances, destination))
		return false;

	// Shaders write the same layout through RayTracingInstances.bslinc
	static_assert(sizeof(D3D12_RAYTRACING_INSTANCE_DESC) == 64, "RayTracingInstances.bslinc writes 64-byte instances.");
	static_assert(offsetof(D3D12_RAYTRACING_INSTANCE_DESC, AccelerationStructure) == 56, "The structure comes last.");

	auto* const output = static_cast<D3D12_RAYTRACING_INSTANCE_DESC*>(destination);
	for(u32 instanceIndex = 0; instanceIndex < (u32)instances.size(); instanceIndex++)
	{
		const GpuRayTracingInstance& instance = instances[instanceIndex];

		UINT flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
		if(instance.Flags.IsSet(GpuRayTracingInstanceFlag::DisableTriangleCulling))
			flags |= D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE;

		// Rays treat clockwise triangles as front facing by default, in a left-handed system. The engine's world is right-handed, so the face
		// rasterization considers the front face looks the other way, unless the instance flips it.
		if(!instance.Flags.IsSet(GpuRayTracingInstanceFlag::FlipTriangleFacing))
			flags |= D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_FRONT_COUNTERCLOCKWISE;

		if(instance.Flags.IsSet(GpuRayTracingInstanceFlag::ForceOpaque))
			flags |= D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_OPAQUE;

		if(instance.Flags.IsSet(GpuRayTracingInstanceFlag::ForceNonOpaque))
			flags |= D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_NON_OPAQUE;

		// A structure never changes its memory, so its address stays valid. D3D12 treats an instance without one as inactive.
		D3D12_GPU_VIRTUAL_ADDRESS bottomLevelAddress = 0;
		if(instance.BottomLevel != nullptr)
			bottomLevelAddress = static_cast<const D3D12GpuAccelerationStructure&>(*instance.BottomLevel).GetD3D12Resource()->GetGPUVirtualAddress();

		D3D12_RAYTRACING_INSTANCE_DESC nativeInstance;
		for(u32 row = 0; row < 3; row++)
		{
			for(u32 column = 0; column < 4; column++)
				nativeInstance.Transform[row][column] = instance.Transform[row][column];
		}

		nativeInstance.InstanceID = instance.InstanceId;
		nativeInstance.InstanceMask = instance.Mask;
		nativeInstance.InstanceContributionToHitGroupIndex = instance.HitGroupIndexOffset;
		nativeInstance.Flags = flags;
		nativeInstance.AccelerationStructure = bottomLevelAddress;

		// The destination may be write-combined memory, so each instance is written once and never read
		memcpy(&output[instanceIndex], &nativeInstance, sizeof(nativeInstance));
	}

	return true;
}

bool D3D12GpuDevice::WriteAccelerationStructureReferences(TArrayView<const render::GpuAccelerationStructure* const> bottomLevels, void* destination) const
{
	if(!GpuDevice::WriteAccelerationStructureReferences(bottomLevels, destination))
		return false;

	// The reference is the address WriteRayTracingInstances() writes, which stays valid as a structure never changes its memory
	auto* const output = static_cast<u8*>(destination);
	for(u32 structureIndex = 0; structureIndex < (u32)bottomLevels.size(); structureIndex++)
	{
		D3D12_GPU_VIRTUAL_ADDRESS address = 0;
		if(bottomLevels[structureIndex] != nullptr)
			address = static_cast<const D3D12GpuAccelerationStructure&>(*bottomLevels[structureIndex]).GetD3D12Resource()->GetGPUVirtualAddress();

		memcpy(output + structureIndex * sizeof(address), &address, sizeof(address));
	}

	return true;
}

GpuVertexInput* D3D12GpuDevice::CreateVertexInput(u32 id, const GpuVertexInputLayout& layout)
{
	return mResourceManager->Create<D3D12VertexInput>(id, layout);
}

GpuMemoryRequirements D3D12GpuDevice::GetMemoryRequirements(const TextureCreateInformation& createInformation) const
{
	GpuMemoryRequirements output;

	D3D12_RESOURCE_DESC resourceDesc;
	DXGI_FORMAT viewFormat;
	if(!D3D12Texture::BuildResourceDescription(TextureProperties(createInformation), resourceDesc, viewFormat))
	{
		output.MemoryType = GpuMemoryRequirements::kUnsupportedMemoryType;
		return output;
	}

	const D3D12_RESOURCE_ALLOCATION_INFO allocationInfo = mDevice->GetResourceAllocationInfo(0, 1, &resourceDesc);
	if(allocationInfo.SizeInBytes == UINT64_MAX)
	{
		B3D_LOG(Error, LogRenderBackend, "D3D12: Unsupported texture configuration (type={0}, format={1}, usage={2}).", (u32)createInformation.Type, (u32)createInformation.Format, (u32)createInformation.Usage);
		output.MemoryType = GpuMemoryRequirements::kUnsupportedMemoryType;
		return output;
	}

	output.MemoryType = (u32)GetTextureHeapClass(resourceDesc);
	output.Size = allocationInfo.SizeInBytes;
	output.Alignment = allocationInfo.Alignment;
	return output;
}

GpuMemoryRequirements D3D12GpuDevice::GetMemoryRequirements(const GpuBufferCreateInformation& createInformation) const
{
	GpuMemoryRequirements output;

	// Reserved resources can't use tight alignment
	const bool isVirtual = createInformation.Flags.IsSet(GpuBufferFlag::Virtual);
	const u32 resourceSize = D3D12GpuBuffer::GetResourceSize(createInformation, b3d::GpuBuffer::CalculateTotalBufferSize(createInformation, *this));
	const D3D12_RESOURCE_DESC resourceDescription = D3D12GpuBuffer::GetResourceDescription(resourceSize, D3D12Utility::GetBufferResourceFlags(createInformation.Flags),
		mIsTightAlignmentSupported && !isVirtual);

	const D3D12_RESOURCE_ALLOCATION_INFO allocationInfo = mDevice->GetResourceAllocationInfo(0, 1, &resourceDescription);
	if(allocationInfo.SizeInBytes == UINT64_MAX)
	{
		B3D_LOG(Error, LogRenderBackend, "D3D12: Unsupported buffer configuration (type={0}, memory={1}, flags={2}).", (u32)createInformation.Type,
			(u32)createInformation.Memory, (u32)createInformation.Flags);
		output.MemoryType = GpuMemoryRequirements::kUnsupportedMemoryType;
		return output;
	}

	// Views can need more alignment than the resource: a constant buffer view's address must be 256-byte aligned
	u64 viewAlignment = createInformation.Type == GpuBufferType::Uniform ? D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT : D3D12_RAW_UAV_SRV_BYTE_ALIGNMENT;

	// Acceleration structure builds can use any GPU-only structured storage buffer with unordered access as scratch memory, whose address
	// must be a multiple of the scratch alignment
	const bool isScratchCapable = createInformation.Type == GpuBufferType::StructuredStorage && createInformation.Flags.IsSet(GpuBufferFlag::GpuWrite) &&
		createInformation.Memory == GpuBufferMemory::Device;
	if(isScratchCapable && mCapabilities.HasCapability(RSC_ACCELERATION_STRUCTURES))
		viewAlignment = std::max(viewAlignment, (u64)mCapabilities.RayTracing.ScratchOffsetAlignment);

	// Serializations write, and deserializations read, serialized acceleration structures at aligned addresses
	// TODO - Every buffer that can hold serialized data pays for this alignment, though few ever do. If the overhead proves too large, align only
	// buffers created with a separate flag for serialization data.
	const bool isSerializationCapable = isScratchCapable || (createInformation.Type == GpuBufferType::StructuredStorage && createInformation.Flags.IsSet(GpuBufferFlag::AccelerationStructureInput));
	if(isSerializationCapable && mCapabilities.HasCapability(RSC_ACCELERATION_STRUCTURES))
		viewAlignment = std::max(viewAlignment, (u64)mCapabilities.RayTracing.SerializedDataAlignment);

	output.MemoryType = (u32)GetBufferHeapClass(createInformation.Type, createInformation.Memory, createInformation.Flags);
	output.Size = allocationInfo.SizeInBytes;
	output.Alignment = std::max(allocationInfo.Alignment, viewAlignment);
	return output;
}

IGpuAllocator& D3D12GpuDevice::GetPersistentAllocator(u32 memoryType)
{
	return GetOrCreateGpuMemoryAllocator((D3D12HeapClass)memoryType);
}

void D3D12GpuDevice::GetPersistentAllocators(TArray<IGpuAllocator*>& outAllocators)
{
	Lock lock(mGpuMemoryAllocatorMutex);
	for(const TUnique<GpuMemoryAllocator>& allocator : mGpuMemoryAllocators)
	{
		if(allocator != nullptr)
			outAllocators.Add(allocator.get());
	}
}

TUnique<IGpuAllocator> D3D12GpuDevice::CreateScratchAllocator(u32 memoryType, IGpuCompletionTracker& completionTracker, GpuScratchAllocatorFlags flags)
{
	// Scratch allocations are only supported for buffers
	const D3D12HeapClass heapClass = (D3D12HeapClass)memoryType;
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

IGpuTransientHeapPool* D3D12GpuDevice::GetTransientHeapPool(u32 memoryType)
{
	switch((D3D12HeapClass)memoryType)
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

IGpuPagePool* D3D12GpuDevice::GetPagePool(u32 memoryType)
{
	// Pages of virtual buffers and textures share one pool
	switch((D3D12HeapClass)memoryType)
	{
	case D3D12HeapClass::DefaultBuffer:
	case D3D12HeapClass::DefaultTexture:
		return mPagePool;
	default:
		return nullptr;
	}
}

bool D3D12GpuDevice::TryGetReservedTextureLayout(ID3D12Resource* resource, GpuVirtualTextureLayout& outLayout) const
{
	const D3D12_RESOURCE_DESC resourceDescription = resource->GetDesc();

	UINT tileCount = 0;
	D3D12_PACKED_MIP_INFO packedMipInformation = {};
	D3D12_TILE_SHAPE tileShape = {};
	mDevice->GetResourceTiling(resource, &tileCount, &packedMipInformation, &tileShape, nullptr, 0, nullptr);

	GpuVirtualTextureLayout layout;
	layout.Size = Vector3I((i32)resourceDescription.Width, (i32)resourceDescription.Height, 1);
	layout.MipLevelCount = resourceDescription.MipLevels;
	layout.TileSize = Vector3I((i32)tileShape.WidthInTexels, (i32)tileShape.HeightInTexels, 1);
	layout.FirstTailMipLevel = packedMipInformation.NumStandardMips;
	layout.TailPageCount = packedMipInformation.NumPackedMips > 0 ? packedMipInformation.NumTilesForPackedMips : 0;

	// The engine's page order must cover the tiles of the resource
	layout.UpdatePageCounts(resourceDescription.DepthOrArraySize);
	if(layout.PageCount != tileCount)
		return false;

	outLayout = layout;
	return true;
}

TShared<GpuQueryPool> D3D12GpuDevice::CreateQueryPool(const GpuQueryPoolCreateInformation& createInformation)
{
	const bool isAccelerationStructureQuery = createInformation.Type == GpuQueryType::AccelerationStructureCompactedSize || createInformation.Type == GpuQueryType::AccelerationStructureSerializedSize;
	if(isAccelerationStructureQuery && !mCapabilities.HasCapability(RSC_ACCELERATION_STRUCTURES))
	{
		B3D_LOG(Error, LogRenderBackend, "Cannot create a pool of acceleration structure queries, the GPU device doesn't support acceleration structures.");
		return nullptr;
	}

	return B3DMakeShared<D3D12GpuQueryPool>(*this, createInformation);
}

TShared<SamplerState> D3D12GpuDevice::CreateSamplerState(const SamplerStateCreateInformation& createInformation, GpuObjectCreateFlags flags)
{
	TShared<SamplerState> output = B3DMakeSharedFromExisting(new (B3DAllocate<D3D12SamplerState>()) D3D12SamplerState(createInformation, *this));

	if (!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
		output->Initialize();

	return output;
}

TShared<EventQuery> D3D12GpuDevice::CreateEventQuery()
{
	return B3DMakeSharedFromExisting(new (B3DAllocate<D3D12EventQuery>()) D3D12EventQuery());
}

TShared<GpuProgram> D3D12GpuDevice::CreateGpuProgram(const GpuProgramCreateInformation& createInformation, GpuObjectCreateFlags flags)
{
	TShared<GpuProgram> output = B3DMakeSharedFromExisting(new (B3DAllocate<D3D12GpuProgram>()) D3D12GpuProgram(createInformation, *this));

	if (!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
		output->Initialize();

	return output;
}

TShared<GpuGraphicsPipelineState> D3D12GpuDevice::CreateGpuGraphicsPipelineState(const GpuGraphicsPipelineStateCreateInformation& createInformation, GpuObjectCreateFlags flags)
{
	TShared<D3D12GpuGraphicsPipelineState> output = B3DMakeSharedFromExisting<D3D12GpuGraphicsPipelineState>(new (B3DAllocate<D3D12GpuGraphicsPipelineState>()) D3D12GpuGraphicsPipelineState(createInformation, *this));

	if (!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
		output->Initialize();

	return output;
}

TShared<GpuComputePipelineState> D3D12GpuDevice::CreateGpuComputePipelineState(const GpuComputePipelineStateCreateInformation& createInformation, GpuObjectCreateFlags flags)
{
	TShared<D3D12GpuComputePipelineState> output = B3DMakeSharedFromExisting<D3D12GpuComputePipelineState>(new (B3DAllocate<D3D12GpuComputePipelineState>()) D3D12GpuComputePipelineState(createInformation, *this));

	if (!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
		output->Initialize();

	return output;
}

TShared<GpuRayTracingPipelineState> D3D12GpuDevice::CreateGpuRayTracingPipelineStateInternal(const GpuRayTracingPipelineStateCreateInformation& createInformation, GpuObjectCreateFlags flags)
{
	TShared<D3D12GpuRayTracingPipelineState> output = B3DMakeSharedFromExisting<D3D12GpuRayTracingPipelineState>(new(B3DAllocate<D3D12GpuRayTracingPipelineState>())
		D3D12GpuRayTracingPipelineState(createInformation, *this));

	if(!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
		output->Initialize();

	return output;
}

TShared<GpuShaderBindingTable> D3D12GpuDevice::CreateGpuShaderBindingTableInternal(const GpuShaderBindingTableCreateInformation& createInformation)
{
	const D3D12GpuRayTracingPipelineState& pipeline = static_cast<const D3D12GpuRayTracingPipelineState&>(*createInformation.Pipeline);
	if(!B3D_ENSURE_LOG(pipeline.GetD3D12StateObject() != nullptr, "Cannot create a shader binding table for a ray tracing pipeline that failed to compile."))
		return nullptr;

	TShared<D3D12GpuShaderBindingTable> output = B3DMakeShared<D3D12GpuShaderBindingTable>(*this, createInformation);
	if(output->GetBuffer() == nullptr)
		return nullptr;

	return output;
}

TShared<GpuPipelineParameterLayout> D3D12GpuDevice::CreateGpuPipelineParameterLayout(const GpuPipelineParameterLayoutCreateInformation& createInformation)
{
	return B3DMakeSharedFromExisting<D3D12GpuPipelineParameterLayout>(new (B3DAllocate<D3D12GpuPipelineParameterLayout>()) D3D12GpuPipelineParameterLayout(createInformation, *this));
}

TShared<GpuPipelineParameterSetLayout> D3D12GpuDevice::CreateGpuPipelineParameterSetLayout(const GpuProgramParameterDescription& parameterDescription, const TShared<GpuResourceTableLayout>& /*resourceTableLayout*/, u32 /*tableIndex*/)
{
	return B3DMakeShared<D3D12GpuPipelineParameterSetLayout>(parameterDescription);
}

u32 D3D12GpuDevice::GetParameterSlot(ShaderRegisterClass registerClass, u32 registerIndex) const
{
	// Slots encode the HLSL register class alongside the register index (see MapRegisterToSlot()); engine-authored
	// parameter descriptions must use the same encoding to remain slot-compatible with shader-reflected layouts.
	HLSLRegisterClass hlslRegisterClass;
	switch(registerClass)
	{
	default:
	case ShaderRegisterClass::ConstantBuffer:
		hlslRegisterClass = HLSLRegisterClass::ConstantBuffer;
		break;
	case ShaderRegisterClass::ShaderResource:
		hlslRegisterClass = HLSLRegisterClass::ShaderResource;
		break;
	case ShaderRegisterClass::UnorderedAccess:
		hlslRegisterClass = HLSLRegisterClass::UnorderedAccess;
		break;
	case ShaderRegisterClass::Sampler:
		hlslRegisterClass = HLSLRegisterClass::Sampler;
		break;
	}

	return MapRegisterToSlot(registerIndex, hlslRegisterClass);
}

TUnique<GpuParameterSetPool> D3D12GpuDevice::CreateParameterSetPool(const GpuParameterSetPoolCreateInformation& createInformation)
{
	return B3DMakeUnique<D3D12GpuParameterSetPool>(*this, createInformation);
}

TShared<GpuTimelineFence> D3D12GpuDevice::CreateTimelineFence()
{
	return B3DMakeShared<D3D12GpuTimelineFence>(*this);
}

void D3D12GpuDevice::WaitUntilIdle()
{
	// The submit thread lives from the end of construction to the start of destruction; outside that window the
	// native wait is sufficient.
	if (mSubmitThread == nullptr)
		ExecuteWaitUntilIdle();
	else
		GetSubmitThread().WaitUntilIdle();

}

void D3D12GpuDevice::ExecuteSubmit(GpuQueue& queue, const TShared<GpuCommandBuffer>& commandBuffer, const GpuQueueFenceValues& queueWaits,
	TArrayView<const GpuTimelineFenceAndValue> waitFences, TArrayView<const GpuTimelineFenceAndValue> signalFences)
{
	const TShared<D3D12GpuCommandBuffer> d3d12CommandBuffer = std::static_pointer_cast<D3D12GpuCommandBuffer>(commandBuffer);
	const D3D12GpuCommandBufferSubmitInformation submitInformation = d3d12CommandBuffer->PrepareForSubmitOnSubmitThread(queue.GetType());
	static_cast<D3D12GpuQueue&>(queue).ExecuteSubmitOnSubmitThread(submitInformation, queueWaits, waitFences, signalFences);
}

void D3D12GpuDevice::ExecutePageMappings(TArrayView<const GpuPageMapping> mappings, const GpuTimelineFenceAndValue& signalFence)
{
	if(!B3D_ENSURE_LOG(mPageMappingCommandQueue != nullptr, "The D3D12 device doesn't support page mappings."))
		return;

	// Submissions that use the changed resources wait for the fence
	ID3D12Fence* const fence = signalFence.Fence != nullptr ? static_cast<D3D12GpuTimelineFence&>(*signalFence.Fence).GetD3D12Fence() : nullptr;
	if(!B3D_ENSURE(fence != nullptr))
		return;

	static_assert(D3D12_TILED_RESOURCE_TILE_SIZE_IN_BYTES == kGpuPageSize, "A tile of a reserved resource must be one page.");

	// Mappings of one resource to one heap, executed by one UpdateTileMappings() call
	struct TileMappingGroup
	{
		TileMappingGroup(IGpuResource* resource, IGpuHeap* heap)
			: Resource(resource), Heap(heap)
		{ }

		IGpuResource* Resource = nullptr;
		IGpuHeap* Heap = nullptr;
		u32 FirstRangeIndex = 0;
		u32 RangeCount = 0;
		u32 FilledRangeCount = 0;
	};

	// Number of pending updates past which UpdateTileMappings() slows down (measured on NVIDIA and AMD). A call never holds more ranges.
	static constexpr u32 kMaximumRangeCountPerCall = 128;

	FrameAllocatorScope frameScope;

	// A resource maps to several heaps, since the page pool grows in heaps of gpu.VirtualMemory.PageHeapSize, and removals map to none. A
	// mapping joins the latest group of its resource only if that group maps to the same heap, so mappings of the same pages execute in
	// order. Every mapping becomes one or more tile ranges of its group (see AddTileRanges()).
	FrameVector<TileMappingGroup> groups;
	FrameVector<D3D12TileRange> tileRanges;
	FrameVector<u32> groupIndices;
	FrameUnorderedMap<IGpuResource*, u32> latestGroupIndices;
	tileRanges.reserve(mappings.size());
	groupIndices.reserve(mappings.size());
	for(const GpuPageMapping& mapping : mappings)
	{
		u32 groupIndex = (u32)groups.size();
		const auto latestGroupIterator = latestGroupIndices.find(mapping.Resource);
		if(latestGroupIterator != latestGroupIndices.end() && groups[latestGroupIterator->second].Heap == mapping.Heap)
			groupIndex = latestGroupIterator->second;
		else
		{
			groups.push_back(TileMappingGroup(mapping.Resource, mapping.Heap));
			latestGroupIndices[mapping.Resource] = groupIndex;
		}

		const u32 firstNewRangeIndex = (u32)tileRanges.size();
		AddTileRanges(mapping, tileRanges);
		groups[groupIndex].RangeCount += (u32)tileRanges.size() - firstNewRangeIndex;
		groupIndices.resize(tileRanges.size(), groupIndex);
	}

	u32 nextRangeIndex = 0;
	for(TileMappingGroup& group : groups)
	{
		group.FirstRangeIndex = nextRangeIndex;
		nextRangeIndex += group.RangeCount;
	}

	// Every tile range is one region of the resource and one range of the heap, of the same size. The ranges of a group are consecutive.
	const u32 rangeCount = (u32)tileRanges.size();
	FrameVector<D3D12_TILED_RESOURCE_COORDINATE> regionCoordinates(rangeCount);
	FrameVector<D3D12_TILE_REGION_SIZE> regionSizes(rangeCount);
	FrameVector<D3D12_TILE_RANGE_FLAGS> rangeFlags(rangeCount);
	FrameVector<UINT> heapRangeFirstTileIndices(rangeCount);
	FrameVector<UINT> rangeTileCounts(rangeCount);
	for(u32 tileRangeIndex = 0; tileRangeIndex < rangeCount; tileRangeIndex++)
	{
		const D3D12TileRange& tileRange = tileRanges[tileRangeIndex];
		TileMappingGroup& group = groups[groupIndices[tileRangeIndex]];
		const u32 rangeIndex = group.FirstRangeIndex + group.FilledRangeCount++;

		regionCoordinates[rangeIndex] = tileRange.Coordinate;
		regionSizes[rangeIndex].NumTiles = tileRange.TileCount;
		rangeFlags[rangeIndex] = group.Heap != nullptr ? D3D12_TILE_RANGE_FLAG_NONE : D3D12_TILE_RANGE_FLAG_NULL;
		heapRangeFirstTileIndices[rangeIndex] = tileRange.FirstHeapTileIndex;
		rangeTileCounts[rangeIndex] = tileRange.TileCount;
	}

	for(const TileMappingGroup& group : groups)
	{
		IGpuImageResource* const imageResource = group.Resource->AsImage();
		ID3D12Resource* const resource = imageResource != nullptr ? static_cast<D3D12Image*>(imageResource)->GetD3D12Resource() :
			static_cast<D3D12Buffer*>(group.Resource->AsBuffer())->GetD3D12Resource();
		ID3D12Heap* const heap = group.Heap != nullptr ? ToD3D12GpuHeap(group.Heap).Heap.Get() : nullptr;

		const u32 endRangeIndex = group.FirstRangeIndex + group.RangeCount;
		for(u32 firstRangeIndex = group.FirstRangeIndex; firstRangeIndex < endRangeIndex; firstRangeIndex += kMaximumRangeCountPerCall)
		{
			const u32 rangeCount = std::min(kMaximumRangeCountPerCall, endRangeIndex - firstRangeIndex);
			mPageMappingCommandQueue->UpdateTileMappings(resource, rangeCount, &regionCoordinates[firstRangeIndex], &regionSizes[firstRangeIndex], heap, rangeCount,
				&rangeFlags[firstRangeIndex], &heapRangeFirstTileIndices[firstRangeIndex], &rangeTileCounts[firstRangeIndex], D3D12_TILE_MAPPING_FLAG_NONE);
		}
	}

	mPageMappingCommandQueue->Signal(fence, signalFence.Value);
	mLastPageMappingFence = fence;
	mLastPageMappingFenceValue = signalFence.Value;

	LogDebugLayerMessages();
}

void D3D12GpuDevice::RefreshCompletionState(GpuQueue& queue, bool forceWait, u64 lastFenceValue)
{
	static_cast<D3D12GpuQueue&>(queue).RefreshCompletionState(forceWait, lastFenceValue);
}

u64 D3D12GpuDevice::GetLastSubmittedFenceValue(const GpuQueue& queue) const
{
	return static_cast<const D3D12GpuQueue&>(queue).GetLastSignaledFenceValue();
}

u64 D3D12GpuDevice::GetNextSubmitFenceValue(const GpuQueue& queue) const
{
	return static_cast<const D3D12GpuQueue&>(queue).GetNextFenceValue();
}

void D3D12GpuDevice::ExecuteWaitUntilIdle()
{
	for (u32 queueTypeIndex = 0; queueTypeIndex < GQT_COUNT; queueTypeIndex++)
	{
		const u32 queueCount = GetQueueCount((GpuQueueType)queueTypeIndex);
		for (u32 queueIndex = 0; queueIndex < queueCount; queueIndex++)
		{
			const TShared<D3D12GpuQueue> queue = std::static_pointer_cast<D3D12GpuQueue>(GetQueue((GpuQueueType)queueTypeIndex, queueIndex));
			if (queue)
				queue->WaitUntilIdleNative();
		}
	}

	// A null event blocks until the fence reaches the value
	if(mLastPageMappingFence != nullptr)
		mLastPageMappingFence->SetEventOnCompletion(mLastPageMappingFenceValue, nullptr);
}

void D3D12GpuDevice::ExecuteWaitUntilIdle(GpuQueue& queue)
{
	static_cast<D3D12GpuQueue&>(queue).WaitUntilIdleNative();
}

void D3D12GpuDevice::BeginFrame()
{
	ASSERT_IF_NOT_RENDER_THREAD
}

D3D12HeapClass D3D12GpuDevice::GetBufferHeapClass(GpuBufferType type, GpuBufferMemory memory, GpuBufferFlags flags) const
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
		return fnGetMappedSystemMemoryClass(mUploadHeapMemory);
	case GpuBufferType::StagingRead:
		return fnGetMappedSystemMemoryClass(mReadbackHeapMemory);
	default:
		break;
	}

	// Pages of virtual buffers come from the page pool (see GetPagePool())
	if(flags.IsSet(GpuBufferFlag::Virtual))
		return D3D12HeapClass::DefaultBuffer;

	// Unified memory is system memory, which never falls back
	const bool isUnified = mCapabilities.HasCapability(RSC_UNIFIED_MEMORY);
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

D3D12HeapClass D3D12GpuDevice::GetTextureHeapClass(const D3D12_RESOURCE_DESC& resourceDesc)
{
	const bool isRenderTarget = (resourceDesc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) != 0;
	if(isRenderTarget)
		return resourceDesc.SampleDesc.Count > 1 ? D3D12HeapClass::DefaultMsaaRenderTargetTexture : D3D12HeapClass::DefaultRenderTargetTexture;

	return resourceDesc.SampleDesc.Count > 1 ? D3D12HeapClass::DefaultMsaaTexture : D3D12HeapClass::DefaultTexture;
}

D3D12HeapCreateInformation D3D12GpuDevice::GetHeapCreateInformation(D3D12HeapClass heapClass) const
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

D3D12GpuDevice::GpuMemoryAllocator& D3D12GpuDevice::GetOrCreateGpuMemoryAllocator(D3D12HeapClass heapClass)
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

D3D12GpuDevice::LinearPagePool& D3D12GpuDevice::GetOrCreateLinearPagePool(D3D12HeapClass heapClass)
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

HRESULT D3D12GpuDevice::CreateResource(const D3D12_RESOURCE_DESC& resourceDesc, D3D12HeapClass heapClass, D3D12_BARRIER_LAYOUT initialLayout, const D3D12_CLEAR_VALUE* optimizedClearValue, ComPtr<ID3D12Resource>& outResource, GpuAllocation& outAllocation)
{
	return CreateResource(resourceDesc, GpuAllocation::CreatePending(GetOrCreateGpuMemoryAllocator(heapClass)), initialLayout, optimizedClearValue, outResource, outAllocation);
}

HRESULT D3D12GpuDevice::CreateResource(const D3D12_RESOURCE_DESC& resourceDesc, const GpuAllocation& requestedAllocation, D3D12_BARRIER_LAYOUT initialLayout, const D3D12_CLEAR_VALUE* optimizedClearValue, ComPtr<ID3D12Resource>& outResource, GpuAllocation& outAllocation)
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
		const D3D12_RESOURCE_ALLOCATION_INFO allocationInfo = mDevice->GetResourceAllocationInfo(0, 1, &resourceDesc);
		if(allocationInfo.SizeInBytes == UINT64_MAX || allocationInfo.Alignment == 0 || allocationInfo.Alignment > UINT32_MAX)
			return E_INVALIDARG;

		if(!requestedAllocation.Allocator->TryAllocate(allocationInfo.SizeInBytes, (u32)allocationInfo.Alignment, outAllocation))
			return E_OUTOFMEMORY;
	}
	else
		outAllocation = requestedAllocation;

	B3D_ASSERT(outAllocation.HasMemory());

	D3D12GpuHeap& heap = ToD3D12GpuHeap(outAllocation.Heap);
	const HRESULT hr = mEnhancedDevice->CreatePlacedResource2(heap.Heap.Get(), outAllocation.Offset,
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

void D3D12GpuDevice::FreeMemory(GpuAllocation& allocation)
{
	if(!allocation.IsOwned())
		return;

	allocation.Allocator->Free(allocation);
}

namespace
{
	/** Returns a human-readable name for a DRED auto-breadcrumb operation. */
	const char* GetBreadcrumbOperationName(D3D12_AUTO_BREADCRUMB_OP operation)
	{
		switch (operation)
		{
		case D3D12_AUTO_BREADCRUMB_OP_SETMARKER: return "SetMarker";
		case D3D12_AUTO_BREADCRUMB_OP_BEGINEVENT: return "BeginEvent";
		case D3D12_AUTO_BREADCRUMB_OP_ENDEVENT: return "EndEvent";
		case D3D12_AUTO_BREADCRUMB_OP_DRAWINSTANCED: return "DrawInstanced";
		case D3D12_AUTO_BREADCRUMB_OP_DRAWINDEXEDINSTANCED: return "DrawIndexedInstanced";
		case D3D12_AUTO_BREADCRUMB_OP_EXECUTEINDIRECT: return "ExecuteIndirect";
		case D3D12_AUTO_BREADCRUMB_OP_DISPATCH: return "Dispatch";
		case D3D12_AUTO_BREADCRUMB_OP_COPYBUFFERREGION: return "CopyBufferRegion";
		case D3D12_AUTO_BREADCRUMB_OP_COPYTEXTUREREGION: return "CopyTextureRegion";
		case D3D12_AUTO_BREADCRUMB_OP_COPYRESOURCE: return "CopyResource";
		case D3D12_AUTO_BREADCRUMB_OP_RESOLVESUBRESOURCE: return "ResolveSubresource";
		case D3D12_AUTO_BREADCRUMB_OP_CLEARRENDERTARGETVIEW: return "ClearRenderTargetView";
		case D3D12_AUTO_BREADCRUMB_OP_CLEARUNORDEREDACCESSVIEW: return "ClearUnorderedAccessView";
		case D3D12_AUTO_BREADCRUMB_OP_CLEARDEPTHSTENCILVIEW: return "ClearDepthStencilView";
		case D3D12_AUTO_BREADCRUMB_OP_RESOURCEBARRIER: return "ResourceBarrier";
		case D3D12_AUTO_BREADCRUMB_OP_EXECUTEBUNDLE: return "ExecuteBundle";
		case D3D12_AUTO_BREADCRUMB_OP_PRESENT: return "Present";
		case D3D12_AUTO_BREADCRUMB_OP_RESOLVEQUERYDATA: return "ResolveQueryData";
		case D3D12_AUTO_BREADCRUMB_OP_BEGINSUBMISSION: return "BeginSubmission";
		case D3D12_AUTO_BREADCRUMB_OP_ENDSUBMISSION: return "EndSubmission";
		case D3D12_AUTO_BREADCRUMB_OP_WRITEBUFFERIMMEDIATE: return "WriteBufferImmediate";
		case D3D12_AUTO_BREADCRUMB_OP_BUILDRAYTRACINGACCELERATIONSTRUCTURE: return "BuildRaytracingAccelerationStructure";
		case D3D12_AUTO_BREADCRUMB_OP_EMITRAYTRACINGACCELERATIONSTRUCTUREPOSTBUILDINFO: return "EmitRaytracingAccelerationStructurePostbuildInfo";
		case D3D12_AUTO_BREADCRUMB_OP_COPYRAYTRACINGACCELERATIONSTRUCTURE: return "CopyRaytracingAccelerationStructure";
		case D3D12_AUTO_BREADCRUMB_OP_DISPATCHRAYS: return "DispatchRays";
		case D3D12_AUTO_BREADCRUMB_OP_SETPIPELINESTATE1: return "SetPipelineState1";
		default: return "<other>";
		}
	}
} // namespace

void D3D12GpuDevice::LogDeviceRemovalBreadcrumbs()
{
#if B3D_BUILD_TYPE_DEVELOPMENT
	// DRED 1.2 (GetAutoBreadcrumbsOutput1) additionally carries per-breadcrumb context strings - the BeginEvent
	// marker names - which identify the hanging render pass by name.
	ComPtr<ID3D12DeviceRemovedExtendedData1> dred;
	if (FAILED(mDevice.As(&dred)))
		return;

	D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 breadcrumbs = {};
	if (SUCCEEDED(dred->GetAutoBreadcrumbsOutput1(&breadcrumbs)))
	{
		for (const D3D12_AUTO_BREADCRUMB_NODE1* node = breadcrumbs.pHeadAutoBreadcrumbNode; node != nullptr; node = node->pNext)
		{
			const u32 completedOperationCount = node->pLastBreadcrumbValue != nullptr ? *node->pLastBreadcrumbValue : 0;
			const u32 totalOperationCount = node->BreadcrumbCount;

			// Fully completed command lists are not where the hang is
			if (completedOperationCount == totalOperationCount)
				continue;

			String commandListName = "<unnamed>";
			if (node->pCommandListDebugNameA != nullptr)
				commandListName = node->pCommandListDebugNameA;
			else if (node->pCommandListDebugNameW != nullptr)
				commandListName = UTF8::FromWide(WString(node->pCommandListDebugNameW));

			B3D_LOG(Error, LogRenderBackend, "DRED: Command list '{0}' hung at op {1}/{2}.", commandListName, completedOperationCount, totalOperationCount);

			// Gather the marker strings so operations can be annotated with the pass they belong to
			UnorderedMap<u32, String> contextsByOperationIndex;
			for (u32 contextIndex = 0; contextIndex < node->BreadcrumbContextsCount; contextIndex++)
			{
				const D3D12_DRED_BREADCRUMB_CONTEXT& context = node->pBreadcrumbContexts[contextIndex];
				contextsByOperationIndex[context.BreadcrumbIndex] = UTF8::FromWide(WString(context.pContextString));
			}

			// Log the event markers preceding the hang (the innermost ones identify the active pass)
			for (i32 operationIndex = (i32)completedOperationCount; operationIndex >= 0; operationIndex--)
			{
				if (const auto contextIterator = contextsByOperationIndex.find((u32)operationIndex); contextIterator != contextsByOperationIndex.end())
				{
					B3D_LOG(Error, LogRenderBackend, "DRED:   last marker before hang: op[{0}] '{1}'", operationIndex, contextIterator->second);
					break;
				}
			}

			// Log the operations surrounding the hang point for context
			const u32 contextStart = completedOperationCount >= 10 ? completedOperationCount - 10 : 0;
			const u32 contextEnd = Math::Min(completedOperationCount + 4, totalOperationCount);
			for (u32 operationIndex = contextStart; operationIndex < contextEnd; operationIndex++)
			{
				String annotation;
				if (const auto contextIterator = contextsByOperationIndex.find(operationIndex); contextIterator != contextsByOperationIndex.end())
					annotation = " '" + contextIterator->second + "'";

				B3D_LOG(Error, LogRenderBackend, "DRED:   op[{0}]{1} {2}{3}", operationIndex, operationIndex == completedOperationCount ? " <-- HUNG" : "", GetBreadcrumbOperationName(node->pCommandHistory[operationIndex]), annotation);
			}
		}
	}

	D3D12_DRED_PAGE_FAULT_OUTPUT pageFault = {};
	if (SUCCEEDED(dred->GetPageFaultAllocationOutput(&pageFault)) && pageFault.PageFaultVA != 0)
		B3D_LOG(Error, LogRenderBackend, "DRED: Page fault at GPU VA {0:x}.", pageFault.PageFaultVA);
#endif
}

void D3D12GpuDevice::LogDebugLayerMessages()
{
#if B3D_BUILD_TYPE_DEVELOPMENT
	ComPtr<ID3D12InfoQueue> infoQueue;
	if (FAILED(mDevice.As(&infoQueue)))
		return;

	// On device removal, log the DRED breadcrumbs (which command hung) once, before the queued messages
	if (mDevice->GetDeviceRemovedReason() != S_OK && !mLoggedDeviceRemoval)
	{
		mLoggedDeviceRemoval = true;
		LogDeviceRemovalBreadcrumbs();
	}

	const u64 messageCount = infoQueue->GetNumStoredMessages();
	for (u64 messageIndex = 0; messageIndex < messageCount; messageIndex++)
	{
		SIZE_T messageLength = 0;
		if (FAILED(infoQueue->GetMessage(messageIndex, nullptr, &messageLength)) || messageLength == 0)
			continue;

		Vector<u8> storage(messageLength);
		D3D12_MESSAGE* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
		if (FAILED(infoQueue->GetMessage(messageIndex, message, &messageLength)))
			continue;

		const StringView text(message->pDescription, (u32)message->DescriptionByteLength > 0 ? (u32)message->DescriptionByteLength - 1 : 0);
		if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR)
			B3D_LOG(Error, LogRenderBackend, "D3D12 validation: {0}", text);
		else if (message->Severity == D3D12_MESSAGE_SEVERITY_WARNING)
			B3D_LOG(Warning, LogRenderBackend, "D3D12 validation: {0}", text);
	}

	infoQueue->ClearStoredMessages();
#endif
}

void D3D12GpuDevice::ConvertProjectionMatrix(const Matrix4& input, Matrix4& outMatrix)
{
	outMatrix = input;

	// Convert the depth range from [-1,1] to [0,1]. Unlike Vulkan, no Y-axis flip is required.
	outMatrix[2][0] = (outMatrix[2][0] + outMatrix[3][0]) / 2;
	outMatrix[2][1] = (outMatrix[2][1] + outMatrix[3][1]) / 2;
	outMatrix[2][2] = (outMatrix[2][2] + outMatrix[3][2]) / 2;
	outMatrix[2][3] = (outMatrix[2][3] + outMatrix[3][3]) / 2;
}

GpuUniformBufferInformation D3D12GpuDevice::GenerateUniformBufferInformation(const String& name, TArray<GpuUniformBufferMemberInformation>& inOutUniforms)
{
	GpuUniformBufferInformation uniformBufferInformation;
	uniformBufferInformation.Size = 0; // In multiples of 4 bytes
	uniformBufferInformation.IsShareable = true;
	uniformBufferInformation.Name = name;
	uniformBufferInformation.Slot = 0;
	uniformBufferInformation.Set = 0;

	// The engine's uniform block definitions are authored to lay out identically under std140 and HLSL constant
	// buffer packing, so the shared std140 helper computes the sizes and offsets (same as the other backends)
	for (GpuUniformBufferMemberInformation& member : inOutUniforms)
	{
		u32 size; // In multiples of 4 bytes
		if (member.Type == GPDT_STRUCT)
		{
			// Structs are always aligned and rounded up to vec4 (16 bytes)
			size = Math::DivideAndRoundUp(member.ElementSize, 16U) * 4;
			uniformBufferInformation.Size = Math::DivideAndRoundUp(uniformBufferInformation.Size, 4U) * 4;
		}
		else
		{
			size = GpuBackendUtility::CalcStd140MemberSizeAndOffset(member.Type, member.ArraySize, uniformBufferInformation.Size);
		}

		member.ElementSize = size;
		member.ArrayElementStride = size;
		member.CpuOffset = uniformBufferInformation.Size;
		member.GpuOffset = 0;
		uniformBufferInformation.Size += size * member.ArraySize;
		member.ParentUniformBufferSlot = 0;
		member.ParentUniformBufferSet = 0;
	}

	// Constant buffer size must always be a multiple of 16 bytes (4 words)
	if (uniformBufferInformation.Size % 4 != 0)
		uniformBufferInformation.Size += (4 - (uniformBufferInformation.Size % 4));

	return uniformBufferInformation;
}

float D3D12GpuDevice::ConvertTimestampToMilliseconds(u64 timestamp)
{
	if (mTimestampFrequency == 0)
		return 0.0f;

	const double millisecondsPerTick = 1000.0 / (double)mTimestampFrequency;
	return (float)((double)timestamp * millisecondsPerTick);
}

void D3D12GpuDevice::InitializeCapabilities()
{
	DXGI_ADAPTER_DESC3 adapterDesc;
	mAdapter->GetDesc3(&adapterDesc);

	D3D12_FEATURE_DATA_D3D12_OPTIONS1 options = {};
	const HRESULT optionsResult = mDevice->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &options, sizeof(options));
	if(FAILED(optionsResult))
		B3D_LOG(Fatal, LogRenderBackend, "Failed to query D3D12_OPTIONS1 on the selected device (hr={0}).", (u32)optionsResult);

	char deviceName[128];
	wcstombs(deviceName, adapterDesc.Description, sizeof(deviceName));

	mCapabilities.DeviceName = deviceName;
	mCapabilities.BackendName = "DirectX12";

	mCapabilities.VertexBufferCount = D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT;
	mCapabilities.RenderTargetCount = D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT;

	mCapabilities.SampledTexturesPerStage[GPT_VERTEX_PROGRAM] = D3D12_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;
	mCapabilities.SampledTexturesPerStage[GPT_FRAGMENT_PROGRAM] = D3D12_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;
	mCapabilities.SampledTexturesPerStage[GPT_COMPUTE_PROGRAM] = D3D12_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;

	mCapabilities.UniformBufferCountPerStage[GPT_VERTEX_PROGRAM] = D3D12_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
	mCapabilities.UniformBufferCountPerStage[GPT_FRAGMENT_PROGRAM] = D3D12_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
	mCapabilities.UniformBufferCountPerStage[GPT_COMPUTE_PROGRAM] = D3D12_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;

	mCapabilities.StorageTexturesPerStage[GPT_FRAGMENT_PROGRAM] = D3D12_UAV_SLOT_COUNT;
	mCapabilities.StorageTexturesPerStage[GPT_COMPUTE_PROGRAM] = D3D12_UAV_SLOT_COUNT;

	// Constant buffer addresses (root CBVs and suballocation offsets alike) must be 256-byte aligned in D3D12
	mCapabilities.MinimumUniformBufferOffsetAlignment = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;
	mCapabilities.MaximumPushConstantSize = kMaxPushConstantSizeInBytes;
	mCapabilities.MinimumWaveLaneCount = options.WaveLaneCountMin;
	mCapabilities.MaximumWaveLaneCount = options.WaveLaneCountMax;

	mCapabilities.SetCapability(RSC_TEXTURE_COMPRESSION_BC);
	mCapabilities.SetCapability(RSC_GEOMETRY_PROGRAM);
	mCapabilities.SetCapability(RSC_COMPUTE_PROGRAM);
	mCapabilities.SetCapability(RSC_LOAD_STORE);
	mCapabilities.SetCapability(RSC_LOAD_STORE_MSAA);
	mCapabilities.SetCapability(RSC_BYTECODE_CACHING);
	mCapabilities.SetCapability(RSC_TEXTURE_VIEWS);
	mCapabilities.SetCapability(RSC_RENDER_TARGET_LAYERS);
	mCapabilities.SetCapability(RSC_TIMER_QUERIES);
	if(options.WaveOps)
		mCapabilities.SetCapability(RSC_WAVE_OPERATIONS);

	if(mSupportsBindlessResources)
	{
		mCapabilities.SetCapability(RSC_BINDLESS_RESOURCES);

		// The table regions follow the bindless regions in the shader-visible heaps
		mCapabilities.MaximumBindlessResourceCount = D3D12_MAX_SHADER_VISIBLE_DESCRIPTOR_HEAP_SIZE_TIER_2 - D3D12DescriptorManager::kResourceTableDescriptorCount;
		mCapabilities.MaximumBindlessSamplerCount = D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE - D3D12DescriptorManager::kSamplerTableDescriptorCount;
	}

	// Heaps are custom heaps, in the memory of a heap type on this adapter. Unlike upload and readback heaps, custom heaps in their
	// memory are both read and written by GPU copies.
	const auto fnGetHeapMemory = [this](D3D12_HEAP_TYPE heapType)
	{
		const D3D12_HEAP_PROPERTIES heapProperties = mDevice->GetCustomHeapProperties(0, heapType);
		return D3D12HeapMemory(heapProperties.CPUPageProperty, heapProperties.MemoryPoolPreference);
	};

	mDefaultHeapMemory = fnGetHeapMemory(D3D12_HEAP_TYPE_DEFAULT);
	mGpuUploadHeapMemory = fnGetHeapMemory(D3D12_HEAP_TYPE_GPU_UPLOAD);
	mUploadHeapMemory = fnGetHeapMemory(D3D12_HEAP_TYPE_UPLOAD);
	mReadbackHeapMemory = fnGetHeapMemory(D3D12_HEAP_TYPE_READBACK);

	// UMA adapters share memory with the CPU. The CPU can write the local memory of a discrete GPU through GPU upload heaps, which need
	// Resizable BAR. Older runtimes fail the queries, which counts as unsupported.
	D3D12_FEATURE_DATA_ARCHITECTURE1 architecture = {};
	const bool hasArchitecture = SUCCEEDED(mDevice->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE1, &architecture, sizeof(architecture)));

	D3D12_FEATURE_DATA_D3D12_OPTIONS16 options16 = {};
	const bool hasOptions16 = SUCCEEDED(mDevice->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS16, &options16, sizeof(options16)));

	if(hasArchitecture && architecture.UMA)
	{
		mCapabilities.SetCapability(RSC_UNIFIED_MEMORY);

		// GPU memory is mappable in custom heaps when the GPU reads CPU-cached memory at full speed (CacheCoherentUMA). Elsewhere (AMD) the GPU
		// reads every CPU-visible heap more slowly than default heaps. Without cache coherence, the CPU writes mapped GPU memory uncached, as
		// it writes upload heaps.
		mHasFullSpeedMappableGpuMemory = architecture.CacheCoherentUMA || gGpuForceDirectGpuBufferWrites.Get();

		B3D_LOG(Info, LogRenderBackend, "D3D12: Unified memory is {0}cache coherent, so buffers in GpuBufferMemory::Device memory are {1}.",
			architecture.CacheCoherentUMA ? "" : "not ", mHasFullSpeedMappableGpuMemory ? "mapped" : "updated through staging buffers");
	}
	else if(gGpuResizableBar.Get() && hasOptions16 && options16.GPUUploadHeapSupported)
	{
		mCapabilities.SetCapability(RSC_RESIZABLE_BAR);
		mHasFullSpeedMappableGpuMemory = true;
	}

	// Ray tracing needs tier 1.1, which adds inline ray tracing to tier 1.0's acceleration structures and pipelines. The limits are API constants.
	D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5 = {};
	const bool hasOptions5 = SUCCEEDED(mDevice->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5)));
	if(gGpuRayTracing.Get() && hasOptions5 && options5.RaytracingTier >= D3D12_RAYTRACING_TIER_1_1)
	{
		B3D_LOG(Info, LogRenderBackend, "D3D12: Ray tracing tier {0}.{1}.", (u32)options5.RaytracingTier / 10, (u32)options5.RaytracingTier % 10);

		GpuRayTracingCapabilities& rayTracing = mCapabilities.RayTracing;
		rayTracing.ScratchOffsetAlignment = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT;
		rayTracing.InstanceSize = sizeof(D3D12_RAYTRACING_INSTANCE_DESC);
		rayTracing.MaximumInstanceCount = D3D12_RAYTRACING_MAX_INSTANCES_PER_TOP_LEVEL_ACCELERATION_STRUCTURE;
		rayTracing.MaximumGeometryCount = D3D12_RAYTRACING_MAX_GEOMETRIES_PER_BOTTOM_LEVEL_ACCELERATION_STRUCTURE;
		rayTracing.MaximumPrimitiveCount = D3D12_RAYTRACING_MAX_PRIMITIVES_PER_BOTTOM_LEVEL_ACCELERATION_STRUCTURE;

		// An acceleration structure view is an ordinary descriptor in the shader-visible heap
		rayTracing.SupportsBindlessAccelerationStructures = mSupportsBindlessResources;

		// Serialized data starts with a D3D12_SERIALIZED_RAYTRACING_ACCELERATION_STRUCTURE_HEADER, and copies to and from memory use
		// the alignment of acceleration structures
		rayTracing.SupportsSerialization = true;
		rayTracing.SerializedHeaderSize = sizeof(D3D12_SERIALIZED_RAYTRACING_ACCELERATION_STRUCTURE_HEADER);
		rayTracing.SerializedDataAlignment = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT;

		mCapabilities.SetCapability(RSC_ACCELERATION_STRUCTURES);
		mCapabilities.SetCapability(RSC_RAY_QUERY);

		rayTracing.ShaderGroupHandleSize = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;
		rayTracing.ShaderRecordAlignment = D3D12_RAYTRACING_SHADER_RECORD_BYTE_ALIGNMENT;
		rayTracing.ShaderTableAlignment = D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT;
		rayTracing.MaximumShaderRecordStride = D3D12_RAYTRACING_MAX_SHADER_RECORD_STRIDE;
		rayTracing.MaximumRecursionDepth = D3D12_RAYTRACING_MAX_DECLARABLE_TRACE_RECURSION_DEPTH;
		rayTracing.MaximumHitAttributeSize = D3D12_RAYTRACING_MAX_ATTRIBUTE_SIZE_IN_BYTES;
		rayTracing.SupportsCallablePrograms = true;

		mCapabilities.SetCapability(RSC_RAY_TRACING_PIPELINE);
	}

	// Virtual buffers and textures are reserved resources, whose pages the page mapping queue maps. Half of the process's GPU address space is
	// left to resources with memory of their own.
	D3D12_FEATURE_DATA_GPU_VIRTUAL_ADDRESS_SUPPORT virtualAddressSupport = {};
	const bool hasVirtualAddressSupport = SUCCEEDED(mDevice->CheckFeatureSupport(D3D12_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT, &virtualAddressSupport, sizeof(virtualAddressSupport)));
	if(gGpuVirtualMemory && mTiledResourcesTier >= D3D12_TILED_RESOURCES_TIER_1 && hasVirtualAddressSupport && virtualAddressSupport.MaxGPUVirtualAddressBitsPerProcess > 0)
	{
		// Page mappings execute on a copy queue of their own, so they don't wait for earlier work on the engine's queues
		D3D12_COMMAND_QUEUE_DESC pageMappingQueueDescription = {};
		pageMappingQueueDescription.Type = D3D12_COMMAND_LIST_TYPE_COPY;

		const HRESULT queueResult = mDevice->CreateCommandQueue(&pageMappingQueueDescription, IID_PPV_ARGS(&mPageMappingCommandQueue));
		if(SUCCEEDED(queueResult))
			mPageMappingCommandQueue->SetName(L"Page mapping queue");
		else
			B3D_LOG(Warning, LogRenderBackend, "D3D12: Failed to create the page mapping queue (hr={0}), so virtual buffers are not supported.", (u32)queueResult);
	}

	if(mPageMappingCommandQueue != nullptr)
	{
		B3D_LOG(Info, LogRenderBackend, "D3D12: Tiled resources tier {0}, {1}-bit GPU addresses.", (u32)mTiledResourcesTier, virtualAddressSupport.MaxGPUVirtualAddressBitsPerProcess);

		GpuVirtualMemoryCapabilities& virtualMemory = mCapabilities.VirtualMemory;
		virtualMemory.MaximumVirtualSize = 1ull << (std::min(virtualAddressSupport.MaxGPUVirtualAddressBitsPerProcess, 64u) - 1);
		virtualMemory.SupportsPageAliasing = true;
		virtualMemory.ReadsZeroFromUncommittedPages = mTiledResourcesTier >= D3D12_TILED_RESOURCES_TIER_2;

		mCapabilities.SetCapability(RSC_VIRTUAL_BUFFERS);

		// Tier 1 has no virtual textures, since reading a tile without memory is undefined there. Texture arrays with mip levels smaller than
		// a tile need tier 4.
		if(mTiledResourcesTier >= D3D12_TILED_RESOURCES_TIER_2)
		{
			virtualMemory.SupportsMipmappedTextureArrays = mTiledResourcesTier >= D3D12_TILED_RESOURCES_TIER_4;
			mCapabilities.SetCapability(RSC_VIRTUAL_TEXTURES);
		}
	}

	mCapabilities.Conventions.NdcYAxis = GpuBackendConventions::Axis::Up;
	mCapabilities.Conventions.MatrixOrder = GpuBackendConventions::MatrixOrder::ColumnMajor;

	switch (adapterDesc.VendorId)
	{
	case 0x10DE:
		mCapabilities.DeviceVendor = GPU_NVIDIA;
		break;
	case 0x1002:
	case 0x1022:
		mCapabilities.DeviceVendor = GPU_AMD;
		break;
	case 0x163C:
	case 0x8086:
	case 0x8087:
		mCapabilities.DeviceVendor = GPU_INTEL;
		break;
	default:
		mCapabilities.DeviceVendor = GPU_UNKNOWN;
		break;
	}
}
