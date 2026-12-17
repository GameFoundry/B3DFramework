//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DVulkanGpuMemoryManager.h"
#include "B3DVulkanGpuDevice.h"
#include "B3DVulkanGpuBuffer.h"
#include "B3DVulkanTexture.h"
#include "GpuBackend/B3DGpuBackend.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/B3DGpuDeviceCapabilities.h"
#include "GpuBackend/Allocators/B3DGpuTransientHeapPool.h"
#include "GpuBackend/Allocators/B3DGpuPagePool.h"
#include "Image/B3DTexture.h"
#include "Utility/B3DBitwise.h"

#include <algorithm>

using namespace b3d;
using namespace b3d::render;

namespace
{
	/**
	 * Builds a VkMappedMemoryRange for @p [offset, offset+size) within @p allocation, expanding
	 * the range outward so the resulting offset and size satisfy
	 * - offset must be a multiple of nonCoherentAtomSize
	 * - size must be a multiple of nonCoherentAtomSize, OR offset+size must equal the device memory size.
	 *
	 * The allocator places allocations at offsets driven by the resource's required alignment, which
	 * is generally smaller than nonCoherentAtomSize (typically 64–256 bytes). Rounding the offset
	 * down and the end up always stays within the bounds of the parent device memory because the heap
	 * itself is sized to whole multiples of nonCoherentAtomSize per Vulkan spec.
	 */
	VkMappedMemoryRange BuildNonCoherentMappedMemoryRange(const VulkanAllocationResult& allocation, VkDeviceSize offset, VkDeviceSize size, VkDeviceSize atom)
	{
		const VkDeviceSize absOffset = allocation.Allocation.Offset + offset;
		const VkDeviceSize absEnd = (size == VK_WHOLE_SIZE) ? (allocation.Allocation.Offset + allocation.Allocation.Size) : (absOffset + size);

		const VkDeviceSize atomMask = atom - 1;
		const VkDeviceSize alignedOffset = atom > 1 ? (absOffset & ~atomMask) : absOffset;
		VkDeviceSize alignedEnd = atom > 1 ? ((absEnd + atomMask) & ~atomMask) : absEnd;

		const VulkanGpuHeap& heap = ToVulkanGpuHeap(allocation.Allocation.Heap);

		// Clamp the end against the underlying device memory in case the upward round overruns its tail.
		alignedEnd = std::min(alignedEnd, heap.Size);

		VkMappedMemoryRange range = {};
		range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
		range.memory = heap.Memory;
		range.offset = alignedOffset;
		range.size = alignedEnd - alignedOffset;

		return range;
	}
}

