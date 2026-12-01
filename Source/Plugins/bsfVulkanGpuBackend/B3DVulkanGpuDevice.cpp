//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DVulkanGpuDevice.h"
#include "B3DVulkanBindlessHeaps.h"
#include "B3DVulkanDescriptorLayout.h"
#include "B3DVulkanVertexInput.h"

#include <algorithm>
#include "B3DVulkanGpuQueue.h"
#include "B3DVulkanGpuCommandBuffer.h"
#include "B3DVulkanGpuTimelineFence.h"
#include "B3DVulkanHeapBackend.h"
#include "B3DVulkanUtility.h"
#include "B3DVulkanGpuBackend.h"
#include "CoreObject/B3DRenderThread.h"
#include "Managers/B3DVulkanDescriptorManager.h"
#include "Managers/B3DVulkanQueries.h"
#include "GpuBackend/B3DGpuPushConstants.h"

#if B3D_PLATFORM_WIN32
#	include "Private/Win32/B3DWin32VideoModeInfo.h"
#elif B3D_PLATFORM_LINUX
#	include "Private/Linux/B3DLinuxVideoModeInfo.h"
#elif B3D_PLATFORM_MACOS
#	include "MacOS/B3DMacOSVideoModeInfo.h"
#else
static_assert(false, "Other platform includes go here.");
#endif

#include "B3DVulkanEventQuery.h"
#include "B3DVulkanGpuBuffer.h"
#include "B3DVulkanGpuParameterSetPool.h"
#include "B3DVulkanGpuParameterSet.h"
#include "B3DVulkanGpuPipelineParameterLayout.h"
#include "B3DVulkanGpuProgram.h"
#include "B3DVulkanSamplerState.h"
#include "B3DVulkanTexture.h"
#include "GpuBackend/B3DGpuProgramParameterDescription.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "GpuBackend/B3DGpuAccelerationStructure.h"
#include "B3DVulkanGpuAccelerationStructure.h"
#include "B3DVulkanGpuShaderBindingTable.h"
#include "Utility/B3DBitwise.h"
#include "GpuBackend/Allocators/B3DGpuTransientHeapPool.h"
#include "GpuBackend/Allocators/B3DGpuPagePool.h"
#include "GpuBackend/B3DGpuPageMappingQueue.h"
#include "GpuBackend/B3DGpuVirtualMemory.h"

using namespace b3d;
using namespace b3d::render;