VulkanGpuMemoryManager::VulkanGpuMemoryManager(VulkanGpuDevice& device, IGpuCompletionTracker& frameCompletionTracker)
	: mDevice(device)
{
	vkGetPhysicalDeviceMemoryProperties(device.GetPhysical(), &mMemoryProperties);

	// Several memory types can refer to the same heap. Count each device-local heap once.
	u64 localHeapCapacity = 0;
	u64 largestLocalHeapSize = 0;
	for(u32 heapIndex = 0; heapIndex < mMemoryProperties.memoryHeapCount; heapIndex++)
	{
		const VkMemoryHeap& heap = mMemoryProperties.memoryHeaps[heapIndex];
		if((heap.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) == 0)
			continue;

		localHeapCapacity += heap.size;
		largestLocalHeapSize = std::max(heap.size, largestLocalHeapSize);
	}

	if(localHeapCapacity > 0)
		mDeviceMemoryCapacity = localHeapCapacity;

	// GPU memory of a discrete GPU is mappable at full speed with Resizable BAR. With unified memory it depends on the memory type mapped GPU
	// memory is in.
	const GpuDeviceCapabilities& capabilities = device.GetCapabilities();
	if(capabilities.HasCapability(RSC_UNIFIED_MEMORY))
	{
		// GPU memory is mappable when the type VulkanGpuBuffer::GetMemoryFlags() picks for mapped GPU memory is the GPU's main
		// memory, not a small window of it (AMD, whose other CPU-visible memory the GPU reads more slowly), and isn't cached by the CPU (the
		// GPU may have to check the CPU's caches when reading it).
		const u32 gpuBufferTypeIndex = PickMemoryTypeIndex(~0u, VulkanMemoryFlags(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
		if(gpuBufferTypeIndex != VK_MAX_MEMORY_TYPES)
		{
			const VkMemoryType& gpuBufferType = mMemoryProperties.memoryTypes[gpuBufferTypeIndex];
			const bool isHostVisible = (gpuBufferType.propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
			const bool isCached = (gpuBufferType.propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0;
			const bool isMainMemory = mMemoryProperties.memoryHeaps[gpuBufferType.heapIndex].size >= largestLocalHeapSize;

			mHasFullSpeedMappableGpuMemory = isHostVisible && ((isMainMemory && !isCached) || gGpuForceDirectGpuBufferWrites.Get());
		}

		if(mHasFullSpeedMappableGpuMemory)
			B3D_LOG(Info, LogRenderBackend, "Vulkan: Buffers in GpuBufferMemory::Device memory are mapped in memory type {0}, which the GPU reads at full speed.", gpuBufferTypeIndex);
		else
			B3D_LOG(Info, LogRenderBackend, "Vulkan: Buffers in GpuBufferMemory::Device memory use staging buffers, since the GPU reads its CPU-visible memory more slowly.");
	}
	else
		mHasFullSpeedMappableGpuMemory = capabilities.HasCapability(RSC_RESIZABLE_BAR);

	mHeapBackend = B3DMakeUnique<VulkanHeapBackend>(device, mMemoryProperties);

	// Buffers and images of one Vulkan memory type share its transient heaps, so they reuse each other's memory. A pool creates no heap
	// until a resource is placed in it.
	for (u32 memoryTypeIndex = 0; memoryTypeIndex < mMemoryProperties.memoryTypeCount; memoryTypeIndex++)
	{
		TGpuTransientHeapPool<VulkanHeapBackend>::Configuration configuration;
		configuration.HeapCreateInformation.MemoryTypeBits = 1u << memoryTypeIndex;
		configuration.HeapCreateInformation.PropertyFlags = mMemoryProperties.memoryTypes[memoryTypeIndex].propertyFlags;
		configuration.Granularity = device.GetFeatures().GetPhysicalDeviceProperties().limits.bufferImageGranularity;
		configuration.CompletionTracker = &frameCompletionTracker;

		mTransientHeapPools[memoryTypeIndex] = AddTransientHeapPool(B3DMakeUnique<TGpuTransientHeapPool<VulkanHeapBackend>>(mHeapBackend.get(), configuration));
	}

	// Page pools are created up front, since the manager only registers pools during construction. A pool creates no heap until pages are
	// committed from it.
	if(capabilities.HasCapability(RSC_VIRTUAL_BUFFERS))
	{
		VulkanMemoryFlags virtualMemoryFlags;
		TOptional<VulkanMemoryFlags> virtualFallbackMemoryFlags;
		VulkanGpuBuffer::GetMemoryFlags(device, GpuBufferType::StructuredStorage, GpuBufferMemory::Device, GpuBufferFlag::Virtual, virtualMemoryFlags, virtualFallbackMemoryFlags);

		for (u32 memoryTypeIndex = 0; memoryTypeIndex < mMemoryProperties.memoryTypeCount; memoryTypeIndex++)
		{
			if(PickMemoryTypeIndex(1u << memoryTypeIndex, virtualMemoryFlags) == VK_MAX_MEMORY_TYPES)
				continue;

			TGpuPagePool<VulkanHeapBackend>::Configuration configuration;
			configuration.HeapCreateInformation.MemoryTypeBits = 1u << memoryTypeIndex;
			configuration.HeapCreateInformation.PropertyFlags = mMemoryProperties.memoryTypes[memoryTypeIndex].propertyFlags;
			configuration.CompletionTracker = &frameCompletionTracker;
			configuration.MaxEmptyHeapCount = 1;

			mPagePools[memoryTypeIndex] = AddPagePool(B3DMakeUnique<TGpuPagePool<VulkanHeapBackend>>(mHeapBackend.get(), configuration));
		}
	}
}

VulkanGpuMemoryManager::~VulkanGpuMemoryManager()
{
	// Transient resources are destroyed with the GpuWorkContexts that cache them, before the device. Virtual resources are destroyed by now,
	// and pages they still held are freed.
	DestroyPools();

	// Drain every per-memory-type allocator before tearing down the heap backend; the allocator
	// destructor releases all owned heaps via mHeapBackend, so the heap backend must outlive it.
	for (auto& entry : mGpuMemoryAllocators)
	{
		entry.second->ReclaimUnused(true);
		entry.second.reset();
	}

	mGpuMemoryAllocators.clear();

	// The transient linear allocators live on GpuWorkContexts (the renderer's render-thread context and
	// per-operation worker contexts), all destroyed before the device; their drained pages returned to
	// these shared pools. Destroy the pools before the heap backend, since each pool releases its
	// retained pages through mHeapBackend.
	for (u32 typeIndex = 0; typeIndex < VK_MAX_MEMORY_TYPES; typeIndex++)
		mLinearPagePools[typeIndex].reset();

	mHeapBackend.reset();
}

VulkanBuffer* VulkanGpuMemoryManager::CreateBuffer(const VulkanBufferCreateInformation& createInformation, const GpuAllocation& requestedAllocation, GpuAllocation& outAllocation)
{
	VkBuffer buffer;
	const VkResult createResult = vkCreateBuffer(mDevice.GetLogical(), &createInformation.VkCreateInfo, gVulkanAllocator, &buffer);
	B3D_ASSERT(createResult == VK_SUCCESS);
	(void)createResult;

	// Sparse buffers have no memory of their own. Page mappings bind memory to their pages.
	if((createInformation.VkCreateInfo.flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT) != 0)
	{
		B3D_ASSERT(!requestedAllocation.HasMemory() && !requestedAllocation.IsPending() && "A sparse buffer cannot be created at an allocation.");

		outAllocation = GpuAllocation();
		return mDevice.GetResourceManager().Create<VulkanBuffer>(createInformation, buffer, VulkanAllocationResult());
	}
	else
	{
		VkMemoryRequirements requirements = {};
		vkGetBufferMemoryRequirements(mDevice.GetLogical(), buffer, &requirements);

		// Matches GetMemoryRequirements()
		requirements.alignment = std::max<VkDeviceSize>(requirements.alignment, createInformation.MinimumAlignment);

		const VulkanAllocationResult allocation = ResolveAllocation(requestedAllocation, requirements);
		outAllocation = allocation.Allocation;

		return BindBufferToAllocation(createInformation, buffer, allocation);
	}
}

VulkanBuffer* VulkanGpuMemoryManager::CreateBuffer(const VulkanBufferCreateInformation& createInformation, const VulkanMemoryFlags& memoryFlags,
	const TOptional<VulkanMemoryFlags>& fallbackMemoryFlags)
{
	VkBuffer buffer;
	const VkResult createResult = vkCreateBuffer(mDevice.GetLogical(), &createInformation.VkCreateInfo, gVulkanAllocator, &buffer);
	B3D_ASSERT(createResult == VK_SUCCESS);
	(void)createResult;

	VkMemoryRequirements requirements = {};
	vkGetBufferMemoryRequirements(mDevice.GetLogical(), buffer, &requirements);
	requirements.alignment = std::max<VkDeviceSize>(requirements.alignment, createInformation.MinimumAlignment);

	const u32 memoryTypeIndex = PickMemoryTypeIndex(requirements.memoryTypeBits, memoryFlags);
	B3D_ASSERT(memoryTypeIndex != VK_MAX_MEMORY_TYPES && "No Vulkan memory type satisfies the requested buffer allocation flags.");

	const u32 fallbackMemoryTypeIndex = fallbackMemoryFlags ? PickMemoryTypeIndex(requirements.memoryTypeBits, *fallbackMemoryFlags) : VK_MAX_MEMORY_TYPES;
	const VulkanMemoryType memoryType(memoryTypeIndex, fallbackMemoryTypeIndex, false);
	const VulkanAllocationResult allocation = ResolveAllocation(GpuAllocation::CreatePending(GetOrCreateGpuMemoryAllocator(memoryType)), requirements);
	return BindBufferToAllocation(createInformation, buffer, allocation);
}

VulkanBuffer* VulkanGpuMemoryManager::BindBufferToAllocation(const VulkanBufferCreateInformation& createInformation, VkBuffer buffer, const VulkanAllocationResult& allocation)
{
	B3D_ASSERT(buffer != VK_NULL_HANDLE);
	B3D_ASSERT(allocation.Allocation.HasMemory());

	const VkResult bindResult = vkBindBufferMemory(mDevice.GetLogical(), buffer, ToVulkanGpuHeap(allocation.Allocation.Heap).Memory, allocation.Allocation.Offset);
	B3D_ASSERT(bindResult == VK_SUCCESS);
	(void)bindResult;

	return mDevice.GetResourceManager().Create<VulkanBuffer>(createInformation, buffer, allocation);
}

VulkanImage* VulkanGpuMemoryManager::CreateImage(const VulkanImageCreateInformation& createInformation, const VulkanMemoryFlags& memoryFlags)
{
	VkImage image;
	const VkResult createResult = vkCreateImage(mDevice.GetLogical(), &createInformation.CreateInfo, gVulkanAllocator, &image);
	B3D_ASSERT(createResult == VK_SUCCESS);
	(void)createResult;

	VkMemoryRequirements requirements = {};
	vkGetImageMemoryRequirements(mDevice.GetLogical(), image, &requirements);

	const u32 memoryTypeIndex = PickMemoryTypeIndex(requirements.memoryTypeBits, memoryFlags);
	B3D_ASSERT(memoryTypeIndex != VK_MAX_MEMORY_TYPES && "No Vulkan memory type satisfies the requested image allocation flags.");

	const VulkanMemoryType memoryType(memoryTypeIndex, VK_MAX_MEMORY_TYPES, createInformation.CreateInfo.tiling == VK_IMAGE_TILING_OPTIMAL);
	const VulkanAllocationResult allocation = ResolveAllocation(GpuAllocation::CreatePending(GetOrCreateGpuMemoryAllocator(memoryType)), requirements);
	return BindImageToAllocation(createInformation, image, allocation);
}

VulkanImage* VulkanGpuMemoryManager::CreateImage(const VulkanImageCreateInformation& createInformation, const GpuAllocation& requestedAllocation, GpuAllocation& outAllocation)
{
	B3D_ASSERT((createInformation.CreateInfo.flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT) == 0 && "Sparse images have no memory to allocate.");

	VkImage image;
	const VkResult createResult = vkCreateImage(mDevice.GetLogical(), &createInformation.CreateInfo, gVulkanAllocator, &image);
	B3D_ASSERT(createResult == VK_SUCCESS);
	(void)createResult;

	VkMemoryRequirements requirements = {};
	vkGetImageMemoryRequirements(mDevice.GetLogical(), image, &requirements);

	const VulkanAllocationResult allocation = ResolveAllocation(requestedAllocation, requirements);
	outAllocation = allocation.Allocation;

	return BindImageToAllocation(createInformation, image, allocation);
}

VulkanImage* VulkanGpuMemoryManager::CreateSparseImage(const VulkanImageCreateInformation& createInformation, const GpuVirtualTextureLayout& virtualLayout,
	VkDeviceSize mipTailOffset, VkDeviceSize mipTailStride)
{
	B3D_ASSERT((createInformation.CreateInfo.flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT) != 0 && "Only sparse images can be created without memory.");

	VkImage image;
	const VkResult createResult = vkCreateImage(mDevice.GetLogical(), &createInformation.CreateInfo, gVulkanAllocator, &image);
	B3D_ASSERT(createResult == VK_SUCCESS);
	(void)createResult;

	return mDevice.GetResourceManager().Create<VulkanImage>(createInformation, image, virtualLayout, mipTailOffset, mipTailStride);
}

VulkanImage* VulkanGpuMemoryManager::BindImageToAllocation(const VulkanImageCreateInformation& createInformation, VkImage image, const VulkanAllocationResult& allocation)
{
	B3D_ASSERT(image != VK_NULL_HANDLE);
	B3D_ASSERT(allocation.Allocation.HasMemory());

	const VkResult bindResult = vkBindImageMemory(mDevice.GetLogical(), image, ToVulkanGpuHeap(allocation.Allocation.Heap).Memory, allocation.Allocation.Offset);
	B3D_ASSERT(bindResult == VK_SUCCESS);
	(void)bindResult;

	return mDevice.GetResourceManager().Create<VulkanImage>(createInformation, image, allocation);
}

VulkanAllocationResult VulkanGpuMemoryManager::ResolveAllocation(const GpuAllocation& requestedAllocation, const VkMemoryRequirements& requirements) const
{
	VulkanAllocationResult output;
	if (requestedAllocation.IsPending())
	{
		const bool ok = requestedAllocation.Allocator->TryAllocate(requirements.size, (u32)requirements.alignment, output.Allocation);
		B3D_ASSERT(ok && "Allocator failed to satisfy the allocation request.");
		(void)ok;
	}
	else
		output.Allocation = requestedAllocation;

	B3D_ASSERT(output.Allocation.HasMemory());

	const VulkanGpuHeap& heap = ToVulkanGpuHeap(output.Allocation.Heap);
	B3D_ASSERT((requirements.memoryTypeBits & (1u << heap.MemoryTypeIndex)) != 0 && "Allocation's memory type cannot back the resource.");

	if (heap.Mapped != nullptr)
		output.MappedMemory = static_cast<u8*>(heap.Mapped) + output.Allocation.Offset;

	return output;
}

GpuMemoryRequirements VulkanGpuMemoryManager::GetMemoryRequirements(const TextureCreateInformation& createInformation) const
{
	VulkanTextureDescription description;
	VulkanTexture::BuildVulkanDescription(mDevice, TextureProperties(createInformation), description);

	VkDeviceImageMemoryRequirements query{};
	query.sType = VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS;
	query.pCreateInfo = &description.CreateInfo;

	VkMemoryRequirements2 requirements{};
	requirements.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;

	vkGetDeviceImageMemoryRequirements(mDevice.GetLogical(), &query, &requirements);

	const u32 memoryTypeIndex = PickMemoryTypeIndex(requirements.memoryRequirements.memoryTypeBits, description.MemoryFlags);
	B3D_ASSERT(memoryTypeIndex != VK_MAX_MEMORY_TYPES && "No Vulkan memory type satisfies the requested image allocation flags.");

	GpuMemoryRequirements output;
	output.MemoryType = VulkanMemoryType(memoryTypeIndex, VK_MAX_MEMORY_TYPES, description.CreateInfo.tiling == VK_IMAGE_TILING_OPTIMAL).Encode();
	output.Size = requirements.memoryRequirements.size;
	output.Alignment = requirements.memoryRequirements.alignment;
	return output;
}

GpuMemoryRequirements VulkanGpuMemoryManager::GetMemoryRequirements(const GpuBufferCreateInformation& createInformation) const
{
	VulkanMemoryFlags memoryFlags;
	TOptional<VulkanMemoryFlags> fallbackMemoryFlags;
	VulkanGpuBuffer::GetMemoryFlags(mDevice, createInformation.Type, createInformation.Memory, createInformation.Flags, memoryFlags, fallbackMemoryFlags);

	// Not allowed to have size 0 buffer
	const u32 size = b3d::GpuBuffer::CalculateTotalBufferSize(createInformation, mDevice);

	// VK_KHR_maintenance4: query the buffer's memory requirements straight from the create-info, with no
	// VkBuffer object. Matches the size and flags of VulkanGpuBuffer::CreateBuffer().
	VkBufferCreateInfo bufferInfo{};
	bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	bufferInfo.flags = VulkanGpuBuffer::GetVkBufferCreateFlags(mDevice, createInformation.Flags);
	bufferInfo.size = VulkanGpuBuffer::GetVkBufferSize(size != 0 ? size : 64, createInformation.Flags);
	bufferInfo.usage = VulkanGpuBuffer::GetVkBufferUsageFlags(mDevice, createInformation);

	// Match the sharing mode of VulkanGpuBuffer::CreateBuffer()
	const TInlineArray<u32, GQT_COUNT>& queueFamilies = mDevice.GetQueueFamilies();
	const bool usesConcurrentSharing = queueFamilies.Size() > 1;
	bufferInfo.sharingMode = usesConcurrentSharing ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE;
	bufferInfo.queueFamilyIndexCount = usesConcurrentSharing ? (u32)queueFamilies.Size() : 0;
	bufferInfo.pQueueFamilyIndices = usesConcurrentSharing ? queueFamilies.data() : nullptr;

	VkDeviceBufferMemoryRequirements query{};
	query.sType = VK_STRUCTURE_TYPE_DEVICE_BUFFER_MEMORY_REQUIREMENTS;
	query.pCreateInfo = &bufferInfo;

	VkMemoryRequirements2 requirements{};
	requirements.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;

	vkGetDeviceBufferMemoryRequirements(mDevice.GetLogical(), &query, &requirements);

	const u32 memoryTypeBits = requirements.memoryRequirements.memoryTypeBits;
	const u32 memoryTypeIndex = PickMemoryTypeIndex(memoryTypeBits, memoryFlags);
	B3D_ASSERT(memoryTypeIndex != VK_MAX_MEMORY_TYPES && "No Vulkan memory type satisfies the requested buffer allocation flags.");

	const u32 fallbackMemoryTypeIndex = fallbackMemoryFlags ? PickMemoryTypeIndex(memoryTypeBits, *fallbackMemoryFlags) : VK_MAX_MEMORY_TYPES;

	GpuMemoryRequirements output;
	output.MemoryType = VulkanMemoryType(memoryTypeIndex, fallbackMemoryTypeIndex, false).Encode();
	output.Size = requirements.memoryRequirements.size;
	output.Alignment = std::max<VkDeviceSize>(requirements.memoryRequirements.alignment, VulkanGpuBuffer::GetMinimumAlignment(mDevice, createInformation.Type, createInformation.Memory, createInformation.Flags));
	return output;
}

TOptional<u64> VulkanGpuMemoryManager::GetDeviceMemoryUsage() const
{
	return mHeapBackend->GetDeviceMemoryUsage();
}

IGpuAllocator& VulkanGpuMemoryManager::GetPersistentAllocator(GpuMemoryType encodedMemoryType)
{
	return GetOrCreateGpuMemoryAllocator(VulkanMemoryType::Decode(encodedMemoryType));
}

void VulkanGpuMemoryManager::GetPersistentAllocators(TArray<IGpuAllocator*>& outAllocators)
{
	Lock lock(mGpuMemoryAllocatorMutex);
	for (const auto& entry : mGpuMemoryAllocators)
		outAllocators.Add(entry.second.get());
}

void VulkanGpuMemoryManager::FreeMemory(VulkanAllocationResult& allocation)
{
	if (!allocation.Allocation.IsOwned())
		return;

	allocation.Allocation.Allocator->FreeAndReclaim(allocation.Allocation);
	allocation.MappedMemory = nullptr;
}

u8* VulkanGpuMemoryManager::MapMemory(const VulkanAllocationResult& allocation, VkDeviceSize offset) const
{
	B3D_ASSERT(allocation.MappedMemory != nullptr && "Allocation does not live in a host-visible / persistently-mapped heap.");
	return static_cast<u8*>(allocation.MappedMemory) + offset;
}

void VulkanGpuMemoryManager::UnmapMemory(const VulkanAllocationResult& /*allocation*/) const
{
	// No-op: heaps backing host-visible memory types are persistently mapped at heap creation.
}

void VulkanGpuMemoryManager::InvalidateMemory(const VulkanAllocationResult& allocation, VkDeviceSize offset, VkDeviceSize size) const
{
	if (!allocation.Allocation.HasMemory())
		return;

	const VkMappedMemoryRange range = BuildNonCoherentMappedMemoryRange(allocation, offset, size, mDevice.GetFeatures().GetPhysicalDeviceProperties().limits.nonCoherentAtomSize);

	const VkResult result = vkInvalidateMappedMemoryRanges(mDevice.GetLogical(), 1, &range);
	B3D_ASSERT(result == VK_SUCCESS);
	(void)result;
}

void VulkanGpuMemoryManager::FlushMemory(const VulkanAllocationResult& allocation, VkDeviceSize offset, VkDeviceSize size) const
{
	if (!allocation.Allocation.HasMemory())
		return;

	const VkMappedMemoryRange range = BuildNonCoherentMappedMemoryRange(allocation, offset, size, mDevice.GetFeatures().GetPhysicalDeviceProperties().limits.nonCoherentAtomSize);

	const VkResult result = vkFlushMappedMemoryRanges(mDevice.GetLogical(), 1, &range);
	B3D_ASSERT(result == VK_SUCCESS);
	(void)result;
}

u32 VulkanGpuMemoryManager::PickMemoryTypeIndex(u32 typeBits, const VulkanMemoryFlags& memoryFlags) const
{
	u32 bestIndex = VK_MAX_MEMORY_TYPES;
	u32 bestScore = 0;
	bool bestIsValid = false;

	for (u32 typeIndex = 0; typeIndex < mMemoryProperties.memoryTypeCount; typeIndex++)
	{
		if ((typeBits & (1u << typeIndex)) == 0)
			continue;

		const VkMemoryPropertyFlags flags = mMemoryProperties.memoryTypes[typeIndex].propertyFlags;
		if ((flags & memoryFlags.Required) != memoryFlags.Required || (flags & memoryFlags.Excluded) != 0)
			continue;

		// Score by number of preferred bits matched; ties resolved by lowest index.
		const u32 score = Bitwise::CountSetBits(flags & memoryFlags.Preferred);
		if (!bestIsValid || score > bestScore)
		{
			bestIsValid = true;
			bestScore = score;
			bestIndex = typeIndex;
		}
	}

	return bestIndex;
}

TGpuTlsfAllocator<VulkanHeapBackend>& VulkanGpuMemoryManager::GetOrCreateGpuMemoryAllocator(const VulkanMemoryType& memoryType)
{
	B3D_ASSERT(memoryType.Index < mMemoryProperties.memoryTypeCount);

	{
		Lock lock(mGpuMemoryAllocatorMutex);
		TUnique<TGpuTlsfAllocator<VulkanHeapBackend>>& slot = mGpuMemoryAllocators[memoryType.Encode()];
		if (slot != nullptr)
			return *slot;

		const VkMemoryPropertyFlags flags = mMemoryProperties.memoryTypes[memoryType.Index].propertyFlags;
		const bool isHostVisible = (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
		const bool isDeviceLocalOnly = (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0 && !isHostVisible;

		TGpuTlsfAllocator<VulkanHeapBackend>::Configuration configuration;
		configuration.InitialHeapSize = isDeviceLocalOnly && memoryType.IsOptimallyTiled ? (64ull * 1024 * 1024) : (16ull * 1024 * 1024);
		configuration.MaxHeapSize = 256ull * 1024 * 1024;
		configuration.GrowthFactor = 2;
		configuration.MaxEmptyHeapCount = 1;
		configuration.MinAllocationSize = 16;
		configuration.DeferralMode = GpuAllocatorFreeDeferralMode::ResourceLifecycle;
		configuration.HeapCreateInfo.MemoryTypeBits = (1u << memoryType.Index);
		configuration.HeapCreateInfo.PropertyFlags = flags;
		configuration.HeapCreateInfo.MapPersistently = isHostVisible;
		configuration.HeapCreateInfo.FallbackMemoryTypeIndex = memoryType.FallbackIndex;

		slot = B3DMakeUnique<TGpuTlsfAllocator<VulkanHeapBackend>>(mHeapBackend.get(), nullptr, configuration);
		return *slot;
	}
}

TGpuLinearPagePool<VulkanHeapBackend>& VulkanGpuMemoryManager::GetOrCreateLinearPagePool(u32 memoryTypeIndex)
{
	B3D_ASSERT(memoryTypeIndex < mMemoryProperties.memoryTypeCount);

	Lock lock(mLinearPagePoolMutex);
	TUnique<TGpuLinearPagePool<VulkanHeapBackend>>& slot = mLinearPagePools[memoryTypeIndex];
	if (slot != nullptr)
		return *slot;

	const VkMemoryPropertyFlags flags = mMemoryProperties.memoryTypes[memoryTypeIndex].propertyFlags;
	const bool isHostVisible = (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;

	TGpuLinearPagePool<VulkanHeapBackend>::Configuration configuration;
	configuration.PageSize = 8ull * 1024 * 1024;
	configuration.MaxRetainedPages = 4;
	configuration.HeapCreateInfo.MemoryTypeBits = (1u << memoryTypeIndex);
	configuration.HeapCreateInfo.PropertyFlags = flags;
	configuration.HeapCreateInfo.MapPersistently = isHostVisible;

	slot = B3DMakeUnique<TGpuLinearPagePool<VulkanHeapBackend>>(mHeapBackend.get(), configuration);
	return *slot;
}

TUnique<IGpuAllocator> VulkanGpuMemoryManager::CreateScratchAllocator(GpuMemoryType encodedMemoryType, IGpuCompletionTracker& completionTracker, GpuScratchAllocatorFlags allocatorFlags)
{
	const VulkanMemoryType memoryType = VulkanMemoryType::Decode(encodedMemoryType);
	const u32 memoryTypeIndex = memoryType.Index;
	B3D_ASSERT(memoryTypeIndex < mMemoryProperties.memoryTypeCount);
	B3D_ASSERT(!memoryType.IsOptimallyTiled && "Linear pages hold only buffers.");

	TGpuLinearPagePool<VulkanHeapBackend>& pool = GetOrCreateLinearPagePool(memoryTypeIndex);

	const VkMemoryPropertyFlags flags = mMemoryProperties.memoryTypes[memoryTypeIndex].propertyFlags;
	const bool isHostVisible = (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;

	TGpuLinearAllocator<VulkanHeapBackend>::Configuration configuration;
	configuration.PageSize = pool.GetPageSize(); // Match the pool so normal pages share one size; also the oversize threshold.
	configuration.HeapCreateInfo.MemoryTypeBits = (1u << memoryTypeIndex);
	configuration.HeapCreateInfo.PropertyFlags = flags;
	configuration.HeapCreateInfo.MapPersistently = isHostVisible;

	if(allocatorFlags.IsSet(GpuScratchAllocatorFlag::ThreadSafe))
		return B3DMakeUnique<TGpuLinearAllocator<VulkanHeapBackend, ThreadSafe>>(mHeapBackend.get(), &completionTracker, configuration, &pool);

	return B3DMakeUnique<TGpuLinearAllocator<VulkanHeapBackend>>(mHeapBackend.get(), &completionTracker, configuration, &pool);
}

IGpuTransientHeapPool* VulkanGpuMemoryManager::GetTransientHeapPool(GpuMemoryType encodedMemoryType)
{
	const VulkanMemoryType memoryType = VulkanMemoryType::Decode(encodedMemoryType);
	B3D_ASSERT(memoryType.Index < mMemoryProperties.memoryTypeCount);

	return mTransientHeapPools[memoryType.Index];
}

IGpuPagePool* VulkanGpuMemoryManager::GetPagePool(GpuMemoryType encodedMemoryType)
{
	return GetPagePool(VulkanMemoryType::Decode(encodedMemoryType).Index);
}

IGpuPagePool* VulkanGpuMemoryManager::GetPagePool(u32 memoryTypeIndex) const
{
	B3D_ASSERT(memoryTypeIndex < mMemoryProperties.memoryTypeCount);
	return mPagePools[memoryTypeIndex];
}