namespace
{
	/**
	 * Adds the binds of @p mapping to a sparse image whose page order @p sparseLayout gives. Pages of mip tails become binds of the image's
	 * opaque mip tail range in @p outOpaqueBinds. Pages of other mip levels become one bind each in @p outImageBinds, since the order in which
	 * a bind of several sparse blocks assigns its memory to them is implementation-dependent.
	 */
	void AddSparseImageBinds(const GpuPageMapping& mapping, const VulkanSparseImageLayout& sparseLayout, FrameVector<VkSparseMemoryBind>& outOpaqueBinds,
		FrameVector<VkSparseImageMemoryBind>& outImageBinds)
	{
		const GpuVirtualTextureLayout& layout = sparseLayout.PageLayout;
		const VkDeviceMemory memory = mapping.Heap != nullptr ? ToVulkanGpuHeap(mapping.Heap).Memory : VK_NULL_HANDLE;
		const auto fnGetMemoryOffset = [&mapping](u32 pageIndex)
		{
			return mapping.Heap != nullptr ? (VkDeviceSize)(mapping.FirstHeapPageIndex + pageIndex - mapping.Pages.FirstPageIndex) * kGpuPageSize : 0;
		};

		const u32 sharedTailPageCount = layout.HasSharedTail ? layout.TailPageCount : 0;
		const u32 layerTailPageCount = layout.HasSharedTail ? 0 : layout.TailPageCount;
		const u32 endPageIndex = mapping.Pages.GetEndPageIndex();

		u32 pageIndex = mapping.Pages.FirstPageIndex;
		while(pageIndex < endPageIndex)
		{
			// Pages of a mip tail are consecutive in the opaque range of the image's mip tails
			VkDeviceSize tailOffset = 0;
			u32 tailEndPageIndex = 0;
			if(pageIndex < sharedTailPageCount)
			{
				tailOffset = sparseLayout.MipTailOffset + (VkDeviceSize)pageIndex * kGpuPageSize;
				tailEndPageIndex = sharedTailPageCount;
			}
			else
			{
				const u32 arrayLayer = (pageIndex - sharedTailPageCount) / layout.PageCountPerLayer;
				const u32 firstLayerPageIndex = sharedTailPageCount + arrayLayer * layout.PageCountPerLayer;
				const u32 layerPageIndex = pageIndex - firstLayerPageIndex;
				if(layerPageIndex < layerTailPageCount)
				{
					tailOffset = sparseLayout.MipTailOffset + arrayLayer * sparseLayout.MipTailStride + (VkDeviceSize)layerPageIndex * kGpuPageSize;
					tailEndPageIndex = firstLayerPageIndex + layerTailPageCount;
				}
				else
				{
					// Mip levels follow the tail, from the smallest to the largest
					u32 mipLevel = layout.FirstTailMipLevel - 1;
					u32 firstMipPageIndex = firstLayerPageIndex + layerTailPageCount;
					Vector3I tileCount = layout.GetTileCount(mipLevel);
					while(pageIndex >= firstMipPageIndex + (u32)(tileCount.X * tileCount.Y))
					{
						firstMipPageIndex += (u32)(tileCount.X * tileCount.Y);
						mipLevel--;
						tileCount = layout.GetTileCount(mipLevel);
					}

					const u32 mipEndPageIndex = std::min(firstMipPageIndex + (u32)(tileCount.X * tileCount.Y), endPageIndex);
					const u32 mipWidth = std::max((u32)layout.Size.X >> mipLevel, 1u);
					const u32 mipHeight = std::max((u32)layout.Size.Y >> mipLevel, 1u);
					for(; pageIndex < mipEndPageIndex; pageIndex++)
					{
						// Tiles are in raster order. Tiles at the right and bottom edges end with the mip level.
						const u32 tileIndex = pageIndex - firstMipPageIndex;
						const u32 tileX = (tileIndex % (u32)tileCount.X) * (u32)layout.TileSize.X;
						const u32 tileY = (tileIndex / (u32)tileCount.X) * (u32)layout.TileSize.Y;

						VkSparseImageMemoryBind bind;
						bind.subresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
						bind.subresource.mipLevel = mipLevel;
						bind.subresource.arrayLayer = arrayLayer;
						bind.offset = { (i32)tileX, (i32)tileY, 0 };
						bind.extent = { std::min((u32)layout.TileSize.X, mipWidth - tileX), std::min((u32)layout.TileSize.Y, mipHeight - tileY), 1 };
						bind.memory = memory;
						bind.memoryOffset = fnGetMemoryOffset(pageIndex);
						bind.flags = 0;
						outImageBinds.push_back(bind);
					}

					continue;
				}
			}

			const u32 tailBindEndPageIndex = std::min(tailEndPageIndex, endPageIndex);

			VkSparseMemoryBind bind;
			bind.resourceOffset = tailOffset;
			bind.size = (VkDeviceSize)(tailBindEndPageIndex - pageIndex) * kGpuPageSize;
			bind.memory = memory;
			bind.memoryOffset = fnGetMemoryOffset(pageIndex);
			bind.flags = 0;
			outOpaqueBinds.push_back(bind);

			pageIndex = tailBindEndPageIndex;
		}
	}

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

VulkanGpuDevice::VulkanGpuDevice(VkPhysicalDevice device)
	: mPhysicalDevice(device), mQueueInfos(), mBuiltinResources(*this)
{
	// Set to default
	for(u32 i = 0; i < GQT_COUNT; i++)
		mQueueInfos[i].FamilyIndex = (u32)-1;

	vkGetPhysicalDeviceProperties(device, &mDeviceProperties);
	vkGetPhysicalDeviceFeatures(device, &mDeviceFeatures);
	vkGetPhysicalDeviceMemoryProperties(device, &mMemoryProperties);

	if(mDeviceProperties.apiVersion < VK_API_VERSION_1_3)
		B3D_LOG(Fatal, LogRenderBackend, "The selected GPU does not support Vulkan 1.3. Update the graphics driver, select another GPU, or use a different backend.");

	uint32_t numQueueFamilies;
	vkGetPhysicalDeviceQueueFamilyProperties(device, &numQueueFamilies, nullptr);

	Vector<VkQueueFamilyProperties> queueFamilyProperties(numQueueFamilies);
	vkGetPhysicalDeviceQueueFamilyProperties(device, &numQueueFamilies, queueFamilyProperties.data());

	// Create queues. A family may have one queue more than the engine uses, for page mappings.
	const float defaultQueuePriorities[kMaximumGpuQueuesPerType + 1] = { 0.0f };
	Vector<VkDeviceQueueCreateInfo> queueCreateInfos;

	auto fnPopulateQueueInfo = [&](GpuQueueType type, uint32_t familyIdx)
	{
		queueCreateInfos.push_back(VkDeviceQueueCreateInfo());

		VkDeviceQueueCreateInfo& createInfo = queueCreateInfos.back();
		createInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
		createInfo.pNext = nullptr;
		createInfo.flags = 0;
		createInfo.queueFamilyIndex = familyIdx;
		createInfo.queueCount = std::min(queueFamilyProperties[familyIdx].queueCount, (uint32_t)kMaximumGpuQueuesPerType);
		createInfo.pQueuePriorities = defaultQueuePriorities;

		mQueueInfos[type].FamilyIndex = familyIdx;
		mQueueInfos[type].Queues.resize(createInfo.queueCount, nullptr);

		// Queue types never share a family (see fnFindQueueWithMinimalMatchingSubset)
		mQueueFamilies.Add(familyIdx);
	};

	auto fnFindQueueWithMinimalMatchingSubset = [this, &queueFamilyProperties](VkQueueFlags requiredFlags)
	{
		static constexpr VkQueueFlags kAllQueueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT | VK_QUEUE_SPARSE_BINDING_BIT | VK_QUEUE_PROTECTED_BIT;

		u32 bestScore = Bitwise::CountSetBits(kAllQueueFlags) + 1; // Lower is better
		u32 bestScoreFamilyIndex = ~0u;

		// Look for dedicated compute queues
		for(u32 i = 0; i < (u32)queueFamilyProperties.size(); i++)
		{
			// Skip queue families that don't have the minimum set of required flags
			if(Bitwise::CountSetBits(queueFamilyProperties[i].queueFlags & requiredFlags) != Bitwise::CountSetBits(requiredFlags))
				continue;

			// Skip already assigned queue families
			bool familyAlreadyInUse = false;
			for(u32 queueUsageIndex = 0; queueUsageIndex < GQT_COUNT; ++queueUsageIndex)
			{
				if(mQueueInfos[queueUsageIndex].FamilyIndex == i)
				{
					familyAlreadyInUse = true;
					break;
				}
			}

			if (familyAlreadyInUse)
				continue;

			const VkQueueFlags kExtraFlags = kAllQueueFlags & ~requiredFlags;
			const u32 score = Bitwise::CountSetBits(queueFamilyProperties[i].queueFlags & kExtraFlags);

			if(score < bestScore)
			{
				bestScore = score;
				bestScoreFamilyIndex = i;
			}
		}

		return bestScoreFamilyIndex;
	};

	const u32 graphicsQueueFamilyIndex = fnFindQueueWithMinimalMatchingSubset(VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT);
	if(B3D_ENSURE(graphicsQueueFamilyIndex != ~0u))
		fnPopulateQueueInfo(GQT_GRAPHICS, graphicsQueueFamilyIndex);

	const u32 computeQueueFamilyIndex = fnFindQueueWithMinimalMatchingSubset(VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT);
	if(computeQueueFamilyIndex != ~0u)
		fnPopulateQueueInfo(GQT_COMPUTE, computeQueueFamilyIndex);

	const u32 transferQueueFamilyIndex = fnFindQueueWithMinimalMatchingSubset(VK_QUEUE_TRANSFER_BIT);
	if(transferQueueFamilyIndex != ~0u)
		fnPopulateQueueInfo(GQT_TRANSFER, transferQueueFamilyIndex);

	// Page mappings execute on a queue with sparse binding that no engine queue uses: the next queue of the transfer or compute family, the
	// first queue of a family without engine queues, or the next queue of the graphics family, in that order. Otherwise they share the engine
	// queue of the first family with sparse binding.
	u32 sparseBindingQueueFamilyIndex = ~0u;
	u32 sparseBindingQueueIndex = 0;
	if(gGpuVirtualMemory.Get() && mDeviceFeatures.sparseBinding == VK_TRUE && mDeviceFeatures.sparseResidencyBuffer == VK_TRUE)
	{
		auto fnHasSparseBinding = [&queueFamilyProperties](u32 familyIndex)
		{
			return (queueFamilyProperties[familyIndex].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT) != 0;
		};

		auto fnHasSpareQueue = [this, &queueFamilyProperties, &fnHasSparseBinding](GpuQueueType type)
		{
			const QueueInfo& queueInfo = mQueueInfos[type];
			return queueInfo.FamilyIndex != ~0u && fnHasSparseBinding(queueInfo.FamilyIndex) && queueFamilyProperties[queueInfo.FamilyIndex].queueCount > (u32)queueInfo.Queues.size();
		};

		u32 firstFamilyIndex = ~0u;
		u32 firstUnusedFamilyIndex = ~0u;
		for(u32 familyIndex = 0; familyIndex < (u32)queueFamilyProperties.size(); familyIndex++)
		{
			if(!fnHasSparseBinding(familyIndex))
				continue;

			if(firstFamilyIndex == ~0u)
				firstFamilyIndex = familyIndex;

			if(firstUnusedFamilyIndex == ~0u && !mQueueFamilies.Contains(familyIndex))
				firstUnusedFamilyIndex = familyIndex;
		}

		auto fnUseSpareQueue = [this, &sparseBindingQueueFamilyIndex, &sparseBindingQueueIndex](GpuQueueType type)
		{
			sparseBindingQueueFamilyIndex = mQueueInfos[type].FamilyIndex;
			sparseBindingQueueIndex = (u32)mQueueInfos[type].Queues.size();
		};

		if(fnHasSpareQueue(GQT_TRANSFER))
			fnUseSpareQueue(GQT_TRANSFER);
		else if(fnHasSpareQueue(GQT_COMPUTE))
			fnUseSpareQueue(GQT_COMPUTE);
		else if(firstUnusedFamilyIndex != ~0u)
			sparseBindingQueueFamilyIndex = firstUnusedFamilyIndex;
		else if(fnHasSpareQueue(GQT_GRAPHICS))
			fnUseSpareQueue(GQT_GRAPHICS);
		else
			sparseBindingQueueFamilyIndex = firstFamilyIndex;

		if(sparseBindingQueueFamilyIndex != ~0u)
		{
			auto iterQueueCreateInformation = std::find_if(queueCreateInfos.begin(), queueCreateInfos.end(), [sparseBindingQueueFamilyIndex](const VkDeviceQueueCreateInfo& queueCreateInformation)
				{ return queueCreateInformation.queueFamilyIndex == sparseBindingQueueFamilyIndex; });

			if(iterQueueCreateInformation != queueCreateInfos.end())
				iterQueueCreateInformation->queueCount = std::max(iterQueueCreateInformation->queueCount, sparseBindingQueueIndex + 1);
			else
			{
				VkDeviceQueueCreateInfo queueCreateInformation;
				queueCreateInformation.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
				queueCreateInformation.pNext = nullptr;
				queueCreateInformation.flags = 0;
				queueCreateInformation.queueFamilyIndex = sparseBindingQueueFamilyIndex;
				queueCreateInformation.queueCount = 1;
				queueCreateInformation.pQueuePriorities = defaultQueuePriorities;

				queueCreateInfos.push_back(queueCreateInformation);
			}
		}
	}

	// Set up extensions. Required: swapchain, maintenance1, maintenance2. Plus optional ones discovered
	// below (shader_viewport_index_layer).
	const char* extensions[16];
	uint32_t extensionCount = 0;

	extensions[extensionCount++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
	extensions[extensionCount++] = VK_KHR_MAINTENANCE1_EXTENSION_NAME;
	extensions[extensionCount++] = VK_KHR_MAINTENANCE2_EXTENSION_NAME;

#if B3D_BUILD_TYPE_DEVELOPMENT
	// Diagnostics: optional, only enabled for the gpu.DumpPipelineStats occupancy dump (development builds only).
	bool supportsPipelineExecutableProperties = false;
#endif

	bool supportsMutableDescriptorType = false;
	bool supportsRobustness2 = false;
	bool supportsAccelerationStructureExtension = false;
	bool supportsDeferredHostOperationsExtension = false;
	bool supportsRayQueryExtension = false;
	bool supportsRayTracingPipelineExtension = false;
	bool supportsImageViewMinLodExtension = false;

	// Enumerate supported extensions
	uint32_t availableExtensionCount = 0;
	vkEnumerateDeviceExtensionProperties(device, nullptr, &availableExtensionCount, nullptr);
	if(availableExtensionCount > 0)
	{
		Vector<VkExtensionProperties> availableExtensions(availableExtensionCount);
		if(vkEnumerateDeviceExtensionProperties(device, nullptr, &availableExtensionCount, availableExtensions.data()) == VK_SUCCESS)
		{
			for(auto entry : availableExtensions)
			{
				if(strcmp(entry.extensionName, VK_EXT_SHADER_VIEWPORT_INDEX_LAYER_EXTENSION_NAME) == 0)
				{
					extensions[extensionCount++] = VK_EXT_SHADER_VIEWPORT_INDEX_LAYER_EXTENSION_NAME;
				}
				else if(strcmp(entry.extensionName, VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME) == 0)
					supportsMutableDescriptorType = true;
				else if(strcmp(entry.extensionName, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME) == 0)
					supportsRobustness2 = true;
				else if(strcmp(entry.extensionName, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) == 0)
					supportsAccelerationStructureExtension = true;
				else if(strcmp(entry.extensionName, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME) == 0)
					supportsDeferredHostOperationsExtension = true;
				else if(strcmp(entry.extensionName, VK_KHR_RAY_QUERY_EXTENSION_NAME) == 0)
					supportsRayQueryExtension = true;
				else if(strcmp(entry.extensionName, VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME) == 0)
					supportsRayTracingPipelineExtension = true;
				else if(strcmp(entry.extensionName, VK_EXT_IMAGE_VIEW_MIN_LOD_EXTENSION_NAME) == 0)
					supportsImageViewMinLodExtension = true;
#if B3D_BUILD_TYPE_DEVELOPMENT
				else if(strcmp(entry.extensionName, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME) == 0)
				{
					extensions[extensionCount++] = VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME;
					supportsPipelineExecutableProperties = true;
				}
#endif
			}
		}
	}

	VkPhysicalDeviceTimelineSemaphoreFeatures timelineFeatureProbe = {};
	timelineFeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES;

	VkPhysicalDeviceSeparateDepthStencilLayoutsFeatures separateDepthStencilLayoutsFeatureProbe = {};
	separateDepthStencilLayoutsFeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SEPARATE_DEPTH_STENCIL_LAYOUTS_FEATURES;
	timelineFeatureProbe.pNext = &separateDepthStencilLayoutsFeatureProbe;

	VkPhysicalDeviceDescriptorIndexingFeatures descriptorIndexingFeatureProbe = {};
	descriptorIndexingFeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES;
	separateDepthStencilLayoutsFeatureProbe.pNext = &descriptorIndexingFeatureProbe;

	VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT mutableDescriptorTypeFeatureProbe = {};
	mutableDescriptorTypeFeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT;
	if(supportsMutableDescriptorType)
		descriptorIndexingFeatureProbe.pNext = &mutableDescriptorTypeFeatureProbe;

	VkPhysicalDeviceRobustness2FeaturesEXT robustness2FeatureProbe = {};
	robustness2FeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT;
	if(supportsRobustness2)
	{
		robustness2FeatureProbe.pNext = descriptorIndexingFeatureProbe.pNext;
		descriptorIndexingFeatureProbe.pNext = &robustness2FeatureProbe;
	}

	// Ray tracing is probed only when it is allowed, so the device reports none of it otherwise
	const bool probesRayTracing = gGpuRayTracing.Get() && supportsAccelerationStructureExtension && supportsDeferredHostOperationsExtension;

	VkPhysicalDeviceBufferDeviceAddressFeatures bufferDeviceAddressFeatureProbe = {};
	bufferDeviceAddressFeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;

	VkPhysicalDeviceAccelerationStructureFeaturesKHR accelerationStructureFeatureProbe = {};
	accelerationStructureFeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;

	VkPhysicalDeviceRayQueryFeaturesKHR rayQueryFeatureProbe = {};
	rayQueryFeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;

	VkPhysicalDeviceRayTracingPipelineFeaturesKHR rayTracingPipelineFeatureProbe = {};
	rayTracingPipelineFeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR;

	if(probesRayTracing)
	{
		bufferDeviceAddressFeatureProbe.pNext = &accelerationStructureFeatureProbe;
		accelerationStructureFeatureProbe.pNext = descriptorIndexingFeatureProbe.pNext;
		descriptorIndexingFeatureProbe.pNext = &bufferDeviceAddressFeatureProbe;

		if(supportsRayQueryExtension)
		{
			rayQueryFeatureProbe.pNext = descriptorIndexingFeatureProbe.pNext;
			descriptorIndexingFeatureProbe.pNext = &rayQueryFeatureProbe;
		}

		if(supportsRayTracingPipelineExtension)
		{
			rayTracingPipelineFeatureProbe.pNext = descriptorIndexingFeatureProbe.pNext;
			descriptorIndexingFeatureProbe.pNext = &rayTracingPipelineFeatureProbe;
		}
	}

	// Virtual textures clamp the minimum level of detail of their views to the resident mip level
	const bool probesImageViewMinLod = supportsImageViewMinLodExtension && gGpuVirtualMemory.Get() && mDeviceFeatures.sparseResidencyImage2D == VK_TRUE;

	VkPhysicalDeviceImageViewMinLodFeaturesEXT imageViewMinLodFeatureProbe = {};
	imageViewMinLodFeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_VIEW_MIN_LOD_FEATURES_EXT;
	if(probesImageViewMinLod)
	{
		imageViewMinLodFeatureProbe.pNext = descriptorIndexingFeatureProbe.pNext;
		descriptorIndexingFeatureProbe.pNext = &imageViewMinLodFeatureProbe;
	}

	VkPhysicalDeviceFeatures2 features2 = {};
	features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
	features2.pNext = &timelineFeatureProbe;

	vkGetPhysicalDeviceFeatures2(device, &features2);

	if(timelineFeatureProbe.timelineSemaphore != VK_TRUE)
		B3D_LOG(Fatal, LogRenderBackend, "The Vulkan device does not support the Vulkan 1.2 timelineSemaphore feature required for queue synchronization. Update the graphics driver or use a different backend.");

	if(separateDepthStencilLayoutsFeatureProbe.separateDepthStencilLayouts != VK_TRUE)
		B3D_LOG(Fatal, LogRenderBackend, "The Vulkan device does not support the Vulkan 1.2 separateDepthStencilLayouts feature required for independent depth and stencil synchronization. Update the graphics driver or use a different backend.");

	// The bindless heaps are a set of update-after-bind arrays, with resources of every class in one mutable binding
	mSupportsBindlessResources = supportsMutableDescriptorType && mutableDescriptorTypeFeatureProbe.mutableDescriptorType == VK_TRUE &&
		descriptorIndexingFeatureProbe.runtimeDescriptorArray == VK_TRUE &&
		descriptorIndexingFeatureProbe.descriptorBindingPartiallyBound == VK_TRUE &&
		descriptorIndexingFeatureProbe.descriptorBindingVariableDescriptorCount == VK_TRUE &&
		descriptorIndexingFeatureProbe.descriptorBindingUpdateUnusedWhilePending == VK_TRUE &&
		descriptorIndexingFeatureProbe.descriptorBindingSampledImageUpdateAfterBind == VK_TRUE &&
		descriptorIndexingFeatureProbe.descriptorBindingUniformTexelBufferUpdateAfterBind == VK_TRUE &&
		descriptorIndexingFeatureProbe.descriptorBindingStorageBufferUpdateAfterBind == VK_TRUE &&
		descriptorIndexingFeatureProbe.shaderUniformTexelBufferArrayDynamicIndexing == VK_TRUE &&
		descriptorIndexingFeatureProbe.shaderSampledImageArrayNonUniformIndexing == VK_TRUE &&
		descriptorIndexingFeatureProbe.shaderUniformTexelBufferArrayNonUniformIndexing == VK_TRUE &&
		descriptorIndexingFeatureProbe.shaderStorageBufferArrayNonUniformIndexing == VK_TRUE &&
		mDeviceFeatures.shaderSampledImageArrayDynamicIndexing == VK_TRUE &&
		mDeviceFeatures.shaderStorageBufferArrayDynamicIndexing == VK_TRUE &&
		mDeviceProperties.limits.maxBoundDescriptorSets > kGpuBindlessParameterSet;

	if(mSupportsBindlessResources)
		extensions[extensionCount++] = VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME;

	// Acceleration structure builds read their inputs through device addresses. Empty acceleration structure slots hold null descriptors,
	// since an empty structure only exists after a build. Pipelines also need ray query, because DXC declares RayQueryKHR in ray
	// generation programs that trace against an acceleration structure.
	const bool hasNullDescriptor = supportsRobustness2 && robustness2FeatureProbe.nullDescriptor == VK_TRUE;
	mSupportsAccelerationStructures = probesRayTracing && accelerationStructureFeatureProbe.accelerationStructure == VK_TRUE && bufferDeviceAddressFeatureProbe.bufferDeviceAddress == VK_TRUE &&
		hasNullDescriptor;
	mIsBufferDeviceAddressEnabled = mSupportsAccelerationStructures;

	// Retired bindless slots use null descriptors too, which only development builds clear
	mSupportsNullDescriptor = mSupportsAccelerationStructures || (B3D_BUILD_TYPE_DEVELOPMENT && mSupportsBindlessResources && hasNullDescriptor);
	if(mSupportsNullDescriptor)
		extensions[extensionCount++] = VK_EXT_ROBUSTNESS_2_EXTENSION_NAME;

	// Bindless top level acceleration structures are written into the heap after it is bound
	const bool hasAccelerationStructureUpdateAfterBind = mSupportsAccelerationStructures && mSupportsBindlessResources &&
		accelerationStructureFeatureProbe.descriptorBindingAccelerationStructureUpdateAfterBind == VK_TRUE;
	mSupportsRayQuery = mSupportsAccelerationStructures && supportsRayQueryExtension && rayQueryFeatureProbe.rayQuery == VK_TRUE;
	mSupportsRayTracingPipeline = mSupportsRayQuery && supportsRayTracingPipelineExtension && rayTracingPipelineFeatureProbe.rayTracingPipeline == VK_TRUE;

	if(mSupportsAccelerationStructures)
	{
		extensions[extensionCount++] = VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME;
		extensions[extensionCount++] = VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME;
	}

	if(mSupportsRayQuery)
		extensions[extensionCount++] = VK_KHR_RAY_QUERY_EXTENSION_NAME;

	if(mSupportsRayTracingPipeline)
		extensions[extensionCount++] = VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME;

	mSupportsImageViewMinLod = probesImageViewMinLod && imageViewMinLodFeatureProbe.minLod == VK_TRUE;
	if(mSupportsImageViewMinLod)
		extensions[extensionCount++] = VK_EXT_IMAGE_VIEW_MIN_LOD_EXTENSION_NAME;

	// Build the enabled-feature pNext chain
	void* featureChain = nullptr;

	VkPhysicalDeviceTimelineSemaphoreFeatures timelineFeatures = {};
	timelineFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES;
	timelineFeatures.pNext = featureChain;
	timelineFeatures.timelineSemaphore = VK_TRUE;
	featureChain = &timelineFeatures;

	VkPhysicalDeviceSeparateDepthStencilLayoutsFeatures separateDepthStencilLayoutsFeatures = {};
	separateDepthStencilLayoutsFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SEPARATE_DEPTH_STENCIL_LAYOUTS_FEATURES;
	separateDepthStencilLayoutsFeatures.pNext = featureChain;
	separateDepthStencilLayoutsFeatures.separateDepthStencilLayouts = VK_TRUE;
	featureChain = &separateDepthStencilLayoutsFeatures;

	// Vulkan 1.3 requires every device to support these, so they need no probe
	VkPhysicalDeviceVulkan13Features vulkan13Features = {};
	vulkan13Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
	vulkan13Features.pNext = featureChain;
	vulkan13Features.synchronization2 = VK_TRUE;
	vulkan13Features.maintenance4 = VK_TRUE;
	vulkan13Features.shaderDemoteToHelperInvocation = VK_TRUE;
	featureChain = &vulkan13Features;

	VkPhysicalDeviceDescriptorIndexingFeatures descriptorIndexingFeatures = {};
	VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT mutableDescriptorTypeFeatures = {};
	if(mSupportsBindlessResources)
	{
		descriptorIndexingFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES;
		descriptorIndexingFeatures.pNext = featureChain;
		descriptorIndexingFeatures.runtimeDescriptorArray = VK_TRUE;
		descriptorIndexingFeatures.descriptorBindingPartiallyBound = VK_TRUE;
		descriptorIndexingFeatures.descriptorBindingVariableDescriptorCount = VK_TRUE;
		descriptorIndexingFeatures.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;
		descriptorIndexingFeatures.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
		descriptorIndexingFeatures.descriptorBindingUniformTexelBufferUpdateAfterBind = VK_TRUE;
		descriptorIndexingFeatures.descriptorBindingStorageBufferUpdateAfterBind = VK_TRUE;
		descriptorIndexingFeatures.shaderUniformTexelBufferArrayDynamicIndexing = VK_TRUE;
		descriptorIndexingFeatures.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
		descriptorIndexingFeatures.shaderUniformTexelBufferArrayNonUniformIndexing = VK_TRUE;
		descriptorIndexingFeatures.shaderStorageBufferArrayNonUniformIndexing = VK_TRUE;
		featureChain = &descriptorIndexingFeatures;

		mutableDescriptorTypeFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT;
		mutableDescriptorTypeFeatures.pNext = featureChain;
		mutableDescriptorTypeFeatures.mutableDescriptorType = VK_TRUE;
		featureChain = &mutableDescriptorTypeFeatures;
	}

	VkPhysicalDeviceRobustness2FeaturesEXT robustness2Features = {};
	if(mSupportsNullDescriptor)
	{
		robustness2Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT;
		robustness2Features.pNext = featureChain;
		robustness2Features.nullDescriptor = VK_TRUE;
		featureChain = &robustness2Features;
	}

#if B3D_BUILD_TYPE_DEVELOPMENT
	VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pipelineExecutableFeatures = {};
	if(supportsPipelineExecutableProperties)
	{
		pipelineExecutableFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR;
		pipelineExecutableFeatures.pNext = featureChain;
		pipelineExecutableFeatures.pipelineExecutableInfo = VK_TRUE;
		featureChain = &pipelineExecutableFeatures;
	}
#endif

	VkPhysicalDeviceBufferDeviceAddressFeatures bufferDeviceAddressFeatures = {};
	if(mIsBufferDeviceAddressEnabled)
	{
		bufferDeviceAddressFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;
		bufferDeviceAddressFeatures.pNext = featureChain;
		bufferDeviceAddressFeatures.bufferDeviceAddress = VK_TRUE;
		featureChain = &bufferDeviceAddressFeatures;
	}

	VkPhysicalDeviceAccelerationStructureFeaturesKHR accelerationStructureFeatures = {};
	if(mSupportsAccelerationStructures)
	{
		accelerationStructureFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
		accelerationStructureFeatures.pNext = featureChain;
		accelerationStructureFeatures.accelerationStructure = VK_TRUE;
		accelerationStructureFeatures.descriptorBindingAccelerationStructureUpdateAfterBind = hasAccelerationStructureUpdateAfterBind ? VK_TRUE : VK_FALSE;
		featureChain = &accelerationStructureFeatures;
	}

	VkPhysicalDeviceRayQueryFeaturesKHR rayQueryFeatures = {};
	if(mSupportsRayQuery)
	{
		rayQueryFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
		rayQueryFeatures.pNext = featureChain;
		rayQueryFeatures.rayQuery = VK_TRUE;
		featureChain = &rayQueryFeatures;
	}

	VkPhysicalDeviceRayTracingPipelineFeaturesKHR rayTracingPipelineFeatures = {};
	if(mSupportsRayTracingPipeline)
	{
		rayTracingPipelineFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR;
		rayTracingPipelineFeatures.pNext = featureChain;
		rayTracingPipelineFeatures.rayTracingPipeline = VK_TRUE;
		rayTracingPipelineFeatures.rayTraversalPrimitiveCulling = rayTracingPipelineFeatureProbe.rayTraversalPrimitiveCulling;
		featureChain = &rayTracingPipelineFeatures;
	}

	VkPhysicalDeviceImageViewMinLodFeaturesEXT imageViewMinLodFeatures = {};
	if(mSupportsImageViewMinLod)
	{
		imageViewMinLodFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_VIEW_MIN_LOD_FEATURES_EXT;
		imageViewMinLodFeatures.pNext = featureChain;
		imageViewMinLodFeatures.minLod = VK_TRUE;
		featureChain = &imageViewMinLodFeatures;
	}

	VkDeviceCreateInfo deviceInfo;
	deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	deviceInfo.pNext = featureChain;
	deviceInfo.flags = 0;
	deviceInfo.queueCreateInfoCount = (uint32_t)queueCreateInfos.size();
	deviceInfo.pQueueCreateInfos = queueCreateInfos.data();
	deviceInfo.pEnabledFeatures = &mDeviceFeatures;
	deviceInfo.enabledExtensionCount = extensionCount;
	deviceInfo.ppEnabledExtensionNames = extensions;
	deviceInfo.enabledLayerCount = 0;
	deviceInfo.ppEnabledLayerNames = nullptr;

	VkResult result = vkCreateDevice(device, &deviceInfo, gVulkanAllocator, &mLogicalDevice);
	B3D_ASSERT(result == VK_SUCCESS);

	GET_DEVICE_PROC_ADDR(mLogicalDevice, GetSemaphoreCounterValue)
	GET_DEVICE_PROC_ADDR(mLogicalDevice, WaitSemaphores)

	GET_DEVICE_PROC_ADDR(mLogicalDevice, GetDeviceBufferMemoryRequirements)
	GET_DEVICE_PROC_ADDR(mLogicalDevice, GetDeviceImageMemoryRequirements)
	GET_DEVICE_PROC_ADDR(mLogicalDevice, GetDeviceImageSparseMemoryRequirements)

	GET_DEVICE_PROC_ADDR(mLogicalDevice, CmdSetEvent2)
	GET_DEVICE_PROC_ADDR(mLogicalDevice, CmdWaitEvents2)

	if(mSupportsAccelerationStructures)
	{
		GET_DEVICE_PROC_ADDR(mLogicalDevice, CreateAccelerationStructureKHR)
		GET_DEVICE_PROC_ADDR(mLogicalDevice, DestroyAccelerationStructureKHR)
		GET_DEVICE_PROC_ADDR(mLogicalDevice, GetAccelerationStructureBuildSizesKHR)
		GET_DEVICE_PROC_ADDR(mLogicalDevice, GetAccelerationStructureDeviceAddressKHR)
		GET_DEVICE_PROC_ADDR(mLogicalDevice, CmdBuildAccelerationStructuresKHR)
		GET_DEVICE_PROC_ADDR(mLogicalDevice, CmdCopyAccelerationStructureKHR)
		GET_DEVICE_PROC_ADDR(mLogicalDevice, CmdCopyAccelerationStructureToMemoryKHR)
		GET_DEVICE_PROC_ADDR(mLogicalDevice, CmdCopyMemoryToAccelerationStructureKHR)
		GET_DEVICE_PROC_ADDR(mLogicalDevice, CmdWriteAccelerationStructuresPropertiesKHR)
		GET_DEVICE_PROC_ADDR(mLogicalDevice, GetDeviceAccelerationStructureCompatibilityKHR)
	}

	if(mSupportsRayTracingPipeline)
	{
		GET_DEVICE_PROC_ADDR(mLogicalDevice, CreateRayTracingPipelinesKHR)
		GET_DEVICE_PROC_ADDR(mLogicalDevice, GetRayTracingShaderGroupHandlesKHR)
		GET_DEVICE_PROC_ADDR(mLogicalDevice, CmdTraceRaysKHR)
	}

#if B3D_BUILD_TYPE_DEVELOPMENT
	if(supportsPipelineExecutableProperties)
	{
		GET_DEVICE_PROC_ADDR(mLogicalDevice, GetPipelineExecutablePropertiesKHR)
		GET_DEVICE_PROC_ADDR(mLogicalDevice, GetPipelineExecutableStatisticsKHR)
	}
#endif

	// Retrieve queues
	for(u32 i = 0; i < GQT_COUNT; i++)
	{
		u32 queueCount = (u32)mQueueInfos[i].Queues.size();
		for(u32 j = 0; j < queueCount; j++)
		{
			VkQueue queue;
			vkGetDeviceQueue(mLogicalDevice, mQueueInfos[i].FamilyIndex, j, &queue);

			mQueueInfos[i].Queues[j] = B3DMakeSharedFromExisting(new (B3DAllocate<VulkanGpuQueue>()) VulkanGpuQueue(*this, (GpuQueueType)i, j, queue));
		}
	}

	// An engine queue shared for page mappings is only used by the submit thread, like the queue of its own, so neither needs a lock
	if(sparseBindingQueueFamilyIndex != ~0u)
	{
		vkGetDeviceQueue(mLogicalDevice, sparseBindingQueueFamilyIndex, sparseBindingQueueIndex, &mSparseBindingQueue);
		mSparseBindingTimeline = B3DMakeUnique<VulkanGpuTimelineFence>(*this);

		bool isSharedWithEngineQueue = false;
		for(const QueueInfo& queueInfo : mQueueInfos)
			isSharedWithEngineQueue |= queueInfo.FamilyIndex == sparseBindingQueueFamilyIndex && sparseBindingQueueIndex < (u32)queueInfo.Queues.size();

		B3D_LOG(Verbose, LogRenderBackend, "Vulkan: Page mappings execute on queue {0} of queue family {1}{2}.", sparseBindingQueueIndex, sparseBindingQueueFamilyIndex,
			isSharedWithEngineQueue ? ", shared with an engine queue" : ", which no engine queue uses");
	}

	mHeapBackend = B3DMakeUnique<VulkanHeapBackend>(*this);

	// Buffers and images of one Vulkan memory type share its transient heaps, so they reuse each other's memory. A pool creates no heap
	// until a resource is placed in it.
	for (u32 memoryTypeIndex = 0; memoryTypeIndex < mMemoryProperties.memoryTypeCount; memoryTypeIndex++)
	{
		TGpuTransientHeapPool<VulkanHeapBackend>::Configuration configuration;
		configuration.HeapCreateInformation.MemoryTypeBits = 1u << memoryTypeIndex;
		configuration.HeapCreateInformation.PropertyFlags = mMemoryProperties.memoryTypes[memoryTypeIndex].propertyFlags;
		configuration.Granularity = mDeviceProperties.limits.bufferImageGranularity;
		configuration.CompletionTracker = &mFrameCompletionTracker;

		mTransientHeapPools[memoryTypeIndex] = AddTransientHeapPool(B3DMakeUnique<TGpuTransientHeapPool<VulkanHeapBackend>>(mHeapBackend.get(), configuration));
	}

	// Initialize capabilities
	InitializeCapabilities();

	// Page pools are created up front, since the device only registers pools during initialization. A pool creates no heap until pages are
	// committed from it.
	if(mCapabilities.HasCapability(RSC_VIRTUAL_BUFFERS))
	{
		VulkanMemoryFlags virtualMemoryFlags;
		TOptional<VulkanMemoryFlags> virtualFallbackMemoryFlags;
		VulkanGpuBuffer::GetMemoryFlags(*this, GpuBufferType::StructuredStorage, GpuBufferMemory::Device, GpuBufferFlag::Virtual, virtualMemoryFlags, virtualFallbackMemoryFlags);

		for (u32 memoryTypeIndex = 0; memoryTypeIndex < mMemoryProperties.memoryTypeCount; memoryTypeIndex++)
		{
			if(PickMemoryTypeIndex(1u << memoryTypeIndex, virtualMemoryFlags) == VK_MAX_MEMORY_TYPES)
				continue;

			TGpuPagePool<VulkanHeapBackend>::Configuration configuration;
			configuration.HeapCreateInformation.MemoryTypeBits = 1u << memoryTypeIndex;
			configuration.HeapCreateInformation.PropertyFlags = mMemoryProperties.memoryTypes[memoryTypeIndex].propertyFlags;
			configuration.CompletionTracker = &mFrameCompletionTracker;
			configuration.MaxEmptyHeapCount = 1;

			mPagePools[memoryTypeIndex] = AddPagePool(B3DMakeUnique<TGpuPagePool<VulkanHeapBackend>>(mHeapBackend.get(), configuration));
		}
	}

	mDescriptorManager = B3DNew<VulkanDescriptorManager>(*this);
	mResourceManager = B3DNew<VulkanResourceManager>(*this);
	mBuiltinResources.Initialize();

	if(mSupportsBindlessResources)
	{
		u32 resourceCapacity;
		u32 resourceMaximumCapacity;
		GetBindlessResourceCapacities(mCapabilities.MaximumBindlessResourceCount, resourceCapacity, resourceMaximumCapacity);

		const u32 samplerCapacity = std::min(gGpuBindlessSamplerCapacity.Get(), mCapabilities.MaximumBindlessSamplerCount);

		// Samplers at binding 0, and resources of every class at binding 1, whose descriptor count is set when a heap's set is allocated, up
		// to the maximum capacity, so growing the heap never changes the layout
		VkDescriptorSetLayoutBinding bindings[2];
		bindings[0].binding = 0;
		bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
		bindings[0].descriptorCount = samplerCapacity;
		bindings[0].stageFlags = VK_SHADER_STAGE_ALL;
		bindings[0].pImmutableSamplers = nullptr;

		bindings[1].binding = 1;
		bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_MUTABLE_EXT;
		bindings[1].descriptorCount = resourceMaximumCapacity;
		bindings[1].stageFlags = VK_SHADER_STAGE_ALL;
		bindings[1].pImmutableSamplers = nullptr;

		const VkDescriptorBindingFlags commonBindingFlags = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
		const VkDescriptorBindingFlags bindingFlags[2] = { commonBindingFlags, commonBindingFlags | VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT };

		// Top level acceleration structures join the resource types if the driver accepts them in the heap, see the probe below
		mBindlessResourceTypes.Add(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
		mBindlessResourceTypes.Add(VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER);
		mBindlessResourceTypes.Add(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
		if(hasAccelerationStructureUpdateAfterBind)
			mBindlessResourceTypes.Add(VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR);

		VkMutableDescriptorTypeListEXT mutableTypeLists[2];
		mutableTypeLists[0].descriptorTypeCount = 0;
		mutableTypeLists[0].pDescriptorTypes = nullptr;
		mutableTypeLists[1].descriptorTypeCount = (u32)mBindlessResourceTypes.Size();
		mutableTypeLists[1].pDescriptorTypes = mBindlessResourceTypes.Data();

		VkMutableDescriptorTypeCreateInfoEXT mutableTypeCI;
		mutableTypeCI.sType = VK_STRUCTURE_TYPE_MUTABLE_DESCRIPTOR_TYPE_CREATE_INFO_EXT;
		mutableTypeCI.pNext = nullptr;
		mutableTypeCI.mutableDescriptorTypeListCount = 2;
		mutableTypeCI.pMutableDescriptorTypeLists = mutableTypeLists;

		VkDescriptorSetLayoutBindingFlagsCreateInfo bindingFlagsCI;
		bindingFlagsCI.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
		bindingFlagsCI.pNext = &mutableTypeCI;
		bindingFlagsCI.bindingCount = 2;
		bindingFlagsCI.pBindingFlags = bindingFlags;

		VkDescriptorSetLayoutCreateInfo layoutCI;
		layoutCI.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
		layoutCI.pNext = &bindingFlagsCI;
		layoutCI.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
		layoutCI.bindingCount = 2;
		layoutCI.pBindings = bindings;

		// A driver may refuse acceleration structures in a mutable binding, or at the heap's capacity. The heap then keeps the other
		// types, and only parameter sets bind acceleration structures.
		if(hasAccelerationStructureUpdateAfterBind)
		{
			VkDescriptorSetVariableDescriptorCountLayoutSupport variableCountSupport;
			variableCountSupport.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_LAYOUT_SUPPORT;
			variableCountSupport.pNext = nullptr;
			variableCountSupport.maxVariableDescriptorCount = 0;

			VkDescriptorSetLayoutSupport layoutSupport;
			layoutSupport.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT;
			layoutSupport.pNext = &variableCountSupport;
			layoutSupport.supported = VK_FALSE;

			vkGetDescriptorSetLayoutSupport(mLogicalDevice, &layoutCI, &layoutSupport);
			if(layoutSupport.supported == VK_TRUE && variableCountSupport.maxVariableDescriptorCount >= resourceMaximumCapacity)
				mCapabilities.RayTracing.SupportsBindlessAccelerationStructures = true;
			else
			{
				mBindlessResourceTypes.Pop();
				mutableTypeLists[1].descriptorTypeCount = (u32)mBindlessResourceTypes.Size();
			}
		}

		mBindlessHeapLayout = B3DNew<VulkanDescriptorLayout>(*this, layoutCI);

		GpuBindlessHeapsCreateInformation heapsCreateInformation;
		heapsCreateInformation.ResourceCapacity = resourceCapacity;
		heapsCreateInformation.ResourceMaximumCapacity = resourceMaximumCapacity;
		heapsCreateInformation.SamplerCapacity = samplerCapacity;
		heapsCreateInformation.MaximumResourceHeapCount = RenderThread::kMaximumFramesInFlight + 1;
		heapsCreateInformation.UpdateMethod = GpuBindlessUpdateMethod::SwitchHeap;

		const bool areHeapsCreated = CreateBindlessHeaps(B3DMakeUnique<VulkanBindlessHeaps>(*this, mFrameCompletionTracker, *mBindlessHeapLayout, mSupportsNullDescriptor, heapsCreateInformation));
		B3D_ASSERT(areHeapsCreated && "Failed to create the bindless heaps");
		(void)areHeapsCreated;
	}

	// Initialize video mode information
#if B3D_PLATFORM_WIN32
	mVideoModeInfo = B3DMakeShared<Win32VideoModeInfo>();
#elif B3D_PLATFORM_LINUX
	mVideoModeInfo = B3DMakeShared<LinuxVideoModeInfo>();
#elif B3D_PLATFORM_MACOS
	mVideoModeInfo = B3DMakeShared<MacOSVideoModeInfo>();
#else
	static_assert(false, "mVideoModeInfo needs to be created.");
#endif

	// Start the submit thread that all queue submission and present operations are routed through
	IGpuSubmitThreadBackend& submitThreadBackend = *this;
	mSubmitThread = B3DMakeUnique<GpuSubmitThread>(*this, submitThreadBackend);
	CreateTransferQueue();
}

VulkanGpuDevice::~VulkanGpuDevice()
{
	// Drain all outstanding GPU work, then stop the submit thread before any of the objects it operates on
	// (queues, command buffer pools, resources) are torn down.
	if (mSubmitThread != nullptr)
	{
		WaitUntilIdle();
		DestroyTransferQueue();
		mPageMappingQueue->Clear();
		mSubmitThread = nullptr;
	}

	mCachedSamplerStates.clear();

	// Releases the native heaps, which are manager-owned resources, and the pinned resources, while the resource manager is still alive
	mBindlessHeaps = nullptr;
	ReleaseUnpinnedResources(true);

	if (mBindlessHeapLayout != nullptr)
		B3DDelete(mBindlessHeapLayout);

	// Queues the cached vertex inputs for destroy while the resource manager is still alive
	mVertexInputManager = nullptr;

	mBuiltinResources.Cleanup();

	for (u32 queueUsageIndex = 0; queueUsageIndex < GQT_COUNT; queueUsageIndex++)
	{
		for (auto& queue : mQueueInfos[queueUsageIndex].Queues)
			queue = nullptr;
	}

	B3DDelete(mDescriptorManager);

	// Needs to happen after query pool & command buffer pool shutdown, to ensure their resources are destroyed
	B3DDelete(mResourceManager);

	// Transient resources are destroyed with the GpuWorkContexts that cache them, before the device
	DestroyTransientHeapPools();

	// Virtual resources are destroyed by now, and pages they still held are freed
	DestroyPagePools();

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
	mSparseBindingTimeline = nullptr;

	vkDestroyDevice(mLogicalDevice, gVulkanAllocator);
}

TShared<GpuQueue> VulkanGpuDevice::GetQueue(GpuQueueType type, u32 index) const
{
	if (index >= GetQueueCount(type))
		return nullptr;

	return mQueueInfos[(u32)type].Queues[index];
}

TShared<GpuCommandBufferPool> VulkanGpuDevice::CreateGpuCommandBufferPool(const render::GpuCommandBufferPoolCreateInformation& createInformation)
{
	return B3DMakeSharedFromExisting(new(B3DAllocate<VulkanGpuCommandBufferPool>()) VulkanGpuCommandBufferPool(*this, createInformation));
}

TShared<render::Texture> VulkanGpuDevice::CreateTextureInternal(const TextureCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags)
{
	VulkanTexture* rawTexture = new(B3DAllocate<VulkanTexture>()) VulkanTexture(*this, createInformation, allocation, flags);

	TShared<Texture> output = flags.IsSet(GpuObjectCreateFlag::RenderThreadDestroy)
		? B3DMakeSharedFromExisting(rawTexture)
		: MakeSharedStandalone<Texture>(rawTexture);

	output->SetShared(output);

	if(!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
		output->Initialize();

	return output;
}

bool VulkanGpuDevice::GetAccelerationStructureSizes(const GpuAccelerationStructureInputs& inputs, GpuAccelerationStructureSizes& outSizes) const
{
	if(!GpuDevice::GetAccelerationStructureSizes(inputs, outSizes))
		return false;

	FrameAllocatorScope frameScope;

	VkAccelerationStructureBuildGeometryInfoKHR buildInformation;
	FrameVector<u32> primitiveCounts;
	if(!VulkanUtility::GetAccelerationStructureBuildInformation(inputs, false, buildInformation, primitiveCounts))
		return false;

	VkAccelerationStructureBuildSizesInfoKHR sizes;
	sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
	sizes.pNext = nullptr;
	sizes.accelerationStructureSize = 0;
	sizes.updateScratchSize = 0;
	sizes.buildScratchSize = 0;

	vkGetAccelerationStructureBuildSizesKHR(mLogicalDevice, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &buildInformation, primitiveCounts.data(), &sizes);

	// Buffer sizes are 32-bit
	static constexpr VkDeviceSize kMaximumSize = std::numeric_limits<u32>::max();
	if(sizes.accelerationStructureSize > kMaximumSize || sizes.buildScratchSize > kMaximumSize || sizes.updateScratchSize > kMaximumSize)
	{
		B3D_LOG(Error, LogRenderBackend, "An acceleration structure needs {0} bytes, its build {1} bytes of scratch memory and its refit {2}. None can exceed 4 GiB.",
			(u64)sizes.accelerationStructureSize, (u64)sizes.buildScratchSize, (u64)sizes.updateScratchSize);
		return false;
	}

	// Without the flag the size of a refit is meaningless, as refits aren't allowed
	const u32 refitScratchSize = inputs.Flags.IsSet(GpuAccelerationStructureBuildFlag::AllowRefit) ? (u32)sizes.updateScratchSize : 0;
	outSizes = GpuAccelerationStructureSizes((u32)sizes.accelerationStructureSize, (u32)sizes.buildScratchSize, refitScratchSize);
	return true;
}

bool VulkanGpuDevice::GetSerializedAccelerationStructureInformation(TArrayView<const u8> data, GpuSerializedAccelerationStructureInformation& outInformation) const
{
	if(!GpuDevice::GetSerializedAccelerationStructureInformation(data, outInformation))
		return false;

	// The sizes follow the two UUIDs that identify the driver
	u64 sizes[2];
	std::memcpy(sizes, data.data() + 2 * VK_UUID_SIZE, sizeof(sizes));

	// Some drivers (AMD) read past the UUIDs and into the structure data when checking compatibility, so all of it must be present
	if(!B3D_ENSURE_LOG(data.size() >= sizes[0], "Serialized acceleration structure data has {0} bytes, fewer than the {1} bytes its header reports.", data.size(), sizes[0]))
		return false;

	VkAccelerationStructureVersionInfoKHR versionInformation;
	versionInformation.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_VERSION_INFO_KHR;
	versionInformation.pNext = nullptr;
	versionInformation.pVersionData = data.data();

	VkAccelerationStructureCompatibilityKHR compatibility = VK_ACCELERATION_STRUCTURE_COMPATIBILITY_INCOMPATIBLE_KHR;
	vkGetDeviceAccelerationStructureCompatibilityKHR(mLogicalDevice, &versionInformation, &compatibility);
	if(compatibility != VK_ACCELERATION_STRUCTURE_COMPATIBILITY_COMPATIBLE_KHR)
		return false;

	if(sizes[0] > std::numeric_limits<u32>::max() || sizes[1] > std::numeric_limits<u32>::max())
		return false;

	outInformation.SerializedSize = (u32)sizes[0];
	outInformation.AccelerationStructureSize = (u32)sizes[1];
	return true;
}

bool VulkanGpuDevice::WriteRayTracingInstances(TArrayView<const GpuRayTracingInstance> instances, void* destination) const
{
	if(!GpuDevice::WriteRayTracingInstances(instances, destination))
		return false;

	// Shaders write the same layout through RayTracingInstances.bslinc
	static_assert(sizeof(VkAccelerationStructureInstanceKHR) == 64, "RayTracingInstances.bslinc writes 64-byte instances.");
	static_assert(offsetof(VkAccelerationStructureInstanceKHR, accelerationStructureReference) == 56, "The structure comes last.");

	auto* const output = static_cast<VkAccelerationStructureInstanceKHR*>(destination);
	for(u32 instanceIndex = 0; instanceIndex < (u32)instances.size(); instanceIndex++)
	{
		const GpuRayTracingInstance& instance = instances[instanceIndex];

		VkGeometryInstanceFlagsKHR flags = 0;
		if(instance.Flags.IsSet(GpuRayTracingInstanceFlag::DisableTriangleCulling))
			flags |= VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;

		// Vulkan's front face is clockwise in a left-handed system. The engine's world is right-handed, so the face rasterization
		// considers the front face looks the other way, unless the instance flips it.
		if(!instance.Flags.IsSet(GpuRayTracingInstanceFlag::FlipTriangleFacing))
			flags |= VK_GEOMETRY_INSTANCE_TRIANGLE_FLIP_FACING_BIT_KHR;

		if(instance.Flags.IsSet(GpuRayTracingInstanceFlag::ForceOpaque))
			flags |= VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR;

		if(instance.Flags.IsSet(GpuRayTracingInstanceFlag::ForceNonOpaque))
			flags |= VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR;

		// A structure never changes its native object, so its address stays valid. Vulkan treats an instance without one as inactive.
		VkDeviceAddress bottomLevelAddress = 0;
		if(instance.BottomLevel != nullptr)
			bottomLevelAddress = static_cast<const VulkanGpuAccelerationStructure&>(*instance.BottomLevel).GetVulkanResource()->GetDeviceAddress();

		VkAccelerationStructureInstanceKHR nativeInstance;
		for(u32 row = 0; row < 3; row++)
		{
			for(u32 column = 0; column < 4; column++)
				nativeInstance.transform.matrix[row][column] = instance.Transform[row][column];
		}

		nativeInstance.instanceCustomIndex = instance.InstanceId;
		nativeInstance.mask = instance.Mask;
		nativeInstance.instanceShaderBindingTableRecordOffset = instance.HitGroupIndexOffset;
		nativeInstance.flags = flags;
		nativeInstance.accelerationStructureReference = bottomLevelAddress;

		// The destination may be write-combined memory, so each instance is written once and never read
		memcpy(&output[instanceIndex], &nativeInstance, sizeof(nativeInstance));
	}

	return true;
}

bool VulkanGpuDevice::WriteAccelerationStructureReferences(TArrayView<const render::GpuAccelerationStructure* const> bottomLevels, void* destination) const
{
	if(!GpuDevice::WriteAccelerationStructureReferences(bottomLevels, destination))
		return false;

	// The reference is the address WriteRayTracingInstances() writes, which stays valid as a structure never changes its native object
	auto* const output = static_cast<u8*>(destination);
	for(u32 structureIndex = 0; structureIndex < (u32)bottomLevels.size(); structureIndex++)
	{
		VkDeviceAddress address = 0;
		if(bottomLevels[structureIndex] != nullptr)
			address = static_cast<const VulkanGpuAccelerationStructure&>(*bottomLevels[structureIndex]).GetVulkanResource()->GetDeviceAddress();

		memcpy(output + structureIndex * sizeof(address), &address, sizeof(address));
	}

	return true;
}

TShared<render::GpuAccelerationStructure> VulkanGpuDevice::CreateGpuAccelerationStructureInternal(const GpuAccelerationStructureCreateInformation& createInformation)
{
	// Shared like other buffers, so accesses on any queue need no ownership transfer, which lets structures rest
	const bool usesConcurrentSharing = mQueueFamilies.Size() > 1;

	VulkanBufferCreateInformation bufferCreateInformation;
	bufferCreateInformation.VkCreateInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	bufferCreateInformation.VkCreateInfo.pNext = nullptr;
	bufferCreateInformation.VkCreateInfo.flags = 0;
	bufferCreateInformation.VkCreateInfo.size = createInformation.Size;
	bufferCreateInformation.VkCreateInfo.usage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
	bufferCreateInformation.VkCreateInfo.sharingMode = usesConcurrentSharing ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE;
	bufferCreateInformation.VkCreateInfo.queueFamilyIndexCount = usesConcurrentSharing ? (u32)mQueueFamilies.Size() : 0;
	bufferCreateInformation.VkCreateInfo.pQueueFamilyIndices = usesConcurrentSharing ? mQueueFamilies.data() : nullptr;
	bufferCreateInformation.Type = GpuBufferType::StructuredStorage;
	bufferCreateInformation.Flags = GpuBufferFlag::None;
	bufferCreateInformation.DebugName = createInformation.Name;

	VulkanBuffer* const buffer = CreateBuffer(bufferCreateInformation, VulkanMemoryFlags(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0), TOptional<VulkanMemoryFlags>());
	VulkanAccelerationStructure* const accelerationStructure = mResourceManager->Create<VulkanAccelerationStructure>(*buffer, createInformation);
	return B3DMakeShared<VulkanGpuAccelerationStructure>(*this, createInformation, *accelerationStructure);
}

TShared<GpuRayTracingPipelineState> VulkanGpuDevice::CreateGpuRayTracingPipelineStateInternal(const GpuRayTracingPipelineStateCreateInformation& createInformation, GpuObjectCreateFlags flags)
{
	TShared<VulkanGpuRayTracingPipelineState> output = B3DMakeSharedFromExisting<VulkanGpuRayTracingPipelineState>(new(B3DAllocate<VulkanGpuRayTracingPipelineState>())
		VulkanGpuRayTracingPipelineState(*this, createInformation));

	if(!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
		output->Initialize();

	return output;
}

TShared<GpuShaderBindingTable> VulkanGpuDevice::CreateGpuShaderBindingTableInternal(const GpuShaderBindingTableCreateInformation& createInformation)
{
	const VulkanGpuRayTracingPipelineState& pipeline = static_cast<const VulkanGpuRayTracingPipelineState&>(*createInformation.Pipeline);
	if(!B3D_ENSURE_LOG(pipeline.GetVulkanResource() != nullptr, "Cannot create a shader binding table for a ray tracing pipeline that failed to compile."))
		return nullptr;

	return B3DMakeShared<VulkanGpuShaderBindingTable>(*this, createInformation);
}

TShared<render::GpuBuffer> VulkanGpuDevice::CreateGpuBufferInternal(const GpuBufferCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags)
{
	VulkanGpuBuffer* rawBuffer = new(B3DAllocate<VulkanGpuBuffer>()) VulkanGpuBuffer(*this, createInformation, allocation);

	TShared<GpuBuffer> output = flags.IsSet(GpuObjectCreateFlag::RenderThreadDestroy)
		? B3DMakeSharedFromExisting(rawBuffer)
		: MakeSharedStandalone<GpuBuffer>(rawBuffer);

	output->SetShared(output);

	if(!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
		output->Initialize();

	return output;
}

GpuVertexInput* VulkanGpuDevice::CreateVertexInput(u32 id, const GpuVertexInputLayout& layout)
{
	return mResourceManager->Create<VulkanVertexInput>(id, layout);
}

TShared<GpuQueryPool> VulkanGpuDevice::CreateQueryPool(const GpuQueryPoolCreateInformation& createInformation)
{
	const bool isAccelerationStructureQuery = createInformation.Type == GpuQueryType::AccelerationStructureCompactedSize || createInformation.Type == GpuQueryType::AccelerationStructureSerializedSize;
	if(isAccelerationStructureQuery && !mSupportsAccelerationStructures)
	{
		B3D_LOG(Error, LogRenderBackend, "Cannot create a pool of acceleration structure queries, the GPU device doesn't support acceleration structures.");
		return nullptr;
	}

	return B3DMakeShared<VulkanGpuQueryPool>(GetResourceManager(), createInformation);
}

TShared<SamplerState> VulkanGpuDevice::CreateSamplerState(const SamplerStateCreateInformation& createInformation, GpuObjectCreateFlags flags)
{
	TShared<SamplerState> output = B3DMakeSharedFromExisting(new (B3DAllocate<VulkanSamplerState>()) VulkanSamplerState(*this, createInformation));

	if(!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
		output->Initialize();

	return output;
}

TShared<EventQuery> VulkanGpuDevice::CreateEventQuery()
{
	return B3DMakeSharedFromExisting(new (B3DAllocate<VulkanEventQuery>()) VulkanEventQuery(*this));
}

TShared<GpuProgram> VulkanGpuDevice::CreateGpuProgram(const GpuProgramCreateInformation& createInformation, GpuObjectCreateFlags flags)
{
	TShared<GpuProgram> output = B3DMakeSharedFromExisting(new(B3DAllocate<VulkanGpuProgram>()) VulkanGpuProgram(*this, createInformation));

	if(!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
		output->Initialize();

	return output;
}

TShared<GpuGraphicsPipelineState> VulkanGpuDevice::CreateGpuGraphicsPipelineState(const GpuGraphicsPipelineStateCreateInformation& createInformation, GpuObjectCreateFlags flags)
{
	TShared<VulkanGpuGraphicsPipelineState> output = B3DMakeSharedFromExisting<VulkanGpuGraphicsPipelineState>(new(B3DAllocate<VulkanGpuGraphicsPipelineState>()) VulkanGpuGraphicsPipelineState(*this, createInformation));

	if(!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
		output->Initialize();

	return output;
}

TShared<GpuComputePipelineState> VulkanGpuDevice::CreateGpuComputePipelineState(const GpuComputePipelineStateCreateInformation& createInformation, GpuObjectCreateFlags flags)
{
	TShared<VulkanGpuComputePipelineState> output = B3DMakeSharedFromExisting<VulkanGpuComputePipelineState>(new(B3DAllocate<VulkanGpuComputePipelineState>()) VulkanGpuComputePipelineState(*this, createInformation));

	if(!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
		output->Initialize();

	return output;
}

TShared<GpuPipelineParameterLayout> VulkanGpuDevice::CreateGpuPipelineParameterLayout(const GpuPipelineParameterLayoutCreateInformation& createInformation)
{
	return B3DMakeSharedFromExisting<VulkanGpuPipelineParameterLayout>(new(B3DAllocate<VulkanGpuPipelineParameterLayout>()) VulkanGpuPipelineParameterLayout(*this, createInformation));
}

TShared<GpuPipelineParameterSetLayout> VulkanGpuDevice::CreateGpuPipelineParameterSetLayout(const GpuProgramParameterDescription& parameterDescription, const TShared<GpuResourceTableLayout>& /*resourceTableLayout*/, u32 /*tableIndex*/)
{
	return B3DMakeShared<VulkanGpuPipelineParameterSetLayout>(*this, parameterDescription);
}

TUnique<GpuParameterSetPool> VulkanGpuDevice::CreateParameterSetPool(const GpuParameterSetPoolCreateInformation& createInformation)
{
	return B3DMakeUnique<VulkanGpuParameterSetPool>(*this, createInformation);
}

TShared<GpuTimelineFence> VulkanGpuDevice::CreateTimelineFence()
{
	return B3DMakeShared<VulkanGpuTimelineFence>(*this);
}

TShared<GpuSplitBarrier> VulkanGpuDevice::CreateSplitBarrier(TOptional<GpuQueueType> releaseQueue, TOptional<GpuQueueType> acquireQueue)
{
	return B3DMakeShared<VulkanSplitBarrier>(*this, releaseQueue, acquireQueue);
}

void VulkanGpuDevice::WaitUntilIdle()
{
	// The submit thread lives from the end of construction to the start of destruction; in the remaining
	// windows the native wait suffices.
	if (mSubmitThread == nullptr)
	{
		ExecuteWaitUntilIdle();
		return;
	}

	GetSubmitThread().WaitUntilIdle();
}

void VulkanGpuDevice::ExecuteSubmit(GpuQueue& queue, const TShared<GpuCommandBuffer>& commandBuffer, const GpuQueueFenceValues& queueWaits,
	TArrayView<const GpuTimelineFenceAndValue> waitFences, TArrayView<const GpuTimelineFenceAndValue> signalFences)
{
	VulkanGpuQueue& vulkanQueue = static_cast<VulkanGpuQueue&>(queue);
	VulkanGpuCommandBuffer& vulkanCommandBuffer = static_cast<VulkanGpuCommandBuffer&>(*commandBuffer);

	const VulkanGpuCommandBufferSubmitInformation submitInformation = vulkanCommandBuffer.PrepareForSubmitOnSubmitThread(vulkanQueue.GetType());
	vulkanQueue.ExecuteSubmitOnSubmitThread(submitInformation, queueWaits, waitFences, signalFences);
}

void VulkanGpuDevice::ExecutePageMappings(TArrayView<const GpuPageMapping> mappings, const GpuTimelineFenceAndValue& signalFence)
{
	if(!B3D_ENSURE(mSparseBindingQueue != VK_NULL_HANDLE && signalFence.Fence != nullptr))
		return;

	FrameAllocatorScope frameScope;

	// Binds of one VkBindSparseInfo execute in no particular order, so a mapping that overlaps an earlier mapping of the same resource starts
	// the next one. Each VkBindSparseInfo binds the mappings from its first mapping index to the next one's. There is always at least one,
	// so the fence is signalled even without mappings.
	const u32 mappingCount = (u32)mappings.size();
	FrameVector<u32> firstMappingIndices;
	firstMappingIndices.push_back(0);
	for(u32 mappingIndex = 1; mappingIndex < mappingCount; mappingIndex++)
	{
		for(u32 earlierMappingIndex = firstMappingIndices.back(); earlierMappingIndex < mappingIndex; earlierMappingIndex++)
		{
			if(mappings[earlierMappingIndex].Resource == mappings[mappingIndex].Resource && mappings[earlierMappingIndex].Pages.Overlaps(mappings[mappingIndex].Pages))
			{
				firstMappingIndices.push_back(mappingIndex);
				break;
			}
		}
	}

	const u32 bindSparseCount = (u32)firstMappingIndices.size();
	firstMappingIndices.push_back(mappingCount);

	// Within one VkBindSparseInfo, the mappings of a resource share its bind infos. Sorting them by resource makes the binds of each resource
	// consecutive.
	FrameVector<const GpuPageMapping*> sortedMappings(mappingCount);
	for(u32 mappingIndex = 0; mappingIndex < mappingCount; mappingIndex++)
		sortedMappings[mappingIndex] = &mappings[mappingIndex];

	// Bind infos point to their binds only once all binds exist, since adding binds may move them. Until then, each bind info's pBinds holds
	// nothing, and its first bind index is in the matching array of first bind indices.
	FrameVector<VkSparseMemoryBind> memoryBinds; // Of buffers and of mip tails
	FrameVector<VkSparseImageMemoryBind> imageMemoryBinds;
	memoryBinds.reserve(mappingCount);

	FrameVector<VkSparseBufferMemoryBindInfo> bufferBinds;
	FrameVector<VkSparseImageOpaqueMemoryBindInfo> imageOpaqueBinds;
	FrameVector<VkSparseImageMemoryBindInfo> imageBinds;
	FrameVector<u32> bufferBindFirstMemoryBindIndices;
	FrameVector<u32> imageOpaqueBindFirstMemoryBindIndices;
	FrameVector<u32> imageBindFirstImageMemoryBindIndices;

	// Index of the first bind info of each VkBindSparseInfo, then the total
	FrameVector<u32> firstBufferBindIndices(bindSparseCount + 1);
	FrameVector<u32> firstImageOpaqueBindIndices(bindSparseCount + 1);
	FrameVector<u32> firstImageBindIndices(bindSparseCount + 1);
	for(u32 bindSparseIndex = 0; bindSparseIndex < bindSparseCount; bindSparseIndex++)
	{
		const u32 firstMappingIndex = firstMappingIndices[bindSparseIndex];
		const u32 endMappingIndex = firstMappingIndices[bindSparseIndex + 1];
		std::sort(sortedMappings.begin() + firstMappingIndex, sortedMappings.begin() + endMappingIndex, [](const GpuPageMapping* a, const GpuPageMapping* b) { return a->Resource < b->Resource; });

		firstBufferBindIndices[bindSparseIndex] = (u32)bufferBinds.size();
		firstImageOpaqueBindIndices[bindSparseIndex] = (u32)imageOpaqueBinds.size();
		firstImageBindIndices[bindSparseIndex] = (u32)imageBinds.size();

		u32 resourceFirstMappingIndex = firstMappingIndex;
		while(resourceFirstMappingIndex < endMappingIndex)
		{
			IGpuResource* resource = sortedMappings[resourceFirstMappingIndex]->Resource;
			u32 resourceEndMappingIndex = resourceFirstMappingIndex + 1;
			while(resourceEndMappingIndex < endMappingIndex && sortedMappings[resourceEndMappingIndex]->Resource == resource)
				resourceEndMappingIndex++;

			const u32 firstMemoryBindIndex = (u32)memoryBinds.size();
			const u32 firstImageMemoryBindIndex = (u32)imageMemoryBinds.size();

			IGpuImageResource* imageResource = resource->AsImage();
			IGpuBufferResource* bufferResource = resource->AsBuffer();
			if(imageResource != nullptr)
			{
				const VulkanImage& image = static_cast<const VulkanImage&>(*imageResource);
				if(B3D_ENSURE(image.IsSparse()))
				{
					const VulkanSparseImageLayout& sparseLayout = static_cast<const VulkanSparseImage&>(image).GetSparseLayout();
					for(u32 mappingIndex = resourceFirstMappingIndex; mappingIndex < resourceEndMappingIndex; mappingIndex++)
						AddSparseImageBinds(*sortedMappings[mappingIndex], sparseLayout, memoryBinds, imageMemoryBinds);
				}

				if(memoryBinds.size() > firstMemoryBindIndex)
				{
					VkSparseImageOpaqueMemoryBindInfo imageOpaqueBind;
					imageOpaqueBind.image = image.GetVulkanHandle();
					imageOpaqueBind.bindCount = (u32)memoryBinds.size() - firstMemoryBindIndex;
					imageOpaqueBind.pBinds = nullptr;
					imageOpaqueBinds.push_back(imageOpaqueBind);

					imageOpaqueBindFirstMemoryBindIndices.push_back(firstMemoryBindIndex);
				}

				if(imageMemoryBinds.size() > firstImageMemoryBindIndex)
				{
					VkSparseImageMemoryBindInfo imageBind;
					imageBind.image = image.GetVulkanHandle();
					imageBind.bindCount = (u32)imageMemoryBinds.size() - firstImageMemoryBindIndex;
					imageBind.pBinds = nullptr;
					imageBinds.push_back(imageBind);

					imageBindFirstImageMemoryBindIndices.push_back(firstImageMemoryBindIndex);
				}
			}
			else if(B3D_ENSURE(bufferResource != nullptr))
			{
				// Virtual buffers have a whole number of pages, so every bind covers whole pages. A mapping without a heap unbinds its pages.
				for(u32 mappingIndex = resourceFirstMappingIndex; mappingIndex < resourceEndMappingIndex; mappingIndex++)
				{
					const GpuPageMapping& mapping = *sortedMappings[mappingIndex];

					VkSparseMemoryBind memoryBind;
					memoryBind.resourceOffset = (VkDeviceSize)mapping.Pages.FirstPageIndex * kGpuPageSize;
					memoryBind.size = (VkDeviceSize)mapping.Pages.PageCount * kGpuPageSize;
					memoryBind.memory = mapping.Heap != nullptr ? ToVulkanGpuHeap(mapping.Heap).Memory : VK_NULL_HANDLE;
					memoryBind.memoryOffset = mapping.Heap != nullptr ? (VkDeviceSize)mapping.FirstHeapPageIndex * kGpuPageSize : 0;
					memoryBind.flags = 0;

					memoryBinds.push_back(memoryBind);
				}

				VkSparseBufferMemoryBindInfo bufferBind;
				bufferBind.buffer = static_cast<VulkanBuffer&>(*bufferResource).GetVulkanHandle();
				bufferBind.bindCount = resourceEndMappingIndex - resourceFirstMappingIndex;
				bufferBind.pBinds = nullptr;
				bufferBinds.push_back(bufferBind);
				bufferBindFirstMemoryBindIndices.push_back(firstMemoryBindIndex);
			}

			resourceFirstMappingIndex = resourceEndMappingIndex;
		}
	}

	firstBufferBindIndices[bindSparseCount] = (u32)bufferBinds.size();
	firstImageOpaqueBindIndices[bindSparseCount] = (u32)imageOpaqueBinds.size();
	firstImageBindIndices[bindSparseCount] = (u32)imageBinds.size();

	for(u32 bindIndex = 0; bindIndex < (u32)bufferBinds.size(); bindIndex++)
		bufferBinds[bindIndex].pBinds = &memoryBinds[bufferBindFirstMemoryBindIndices[bindIndex]];

	for(u32 bindIndex = 0; bindIndex < (u32)imageOpaqueBinds.size(); bindIndex++)
		imageOpaqueBinds[bindIndex].pBinds = &memoryBinds[imageOpaqueBindFirstMemoryBindIndices[bindIndex]];

	for(u32 bindIndex = 0; bindIndex < (u32)imageBinds.size(); bindIndex++)
		imageBinds[bindIndex].pBinds = &imageMemoryBinds[imageBindFirstImageMemoryBindIndices[bindIndex]];

	// Sparse binds may complete out of order, even on one queue, so each waits for the one before, through mSparseBindingTimeline. The last
	// one also signals the page mapping fence.
	const VkSemaphore timelineSemaphore = mSparseBindingTimeline->GetTimelineSemaphore();
	const VkSemaphore lastSignalSemaphores[2] = { timelineSemaphore, static_cast<VulkanGpuTimelineFence&>(*signalFence.Fence).GetTimelineSemaphore() };

	// Bind i waits for value i of the timeline and signals value i + 1
	FrameVector<u64> timelineValues(bindSparseCount + 1);
	for(u32 timelineIndex = 0; timelineIndex <= bindSparseCount; timelineIndex++)
		timelineValues[timelineIndex] = mSparseBindingTimelineValue + timelineIndex;

	mSparseBindingTimelineValue += bindSparseCount;
	const u64 lastSignalValues[2] = { mSparseBindingTimelineValue, signalFence.Value };

	FrameVector<VkTimelineSemaphoreSubmitInfo> timelineSubmitInformations(bindSparseCount);
	FrameVector<VkBindSparseInfo> bindSparseInformations(bindSparseCount);
	for(u32 bindSparseIndex = 0; bindSparseIndex < bindSparseCount; bindSparseIndex++)
	{
		const bool isLast = bindSparseIndex == bindSparseCount - 1;
		const u32 firstBufferBindIndex = firstBufferBindIndices[bindSparseIndex];
		const u32 bufferBindCount = firstBufferBindIndices[bindSparseIndex + 1] - firstBufferBindIndex;
		const u32 firstImageOpaqueBindIndex = firstImageOpaqueBindIndices[bindSparseIndex];
		const u32 imageOpaqueBindCount = firstImageOpaqueBindIndices[bindSparseIndex + 1] - firstImageOpaqueBindIndex;
		const u32 firstImageBindIndex = firstImageBindIndices[bindSparseIndex];
		const u32 imageBindCount = firstImageBindIndices[bindSparseIndex + 1] - firstImageBindIndex;

		VkTimelineSemaphoreSubmitInfo& timelineSubmitInformation = timelineSubmitInformations[bindSparseIndex];
		timelineSubmitInformation.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
		timelineSubmitInformation.pNext = nullptr;
		timelineSubmitInformation.waitSemaphoreValueCount = 1;
		timelineSubmitInformation.pWaitSemaphoreValues = &timelineValues[bindSparseIndex];
		timelineSubmitInformation.signalSemaphoreValueCount = isLast ? 2 : 1;
		timelineSubmitInformation.pSignalSemaphoreValues = isLast ? lastSignalValues : &timelineValues[bindSparseIndex + 1];

		VkBindSparseInfo& bindSparseInformation = bindSparseInformations[bindSparseIndex];
		bindSparseInformation.sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO;
		bindSparseInformation.pNext = &timelineSubmitInformation;
		bindSparseInformation.waitSemaphoreCount = 1;
		bindSparseInformation.pWaitSemaphores = &timelineSemaphore;
		bindSparseInformation.bufferBindCount = bufferBindCount;
		bindSparseInformation.pBufferBinds = bufferBindCount > 0 ? &bufferBinds[firstBufferBindIndex] : nullptr;
		bindSparseInformation.imageOpaqueBindCount = imageOpaqueBindCount;
		bindSparseInformation.pImageOpaqueBinds = imageOpaqueBindCount > 0 ? &imageOpaqueBinds[firstImageOpaqueBindIndex] : nullptr;
		bindSparseInformation.imageBindCount = imageBindCount;
		bindSparseInformation.pImageBinds = imageBindCount > 0 ? &imageBinds[firstImageBindIndex] : nullptr;
		bindSparseInformation.signalSemaphoreCount = isLast ? 2 : 1;
		bindSparseInformation.pSignalSemaphores = isLast ? lastSignalSemaphores : &timelineSemaphore;
	}

	// As with a failed queue submit, the fence never signals, so every submission waiting for it would hang
	const VkResult result = vkQueueBindSparse(mSparseBindingQueue, bindSparseCount, bindSparseInformations.data(), VK_NULL_HANDLE);
	if(result != VK_SUCCESS)
	{
		B3D_LOG(Fatal, LogRenderBackend, "vkQueueBindSparse failed with VkResult {0}{1}. The GPU device is in an unrecoverable state; aborting.",
			(i32)result, (result == VK_ERROR_DEVICE_LOST) ? " (VK_ERROR_DEVICE_LOST)" : "");
	}
}

void VulkanGpuDevice::RefreshCompletionState(GpuQueue& queue, bool forceWait, u64 lastFenceValue)
{
	static_cast<VulkanGpuQueue&>(queue).RefreshCompletionState(forceWait, lastFenceValue);
}

u64 VulkanGpuDevice::GetLastSubmittedFenceValue(const GpuQueue& queue) const
{
	return static_cast<const VulkanGpuQueue&>(queue).GetLastSubmittedProgressValue();
}

u64 VulkanGpuDevice::GetNextSubmitFenceValue(const GpuQueue& queue) const
{
	return static_cast<const VulkanGpuQueue&>(queue).GetNextProgressValue();
}

void VulkanGpuDevice::ExecuteWaitUntilIdle()
{
	const VkResult result = vkDeviceWaitIdle(mLogicalDevice);
	B3D_ASSERT(result == VK_SUCCESS);
}

void VulkanGpuDevice::ExecuteWaitUntilIdle(GpuQueue& queue)
{
	const VkResult result = vkQueueWaitIdle(static_cast<VulkanGpuQueue&>(queue).GetVulkanHandle());
	B3D_ASSERT(result == VK_SUCCESS);
}

void VulkanGpuDevice::BeginFrame()
{
	ASSERT_IF_NOT_RENDER_THREAD
}

void VulkanGpuDevice::ConvertProjectionMatrix(const Matrix4& input, Matrix4& output)
{
	output = input;

	// Flip Y axis
	output[1][1] = -output[1][1];

	// Convert depth range from [-1,1] to [0,1]
	output[2][0] = (output[2][0] + output[3][0]) / 2;
	output[2][1] = (output[2][1] + output[3][1]) / 2;
	output[2][2] = (output[2][2] + output[3][2]) / 2;
	output[2][3] = (output[2][3] + output[3][3]) / 2;
}

GpuUniformBufferInformation VulkanGpuDevice::GenerateUniformBufferInformation(const String& name, TArray<GpuUniformBufferMemberInformation>& inOutUniforms)
{
	GpuUniformBufferInformation uniformBufferInformation;
	uniformBufferInformation.Size = 0;
	uniformBufferInformation.IsShareable = true;
	uniformBufferInformation.Name = name;
	uniformBufferInformation.Slot = 0;
	uniformBufferInformation.Set = 0;

	for(auto& member : inOutUniforms)
	{
		u32 size;
		if(member.Type == GPDT_STRUCT)
		{
			// Structs are always aligned and rounded up to vec4
			size = Math::DivideAndRoundUp(member.ElementSize, 16U) * 4;
			uniformBufferInformation.Size = Math::DivideAndRoundUp(uniformBufferInformation.Size, 4U) * 4;
		}
		else
			size = GpuBackendUtility::CalcStd140MemberSizeAndOffset(member.Type, member.ArraySize, uniformBufferInformation.Size);

		member.ElementSize = size;
		member.ArrayElementStride = size;
		member.CpuOffset = uniformBufferInformation.Size;
		member.GpuOffset = 0;
		uniformBufferInformation.Size += size * member.ArraySize;
		member.ParentUniformBufferSlot = 0;
		member.ParentUniformBufferSet = 0;
	}

	// Uniform buffer size must always be a multiple of 16
	if(uniformBufferInformation.Size % 4 != 0)
		uniformBufferInformation.Size += (4 - (uniformBufferInformation.Size % 4));

	return uniformBufferInformation;
}

float VulkanGpuDevice::ConvertTimestampToMilliseconds(u64 timestamp)
{
	const double timestampToMs = (double)GetDeviceProperties().limits.timestampPeriod / 1e6; // Nano to milli
	return (float)((double)timestamp * timestampToMs);
}

SurfaceFormat VulkanGpuDevice::GetSurfaceFormat(const VkSurfaceKHR& surface, bool useHardwareSRGB) const
{
	uint32_t numFormats;
	VkResult result = vkGetPhysicalDeviceSurfaceFormatsKHR(mPhysicalDevice, surface, &numFormats, nullptr);
	B3D_ASSERT(result == VK_SUCCESS);
	B3D_ASSERT(numFormats > 0);

	VkSurfaceFormatKHR* surfaceFormats = B3DStackAllocate<VkSurfaceFormatKHR>(numFormats);
	result = vkGetPhysicalDeviceSurfaceFormatsKHR(mPhysicalDevice, surface, &numFormats, surfaceFormats);
	B3D_ASSERT(result == VK_SUCCESS);

	SurfaceFormat output;
	output.ColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
	output.ColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;

	PixelFormat depthFormat = VulkanUtility::GetClosestSupportedPixelFormat(*this, PF_D24S8, TEX_TYPE_2D, TextureUsageFlag::DepthStencil, true, false);

	output.DepthFormat = VulkanUtility::GetPixelFormat(depthFormat);

	// If there is no preferred format, use standard RGBA
	if((numFormats == 1) && (surfaceFormats[0].format == VK_FORMAT_UNDEFINED))
	{
		if(useHardwareSRGB)
			output.ColorFormat = VK_FORMAT_R8G8B8A8_SRGB;
		else
			output.ColorFormat = VK_FORMAT_B8G8R8A8_UNORM;

		output.ColorSpace = surfaceFormats[0].colorSpace;
	}
	else
	{
		bool foundFormat = false;

		VkFormat wantedFormatsUNORM[] = {
			VK_FORMAT_R8G8B8A8_UNORM,
			VK_FORMAT_B8G8R8A8_UNORM,
			VK_FORMAT_A8B8G8R8_UNORM_PACK32,
			VK_FORMAT_A8B8G8R8_UNORM_PACK32,
			VK_FORMAT_R8G8B8_UNORM,
			VK_FORMAT_B8G8R8_UNORM
		};

		VkFormat wantedFormatsSRGB[] = {
			VK_FORMAT_R8G8B8A8_SRGB,
			VK_FORMAT_B8G8R8A8_SRGB,
			VK_FORMAT_A8B8G8R8_SRGB_PACK32,
			VK_FORMAT_A8B8G8R8_SRGB_PACK32,
			VK_FORMAT_R8G8B8_SRGB,
			VK_FORMAT_B8G8R8_SRGB
		};

		u32 numWantedFormats;
		VkFormat* wantedFormats;
		if(useHardwareSRGB)
		{
			numWantedFormats = sizeof(wantedFormatsSRGB) / sizeof(wantedFormatsSRGB[0]);
			wantedFormats = wantedFormatsSRGB;
		}
		else
		{
			numWantedFormats = sizeof(wantedFormatsUNORM) / sizeof(wantedFormatsUNORM[0]);
			wantedFormats = wantedFormatsUNORM;
		}

		for(u32 i = 0; i < numWantedFormats; i++)
		{
			for(u32 j = 0; j < numFormats; j++)
			{
				if(surfaceFormats[j].format == wantedFormats[i])
				{
					output.ColorFormat = surfaceFormats[j].format;
					output.ColorSpace = surfaceFormats[j].colorSpace;

					foundFormat = true;
					break;
				}
			}

			if(foundFormat)
				break;
		}

		// If we haven't found anything, fall back to first available
		if(!foundFormat)
		{
			output.ColorFormat = surfaceFormats[0].format;
			output.ColorSpace = surfaceFormats[0].colorSpace;

			if(useHardwareSRGB)
			{
				B3D_LOG(Error, LogRenderBackend, "Cannot find a valid sRGB format for a render window surface, "
											 "falling back to a default format.");
			}
		}
	}

	B3DStackFree(surfaceFormats);
	return output;
}

VulkanBuffer* VulkanGpuDevice::CreateBuffer(const VulkanBufferCreateInformation& createInformation, const GpuAllocation& requestedAllocation, GpuAllocation& outAllocation)
{
	VkBuffer buffer;
	const VkResult createResult = vkCreateBuffer(mLogicalDevice, &createInformation.VkCreateInfo, gVulkanAllocator, &buffer);
	B3D_ASSERT(createResult == VK_SUCCESS);
	(void)createResult;

	// Sparse buffers have no memory of their own. Page mappings bind memory to their pages.
	if((createInformation.VkCreateInfo.flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT) != 0)
	{
		B3D_ASSERT(!requestedAllocation.HasMemory() && !requestedAllocation.IsPending() && "A sparse buffer cannot be created at an allocation.");

		outAllocation = GpuAllocation();
		return mResourceManager->Create<VulkanBuffer>(createInformation, buffer, VulkanAllocationResult());
	}
	else
	{
		VkMemoryRequirements requirements = {};
		vkGetBufferMemoryRequirements(mLogicalDevice, buffer, &requirements);

		// Matches GetMemoryRequirements()
		requirements.alignment = std::max<VkDeviceSize>(requirements.alignment, createInformation.MinimumAlignment);

		const VulkanAllocationResult allocation = ResolveAllocation(requestedAllocation, requirements);
		outAllocation = allocation.Allocation;

		return BindBufferToAllocation(createInformation, buffer, allocation);
	}
}

VulkanBuffer* VulkanGpuDevice::CreateBuffer(const VulkanBufferCreateInformation& createInformation, const VulkanMemoryFlags& memoryFlags,
	const TOptional<VulkanMemoryFlags>& fallbackMemoryFlags)
{
	VkBuffer buffer;
	const VkResult createResult = vkCreateBuffer(mLogicalDevice, &createInformation.VkCreateInfo, gVulkanAllocator, &buffer);
	B3D_ASSERT(createResult == VK_SUCCESS);
	(void)createResult;

	VkMemoryRequirements requirements = {};
	vkGetBufferMemoryRequirements(mLogicalDevice, buffer, &requirements);
	requirements.alignment = std::max<VkDeviceSize>(requirements.alignment, createInformation.MinimumAlignment);

	const u32 memoryTypeIndex = PickMemoryTypeIndex(requirements.memoryTypeBits, memoryFlags);
	B3D_ASSERT(memoryTypeIndex != VK_MAX_MEMORY_TYPES && "No Vulkan memory type satisfies the requested buffer allocation flags.");

	const u32 fallbackMemoryTypeIndex = fallbackMemoryFlags ? PickMemoryTypeIndex(requirements.memoryTypeBits, *fallbackMemoryFlags) : VK_MAX_MEMORY_TYPES;
	const VulkanMemoryType memoryType(memoryTypeIndex, fallbackMemoryTypeIndex, false);
	const VulkanAllocationResult allocation = ResolveAllocation(GpuAllocation::CreatePending(GetOrCreateGpuMemoryAllocator(memoryType)), requirements);
	return BindBufferToAllocation(createInformation, buffer, allocation);
}

VulkanBuffer* VulkanGpuDevice::BindBufferToAllocation(const VulkanBufferCreateInformation& createInformation, VkBuffer buffer, const VulkanAllocationResult& allocation)
{
	B3D_ASSERT(buffer != VK_NULL_HANDLE);
	B3D_ASSERT(allocation.Allocation.HasMemory());

	const VkResult bindResult = vkBindBufferMemory(mLogicalDevice, buffer, ToVulkanGpuHeap(allocation.Allocation.Heap).Memory, allocation.Allocation.Offset);
	B3D_ASSERT(bindResult == VK_SUCCESS);
	(void)bindResult;

	return mResourceManager->Create<VulkanBuffer>(createInformation, buffer, allocation);
}

VulkanImage* VulkanGpuDevice::CreateImage(const VulkanImageCreateInformation& createInformation, const VulkanMemoryFlags& memoryFlags)
{
	VkImage image;
	const VkResult createResult = vkCreateImage(mLogicalDevice, &createInformation.CreateInfo, gVulkanAllocator, &image);
	B3D_ASSERT(createResult == VK_SUCCESS);
	(void)createResult;

	VkMemoryRequirements requirements = {};
	vkGetImageMemoryRequirements(mLogicalDevice, image, &requirements);

	const u32 memoryTypeIndex = PickMemoryTypeIndex(requirements.memoryTypeBits, memoryFlags);
	B3D_ASSERT(memoryTypeIndex != VK_MAX_MEMORY_TYPES && "No Vulkan memory type satisfies the requested image allocation flags.");

	const VulkanMemoryType memoryType(memoryTypeIndex, VK_MAX_MEMORY_TYPES, createInformation.CreateInfo.tiling == VK_IMAGE_TILING_OPTIMAL);
	const VulkanAllocationResult allocation = ResolveAllocation(GpuAllocation::CreatePending(GetOrCreateGpuMemoryAllocator(memoryType)), requirements);
	return BindBufferToAllocation(createInformation, image, allocation);
}

VulkanImage* VulkanGpuDevice::CreateImage(const VulkanImageCreateInformation& createInformation, const GpuAllocation& requestedAllocation, GpuAllocation& outAllocation)
{
	VkImage image;
	const VkResult createResult = vkCreateImage(mLogicalDevice, &createInformation.CreateInfo, gVulkanAllocator, &image);
	B3D_ASSERT(createResult == VK_SUCCESS);
	(void)createResult;

	// Sparse images have no memory of their own. Page mappings bind memory to their pages.
	if((createInformation.CreateInfo.flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT) != 0)
	{
		B3D_ASSERT(!requestedAllocation.HasMemory() && !requestedAllocation.IsPending() && "A sparse image cannot be created at an allocation.");
		B3D_ASSERT(createInformation.SparseLayout.has_value() && "A sparse image needs its page layout.");

		outAllocation = GpuAllocation();
		return mResourceManager->Create<VulkanSparseImage>(createInformation, image);
	}

	VkMemoryRequirements requirements = {};
	vkGetImageMemoryRequirements(mLogicalDevice, image, &requirements);

	const VulkanAllocationResult allocation = ResolveAllocation(requestedAllocation, requirements);
	outAllocation = allocation.Allocation;

	return BindBufferToAllocation(createInformation, image, allocation);
}

VulkanImage* VulkanGpuDevice::BindBufferToAllocation(const VulkanImageCreateInformation& info, VkImage image, const VulkanAllocationResult& allocation)
{
	B3D_ASSERT(image != VK_NULL_HANDLE);
	B3D_ASSERT(allocation.Allocation.HasMemory());

	const VkResult bindResult = vkBindImageMemory(mLogicalDevice, image, ToVulkanGpuHeap(allocation.Allocation.Heap).Memory, allocation.Allocation.Offset);
	B3D_ASSERT(bindResult == VK_SUCCESS);
	(void)bindResult;

	return mResourceManager->Create<VulkanImage>(info, image, allocation);
}

VulkanAllocationResult VulkanGpuDevice::ResolveAllocation(const GpuAllocation& requestedAllocation, const VkMemoryRequirements& requirements) const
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

GpuMemoryRequirements VulkanGpuDevice::GetMemoryRequirements(const TextureCreateInformation& createInformation) const
{
	VulkanTextureDescription description;
	VulkanTexture::BuildVulkanDescription(*this, TextureProperties(createInformation), description);

	VkDeviceImageMemoryRequirements query{};
	query.sType = VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS;
	query.pCreateInfo = &description.CreateInfo;

	VkMemoryRequirements2 requirements{};
	requirements.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;

	vkGetDeviceImageMemoryRequirements(mLogicalDevice, &query, &requirements);

	const u32 memoryTypeIndex = PickMemoryTypeIndex(requirements.memoryRequirements.memoryTypeBits, description.MemoryFlags);
	B3D_ASSERT(memoryTypeIndex != VK_MAX_MEMORY_TYPES && "No Vulkan memory type satisfies the requested image allocation flags.");

	GpuMemoryRequirements output;
	output.MemoryType = VulkanMemoryType(memoryTypeIndex, VK_MAX_MEMORY_TYPES, description.CreateInfo.tiling == VK_IMAGE_TILING_OPTIMAL).Encode();
	output.Size = requirements.memoryRequirements.size;
	output.Alignment = requirements.memoryRequirements.alignment;
	return output;
}

bool VulkanGpuDevice::TryGetVirtualTextureLayout(const TextureCreateInformation& createInformation, GpuVirtualTextureLayout& outLayout) const
{
	VulkanSparseImageLayout sparseLayout;
	if(!TryGetSparseImageLayout(TextureProperties(createInformation), sparseLayout))
		return false;

	outLayout = sparseLayout.PageLayout;
	return true;
}

bool VulkanGpuDevice::TryGetSparseImageLayout(const TextureProperties& properties, VulkanSparseImageLayout& outLayout) const
{
	if(!mCapabilities.HasCapability(RSC_VIRTUAL_TEXTURES))
		return false;

	// 2D textures, arrays and cubemaps only. Volume textures need residencyStandard3DBlockShape and aren't supported yet.
	const bool is2D = properties.Type == TEX_TYPE_2D || properties.Type == TEX_TYPE_CUBE_MAP;
	if(!is2D || properties.SampleCount > 1 || properties.Usage.IsSetAny(TextureUsageFlag::RenderTarget | TextureUsageFlag::DepthStencil))
		return false;

	TextureProperties virtualProperties = properties;
	virtualProperties.Usage |= TextureUsageFlag::Virtual;

	VulkanTextureDescription description;
	VulkanTexture::BuildVulkanDescription(*this, virtualProperties, description);

	const VkImageCreateInfo& createInfo = description.CreateInfo;
	if(createInfo.tiling != VK_IMAGE_TILING_OPTIMAL)
		return false;

	VkImageFormatProperties imageFormatProperties;
	const VkResult imageFormatResult = vkGetPhysicalDeviceImageFormatProperties(mPhysicalDevice, createInfo.format, createInfo.imageType, createInfo.tiling, createInfo.usage, createInfo.flags,
		&imageFormatProperties);
	if(imageFormatResult != VK_SUCCESS || createInfo.mipLevels > imageFormatProperties.maxMipLevels || createInfo.arrayLayers > imageFormatProperties.maxArrayLayers ||
		createInfo.extent.width > imageFormatProperties.maxExtent.width || createInfo.extent.height > imageFormatProperties.maxExtent.height)
	{
		return false;
	}

	// Formats with non-standard blocks or metadata can't be virtual, since pages map to standard blocks only
	TInlineArray<VkSparseImageFormatProperties, 4> sparseFormatProperties;
	u32 sparseFormatPropertyCount = 0;
	vkGetPhysicalDeviceSparseImageFormatProperties(mPhysicalDevice, createInfo.format, createInfo.imageType, createInfo.samples, createInfo.usage, createInfo.tiling, &sparseFormatPropertyCount, nullptr);
	
	sparseFormatProperties.Resize(sparseFormatPropertyCount);
	vkGetPhysicalDeviceSparseImageFormatProperties(mPhysicalDevice, createInfo.format, createInfo.imageType, createInfo.samples, createInfo.usage, createInfo.tiling, &sparseFormatPropertyCount, sparseFormatProperties.Data());

	if(sparseFormatPropertyCount == 0)
		return false;

	for(const VkSparseImageFormatProperties& entry : sparseFormatProperties)
	{
		if((entry.aspectMask & VK_IMAGE_ASPECT_METADATA_BIT) != 0 || (entry.flags & VK_SPARSE_IMAGE_FORMAT_NONSTANDARD_BLOCK_SIZE_BIT) != 0)
			return false;
	}

	VkDeviceImageMemoryRequirements query{};
	query.sType = VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS;
	query.pCreateInfo = &createInfo;
	query.planeAspect = VK_IMAGE_ASPECT_COLOR_BIT;

	VkMemoryRequirements2 memoryRequirements{};
	memoryRequirements.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
	vkGetDeviceImageMemoryRequirements(mLogicalDevice, &query, &memoryRequirements);

	// Textures take pages from the pool of their memory type, and a page must be one sparse block
	const u32 memoryTypeIndex = PickMemoryTypeIndex(memoryRequirements.memoryRequirements.memoryTypeBits, description.MemoryFlags);
	if(memoryTypeIndex == VK_MAX_MEMORY_TYPES || mPagePools[memoryTypeIndex] == nullptr || memoryRequirements.memoryRequirements.alignment != kGpuPageSize)
		return false;

	TInlineArray<VkSparseImageMemoryRequirements2, 4> sparseRequirements;
	u32 sparseRequirementCount = 0;
	vkGetDeviceImageSparseMemoryRequirements(mLogicalDevice, &query, &sparseRequirementCount, nullptr);

	VkSparseImageMemoryRequirements2 emptyRequirements{};
	emptyRequirements.sType = VK_STRUCTURE_TYPE_SPARSE_IMAGE_MEMORY_REQUIREMENTS_2;
	sparseRequirements.Resize(sparseRequirementCount, emptyRequirements);
	vkGetDeviceImageSparseMemoryRequirements(mLogicalDevice, &query, &sparseRequirementCount, sparseRequirements.Data());

	const VkSparseImageMemoryRequirements* colorRequirements = nullptr;
	for(const VkSparseImageMemoryRequirements2& entry : sparseRequirements)
	{
		if((entry.memoryRequirements.formatProperties.aspectMask & VK_IMAGE_ASPECT_COLOR_BIT) != 0)
			colorRequirements = &entry.memoryRequirements;
	}

	if(colorRequirements == nullptr)
		return false;

	// The granularity is in texels, also for compressed formats, and covers one page
	const VkExtent3D& granularity = colorRequirements->formatProperties.imageGranularity;
	const Vector2I blockDimensions = PixelUtility::GetBlockDimensions(description.InternalFormat);
	const u64 blockCount = (u64)(granularity.width / blockDimensions.X) * (granularity.height / blockDimensions.Y) * granularity.depth;
	if(blockCount * PixelUtility::GetBlockSize(description.InternalFormat) != kGpuPageSize || colorRequirements->imageMipTailSize % kGpuPageSize != 0)
		return false;

	GpuVirtualTextureLayout& layout = outLayout.PageLayout;
	layout = GpuVirtualTextureLayout();
	layout.Size = Vector3I((i32)createInfo.extent.width, (i32)createInfo.extent.height, 1);
	layout.MipLevelCount = createInfo.mipLevels;
	layout.TileSize = Vector3I((i32)granularity.width, (i32)granularity.height, 1);
	layout.FirstTailMipLevel = std::min(colorRequirements->imageMipTailFirstLod, createInfo.mipLevels);

	const bool hasTail = layout.FirstTailMipLevel < layout.MipLevelCount;
	layout.TailPageCount = hasTail ? GetGpuPageCount(colorRequirements->imageMipTailSize) : 0;
	layout.HasSharedTail = hasTail && (colorRequirements->formatProperties.flags & VK_SPARSE_IMAGE_FORMAT_SINGLE_MIPTAIL_BIT) != 0;
	layout.UpdatePageCounts(createInfo.arrayLayers);

	outLayout.MipTailOffset = colorRequirements->imageMipTailOffset;
	outLayout.MipTailStride = colorRequirements->imageMipTailStride;
	return true;
}

GpuMemoryRequirements VulkanGpuDevice::GetMemoryRequirements(const GpuBufferCreateInformation& createInformation) const
{
	VulkanMemoryFlags memoryFlags;
	TOptional<VulkanMemoryFlags> fallbackMemoryFlags;
	VulkanGpuBuffer::GetMemoryFlags(*this, createInformation.Type, createInformation.Memory, createInformation.Flags, memoryFlags, fallbackMemoryFlags);

	// Not allowed to have size 0 buffer
	const u32 size = b3d::GpuBuffer::CalculateTotalBufferSize(createInformation, *this);

	// VK_KHR_maintenance4: query the buffer's memory requirements straight from the create-info, with no
	// VkBuffer object. Matches the size and flags of VulkanGpuBuffer::CreateBuffer().
	VkBufferCreateInfo bufferInfo{};
	bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	bufferInfo.flags = VulkanGpuBuffer::GetVkBufferCreateFlags(*this, createInformation.Flags);
	bufferInfo.size = VulkanGpuBuffer::GetVkBufferSize(size != 0 ? size : 64, createInformation.Flags);
	bufferInfo.usage = VulkanGpuBuffer::GetVkBufferUsageFlags(*this, createInformation);

	// Match the sharing mode of VulkanGpuBuffer::CreateBuffer()
	const bool usesConcurrentSharing = mQueueFamilies.Size() > 1;
	bufferInfo.sharingMode = usesConcurrentSharing ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE;
	bufferInfo.queueFamilyIndexCount = usesConcurrentSharing ? (u32)mQueueFamilies.Size() : 0;
	bufferInfo.pQueueFamilyIndices = usesConcurrentSharing ? mQueueFamilies.data() : nullptr;

	VkDeviceBufferMemoryRequirements query{};
	query.sType = VK_STRUCTURE_TYPE_DEVICE_BUFFER_MEMORY_REQUIREMENTS;
	query.pCreateInfo = &bufferInfo;

	VkMemoryRequirements2 requirements{};
	requirements.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;

	vkGetDeviceBufferMemoryRequirements(mLogicalDevice, &query, &requirements);

	const u32 memoryTypeBits = requirements.memoryRequirements.memoryTypeBits;
	const u32 memoryTypeIndex = PickMemoryTypeIndex(memoryTypeBits, memoryFlags);
	B3D_ASSERT(memoryTypeIndex != VK_MAX_MEMORY_TYPES && "No Vulkan memory type satisfies the requested buffer allocation flags.");

	const u32 fallbackMemoryTypeIndex = fallbackMemoryFlags ? PickMemoryTypeIndex(memoryTypeBits, *fallbackMemoryFlags) : VK_MAX_MEMORY_TYPES;

	GpuMemoryRequirements output;
	output.MemoryType = VulkanMemoryType(memoryTypeIndex, fallbackMemoryTypeIndex, false).Encode();
	output.Size = requirements.memoryRequirements.size;
	output.Alignment = std::max<VkDeviceSize>(requirements.memoryRequirements.alignment, VulkanGpuBuffer::GetMinimumAlignment(*this, createInformation.Type, createInformation.Memory, createInformation.Flags));
	return output;
}

IGpuAllocator& VulkanGpuDevice::GetPersistentAllocator(u32 encodedMemoryType)
{
	return GetOrCreateGpuMemoryAllocator(VulkanMemoryType::Decode(encodedMemoryType));
}

void VulkanGpuDevice::GetPersistentAllocators(TArray<IGpuAllocator*>& outAllocators)
{
	Lock lock(mGpuMemoryAllocatorMutex);
	for (const auto& entry : mGpuMemoryAllocators)
		outAllocators.Add(entry.second.get());
}

void VulkanGpuDevice::FreeMemory(VulkanAllocationResult& allocation)
{
	if (!allocation.Allocation.IsOwned())
		return;

	allocation.Allocation.Allocator->FreeAndReclaim(allocation.Allocation);
	allocation.MappedMemory = nullptr;
}

u8* VulkanGpuDevice::MapMemory(const VulkanAllocationResult& allocation, VkDeviceSize offset) const
{
	B3D_ASSERT(allocation.MappedMemory != nullptr && "Allocation does not live in a host-visible / persistently-mapped heap.");
	return static_cast<u8*>(allocation.MappedMemory) + offset;
}

void VulkanGpuDevice::UnmapMemory(const VulkanAllocationResult& /*allocation*/) const
{
	// No-op: heaps backing host-visible memory types are persistently mapped at heap creation.
}

void VulkanGpuDevice::InvalidateMemory(const VulkanAllocationResult& allocation, VkDeviceSize offset, VkDeviceSize size) const
{
	if (!allocation.Allocation.HasMemory())
		return;

	const VkMappedMemoryRange range = BuildNonCoherentMappedMemoryRange(allocation, offset, size, mDeviceProperties.limits.nonCoherentAtomSize);

	const VkResult result = vkInvalidateMappedMemoryRanges(mLogicalDevice, 1, &range);
	B3D_ASSERT(result == VK_SUCCESS);
	(void)result;
}

void VulkanGpuDevice::FlushMemory(const VulkanAllocationResult& allocation, VkDeviceSize offset, VkDeviceSize size) const
{
	if (!allocation.Allocation.HasMemory())
		return;

	const VkMappedMemoryRange range = BuildNonCoherentMappedMemoryRange(allocation, offset, size, mDeviceProperties.limits.nonCoherentAtomSize);

	const VkResult result = vkFlushMappedMemoryRanges(mLogicalDevice, 1, &range);
	B3D_ASSERT(result == VK_SUCCESS);
	(void)result;
}

u32 VulkanGpuDevice::PickMemoryTypeIndex(u32 typeBits, const VulkanMemoryFlags& memoryFlags) const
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

TGpuTlsfAllocator<VulkanHeapBackend>& VulkanGpuDevice::GetOrCreateGpuMemoryAllocator(const VulkanMemoryType& memoryType)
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

TGpuLinearPagePool<VulkanHeapBackend>& VulkanGpuDevice::GetOrCreateLinearPagePool(u32 memoryTypeIndex)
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

TUnique<IGpuAllocator> VulkanGpuDevice::CreateScratchAllocator(u32 encodedMemoryType, IGpuCompletionTracker& completionTracker, GpuScratchAllocatorFlags allocatorFlags)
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

IGpuTransientHeapPool* VulkanGpuDevice::GetTransientHeapPool(u32 encodedMemoryType)
{
	const VulkanMemoryType memoryType = VulkanMemoryType::Decode(encodedMemoryType);
	B3D_ASSERT(memoryType.Index < mMemoryProperties.memoryTypeCount);

	return mTransientHeapPools[memoryType.Index];
}

IGpuPagePool* VulkanGpuDevice::GetPagePool(u32 encodedMemoryType)
{
	const VulkanMemoryType memoryType = VulkanMemoryType::Decode(encodedMemoryType);
	B3D_ASSERT(memoryType.Index < mMemoryProperties.memoryTypeCount);

	return mPagePools[memoryType.Index];
}

void VulkanGpuDevice::InitializeCapabilities()
{
	const VkPhysicalDeviceProperties& deviceProperties = GetDeviceProperties();
	const VkPhysicalDeviceFeatures& deviceFeatures =GetDeviceFeatures();
	const VkPhysicalDeviceLimits& deviceLimits = deviceProperties.limits;

	GpuDriverVersion driverVersion;
	driverVersion.Major = ((uint32_t)(deviceProperties.apiVersion) >> 22);
	driverVersion.Minor = ((uint32_t)(deviceProperties.apiVersion) >> 12) & 0x3ff;
	driverVersion.Release = (uint32_t)(deviceProperties.apiVersion) & 0xfff;
	driverVersion.Build = 0;

	mCapabilities.DriverVersion = driverVersion;
	mCapabilities.DeviceName = deviceProperties.deviceName;

	// Determine vendor
	switch(deviceProperties.vendorID)
	{
	case 0x10DE:
		mCapabilities.DeviceVendor = GPU_NVIDIA;
		break;
	case 0x1002:
		mCapabilities.DeviceVendor = GPU_AMD;
		break;
	case 0x163C:
	case 0x8086:
		mCapabilities.DeviceVendor = GPU_INTEL;
		break;
	case 0x106B:
		mCapabilities.DeviceVendor = GPU_APPLE;
		break;
	default:
		mCapabilities.DeviceVendor = GPU_UNKNOWN;
		break;
	};

	mCapabilities.BackendName = "Vulkan";

	if(deviceFeatures.textureCompressionBC)
		mCapabilities.SetCapability(RSC_TEXTURE_COMPRESSION_BC);

	if(deviceFeatures.textureCompressionETC2)
		mCapabilities.SetCapability(RSC_TEXTURE_COMPRESSION_ETC2);

	if(deviceFeatures.textureCompressionASTC_LDR)
		mCapabilities.SetCapability(RSC_TEXTURE_COMPRESSION_ASTC);

	mCapabilities.SetCapability(RSC_COMPUTE_PROGRAM);
	mCapabilities.SetCapability(RSC_LOAD_STORE);
	mCapabilities.SetCapability(RSC_LOAD_STORE_MSAA);
	mCapabilities.SetCapability(RSC_BYTECODE_CACHING);
	mCapabilities.SetCapability(RSC_TEXTURE_VIEWS);
	mCapabilities.SetCapability(RSC_RENDER_TARGET_LAYERS);
	mCapabilities.SetCapability(RSC_MULTI_THREADED_CB);
	mCapabilities.SetCapability(RSC_NO_DEPTH_STENCIL_SPLIT_BARRIERS);

	if(deviceLimits.timestampComputeAndGraphics && deviceLimits.timestampPeriod > 0.0f)
		mCapabilities.SetCapability(RSC_TIMER_QUERIES);

	mCapabilities.Conventions.NdcYAxis = GpuBackendConventions::Axis::Down;
	mCapabilities.Conventions.MatrixOrder = GpuBackendConventions::MatrixOrder::ColumnMajor;

	mCapabilities.VertexBufferCount = deviceLimits.maxVertexInputBindings;
	mCapabilities.RenderTargetCount = deviceLimits.maxColorAttachments;

	mCapabilities.SampledTexturesPerStage[GPT_FRAGMENT_PROGRAM] = deviceLimits.maxPerStageDescriptorSampledImages;
	mCapabilities.SampledTexturesPerStage[GPT_VERTEX_PROGRAM] = deviceLimits.maxPerStageDescriptorSampledImages;
	mCapabilities.SampledTexturesPerStage[GPT_COMPUTE_PROGRAM] = deviceLimits.maxPerStageDescriptorSampledImages;

	mCapabilities.UniformBufferCountPerStage[GPT_FRAGMENT_PROGRAM] = deviceLimits.maxPerStageDescriptorUniformBuffers;
	mCapabilities.UniformBufferCountPerStage[GPT_VERTEX_PROGRAM] = deviceLimits.maxPerStageDescriptorUniformBuffers;
	mCapabilities.UniformBufferCountPerStage[GPT_COMPUTE_PROGRAM] = deviceLimits.maxPerStageDescriptorUniformBuffers;

	mCapabilities.StorageTexturesPerStage[GPT_FRAGMENT_PROGRAM] = deviceLimits.maxPerStageDescriptorStorageImages;
	mCapabilities.StorageTexturesPerStage[GPT_COMPUTE_PROGRAM] = deviceLimits.maxPerStageDescriptorStorageImages;

	if(deviceFeatures.geometryShader)
	{
		mCapabilities.SetCapability(RSC_GEOMETRY_PROGRAM);
		mCapabilities.AddShaderProfile("gs_5_0");
		mCapabilities.SampledTexturesPerStage[GPT_GEOMETRY_PROGRAM] = deviceLimits.maxPerStageDescriptorSampledImages;
		mCapabilities.UniformBufferCountPerStage[GPT_GEOMETRY_PROGRAM] = deviceLimits.maxPerStageDescriptorUniformBuffers;
		mCapabilities.GeometryProgramNumOutputVertices = deviceLimits.maxGeometryOutputVertices;
	}

	if(deviceFeatures.tessellationShader)
	{
		mCapabilities.SetCapability(RSC_TESSELLATION_PROGRAM);

		mCapabilities.SampledTexturesPerStage[GPT_HULL_PROGRAM] = deviceLimits.maxPerStageDescriptorSampledImages;
		mCapabilities.SampledTexturesPerStage[GPT_DOMAIN_PROGRAM] = deviceLimits.maxPerStageDescriptorSampledImages;

		mCapabilities.UniformBufferCountPerStage[GPT_HULL_PROGRAM] = deviceLimits.maxPerStageDescriptorUniformBuffers;
		mCapabilities.UniformBufferCountPerStage[GPT_DOMAIN_PROGRAM] = deviceLimits.maxPerStageDescriptorUniformBuffers;
	}

	mCapabilities.TotalSampledTexturesCount = mCapabilities.SampledTexturesPerStage[GPT_FRAGMENT_PROGRAM] + mCapabilities.SampledTexturesPerStage[GPT_VERTEX_PROGRAM] + mCapabilities.SampledTexturesPerStage[GPT_GEOMETRY_PROGRAM] + mCapabilities.SampledTexturesPerStage[GPT_HULL_PROGRAM] + mCapabilities.SampledTexturesPerStage[GPT_DOMAIN_PROGRAM] + mCapabilities.SampledTexturesPerStage[GPT_COMPUTE_PROGRAM];

	mCapabilities.TotalUniformBuffersCount = mCapabilities.UniformBufferCountPerStage[GPT_FRAGMENT_PROGRAM] + mCapabilities.UniformBufferCountPerStage[GPT_VERTEX_PROGRAM] + mCapabilities.UniformBufferCountPerStage[GPT_GEOMETRY_PROGRAM] + mCapabilities.UniformBufferCountPerStage[GPT_HULL_PROGRAM] + mCapabilities.UniformBufferCountPerStage[GPT_DOMAIN_PROGRAM] + mCapabilities.UniformBufferCountPerStage[GPT_COMPUTE_PROGRAM];

	mCapabilities.TotalStorageTexturesCount = mCapabilities.StorageTexturesPerStage[GPT_FRAGMENT_PROGRAM] + mCapabilities.StorageTexturesPerStage[GPT_COMPUTE_PROGRAM];
	mCapabilities.MinimumUniformBufferOffsetAlignment = (u32)deviceLimits.minUniformBufferOffsetAlignment;
	mCapabilities.OptimalBufferToBufferCopyOffsetAlignment = (u32)deviceLimits.optimalBufferCopyOffsetAlignment;
	mCapabilities.OptimalBufferToImageCopyOffsetAlignment = (u32)deviceLimits.optimalBufferCopyRowPitchAlignment;
	mCapabilities.MaximumPushConstantSize = deviceLimits.maxPushConstantsSize;

	VkPhysicalDeviceDescriptorIndexingProperties descriptorIndexingProperties = {};
	descriptorIndexingProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES;

	VkPhysicalDeviceAccelerationStructurePropertiesKHR accelerationStructureProperties = {};
	accelerationStructureProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;

	VkPhysicalDeviceRayTracingPipelinePropertiesKHR rayTracingPipelineProperties = {};
	rayTracingPipelineProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR;

	VkPhysicalDeviceProperties2 properties2 = {};
	properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
	properties2.pNext = &descriptorIndexingProperties;

	if(mSupportsAccelerationStructures)
	{
		accelerationStructureProperties.pNext = properties2.pNext;
		properties2.pNext = &accelerationStructureProperties;
	}

	if(mSupportsRayTracingPipeline)
	{
		rayTracingPipelineProperties.pNext = properties2.pNext;
		properties2.pNext = &rayTracingPipelineProperties;
	}

	vkGetPhysicalDeviceProperties2(mPhysicalDevice, &properties2);

	if(mSupportsAccelerationStructures)
	{
		GpuRayTracingCapabilities& rayTracing = mCapabilities.RayTracing;
		rayTracing.ScratchOffsetAlignment = accelerationStructureProperties.minAccelerationStructureScratchOffsetAlignment;
		rayTracing.InstanceSize = sizeof(VkAccelerationStructureInstanceKHR);
		rayTracing.MaximumInstanceCount = accelerationStructureProperties.maxInstanceCount;
		rayTracing.MaximumGeometryCount = accelerationStructureProperties.maxGeometryCount;
		rayTracing.MaximumPrimitiveCount = accelerationStructureProperties.maxPrimitiveCount;

		// Serialized data starts with two UUIDs, then its size, the size of the deserialized structure and the number of bottom level
		// structure handles that follow, each 64 bits. Copies to and from memory need 256 byte aligned addresses.
		rayTracing.SupportsSerialization = true;
		rayTracing.SerializedHeaderSize = 2 * VK_UUID_SIZE + 3 * sizeof(u64);
		rayTracing.SerializedDataAlignment = 256;

		mCapabilities.SetCapability(RSC_ACCELERATION_STRUCTURES);

		if(mSupportsRayQuery)
			mCapabilities.SetCapability(RSC_RAY_QUERY);

		if(mSupportsRayTracingPipeline)
		{
			rayTracing.ShaderGroupHandleSize = rayTracingPipelineProperties.shaderGroupHandleSize;
			rayTracing.ShaderRecordAlignment = rayTracingPipelineProperties.shaderGroupHandleAlignment;
			rayTracing.ShaderTableAlignment = rayTracingPipelineProperties.shaderGroupBaseAlignment;
			rayTracing.MaximumShaderRecordStride = rayTracingPipelineProperties.maxShaderGroupStride;
			rayTracing.MaximumRecursionDepth = rayTracingPipelineProperties.maxRayRecursionDepth;
			rayTracing.MaximumHitAttributeSize = rayTracingPipelineProperties.maxRayHitAttributeSize;
			rayTracing.SupportsCallablePrograms = true;

			mCapabilities.SetCapability(RSC_RAY_TRACING_PIPELINE);
		}
	}

	// The page mapping queue exists only if gpu.VirtualMemory is on and the device has sparse residency of buffers. Pages must also consist
	// of whole sparse blocks.
	if(mSparseBindingQueue != VK_NULL_HANDLE)
	{
		GpuVirtualMemoryCapabilities& virtualMemory = mCapabilities.VirtualMemory;
		virtualMemory.MaximumVirtualSize = deviceLimits.sparseAddressSpaceSize;
		virtualMemory.SupportsPageAliasing = deviceFeatures.sparseResidencyAliased == VK_TRUE;
		virtualMemory.ReadsZeroFromUncommittedPages = deviceProperties.sparseProperties.residencyNonResidentStrict == VK_TRUE;

		VkBufferCreateInfo bufferCreateInformation{};
		bufferCreateInformation.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
		bufferCreateInformation.flags = VulkanGpuBuffer::GetVkBufferCreateFlags(*this, GpuBufferFlag::Virtual);
		bufferCreateInformation.size = kGpuPageSize;
		bufferCreateInformation.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
		bufferCreateInformation.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

		VkDeviceBufferMemoryRequirements query{};
		query.sType = VK_STRUCTURE_TYPE_DEVICE_BUFFER_MEMORY_REQUIREMENTS;
		query.pCreateInfo = &bufferCreateInformation;

		VkMemoryRequirements2 requirements{};
		requirements.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;

		vkGetDeviceBufferMemoryRequirements(mLogicalDevice, &query, &requirements);

		const VkDeviceSize sparseBlockSize = requirements.memoryRequirements.alignment;
		if(sparseBlockSize > 0 && kGpuPageSize % sparseBlockSize == 0)
			mCapabilities.SetCapability(RSC_VIRTUAL_BUFFERS);
		else
		{
			B3D_LOG(Warning, LogRenderBackend, "Vulkan: Virtual buffers are unsupported, as the device's sparse block size of {0} bytes doesn't divide the {1} byte page size.",
				(u64)sparseBlockSize, kGpuPageSize);
			virtualMemory = GpuVirtualMemoryCapabilities();
		}

		// Pages of 2D images are standard 64 KiB sparse image blocks, and views of virtual textures clamp their minimum level of detail. Buffers
		// and images share page pools, so a buffer page next to an image page in one heap must be at least the buffer-image granularity away.
		const bool supportsVirtualTextures = mCapabilities.HasCapability(RSC_VIRTUAL_BUFFERS) && deviceFeatures.sparseResidencyImage2D == VK_TRUE &&
			deviceProperties.sparseProperties.residencyStandard2DBlockShape == VK_TRUE && mSupportsImageViewMinLod &&
			deviceProperties.limits.bufferImageGranularity <= kGpuPageSize;
		if(supportsVirtualTextures)
		{
			virtualMemory.SupportsMipmappedTextureArrays = true;
			mCapabilities.SetCapability(RSC_VIRTUAL_TEXTURES);
		}
	}

	if(mSupportsBindlessResources)
	{
		mCapabilities.MaximumBindlessSamplerCount = std::min(descriptorIndexingProperties.maxPerStageDescriptorUpdateAfterBindSamplers,
			descriptorIndexingProperties.maxDescriptorSetUpdateAfterBindSamplers);

		// Every bindless heap set comes from its own update-after-bind pool, and up to that many heaps may be alive at once
		const u32 maximumHeapCount = RenderThread::kMaximumFramesInFlight + 1;
		const u32 descriptorsPerHeap = descriptorIndexingProperties.maxUpdateAfterBindDescriptorsInAllPools / maximumHeapCount;
		const u32 samplersPerHeap = std::min(gGpuBindlessSamplerCapacity.Get(), mCapabilities.MaximumBindlessSamplerCount);
		const u32 resourcesPerHeap = descriptorsPerHeap > samplersPerHeap ? descriptorsPerHeap - samplersPerHeap : 0;

		// A mutable descriptor counts against the limits of every type it can hold
		mCapabilities.MaximumBindlessResourceCount = std::min({
			resourcesPerHeap,
			descriptorIndexingProperties.maxPerStageDescriptorUpdateAfterBindSampledImages,
			descriptorIndexingProperties.maxPerStageDescriptorUpdateAfterBindStorageBuffers,
			descriptorIndexingProperties.maxDescriptorSetUpdateAfterBindSampledImages,
			descriptorIndexingProperties.maxDescriptorSetUpdateAfterBindStorageBuffers,
			descriptorIndexingProperties.maxPerStageUpdateAfterBindResources,
			descriptorIndexingProperties.maxUpdateAfterBindDescriptorsInAllPools });

		mCapabilities.SetCapability(RSC_BINDLESS_RESOURCES);
	}

	B3D_ENSURE_LOG(mCapabilities.MaximumPushConstantSize >= kMaxPushConstantSizeInBytes, "Vulkan device supports only {0} push-constant bytes; the engine requires at least {1} bytes.", mCapabilities.MaximumPushConstantSize, kMaxPushConstantSizeInBytes);

	// Integrated GPUs share memory with the CPU, so any memory the CPU can access will do. The local memory of a discrete GPU is CPU-writable
	// when HOST_VISIBLE types are on a DEVICE_LOCAL heap as large as its largest one (Resizable BAR). Without it, a smaller DEVICE_LOCAL heap
	// with HOST_VISIBLE types is the BAR window. Comparing sizes rather than heaps keeps the order of equally large heaps from mattering.
	u64 largestLocalHeapSize = 0;
	for(u32 heapIndex = 0; heapIndex < mMemoryProperties.memoryHeapCount; heapIndex++)
	{
		const VkMemoryHeap& heap = mMemoryProperties.memoryHeaps[heapIndex];
		if((heap.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0)
			largestLocalHeapSize = std::max(heap.size, largestLocalHeapSize);
	}

	u64 largestCpuWritableLocalHeapSize = 0;
	for(u32 typeIndex = 0; typeIndex < mMemoryProperties.memoryTypeCount; typeIndex++)
	{
		const VkMemoryType& type = mMemoryProperties.memoryTypes[typeIndex];
		if((type.propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0)
			continue;

		const u64 heapSize = mMemoryProperties.memoryHeaps[type.heapIndex].size;
		if((type.propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0)
			largestCpuWritableLocalHeapSize = std::max(heapSize, largestCpuWritableLocalHeapSize);
	}

	const bool isUnified = deviceProperties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU || deviceProperties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
	if(isUnified)
	{
		mCapabilities.SetCapability(RSC_UNIFIED_MEMORY);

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
	else if(gGpuResizableBar.Get() && largestLocalHeapSize > 0 && largestCpuWritableLocalHeapSize >= largestLocalHeapSize)
	{
		mCapabilities.SetCapability(RSC_RESIZABLE_BAR);
		mHasFullSpeedMappableGpuMemory = true;
	}
}
