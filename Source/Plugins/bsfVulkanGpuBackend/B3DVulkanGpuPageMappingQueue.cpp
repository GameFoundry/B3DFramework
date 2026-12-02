//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DVulkanGpuPageMappingQueue.h"
#include "B3DVulkanGpuDevice.h"
#include "B3DVulkanGpuBuffer.h"
#include "B3DVulkanGpuTimelineFence.h"
#include "B3DVulkanHeapBackend.h"
#include "B3DVulkanTexture.h"
#include "GpuBackend/B3DGpuVirtualMemory.h"
#include "GpuBackend/Allocators/B3DGpuResource.h"

#include <algorithm>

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
}

VulkanGpuPageMappingQueue::VulkanGpuPageMappingQueue(VulkanGpuDevice& device, const IGpuCompletionTracker& frameCompletionTracker, VkQueue sparseBindingQueue)
	: GpuPageMappingQueue(device, frameCompletionTracker), mSparseBindingQueue(sparseBindingQueue)
{
	if(mSparseBindingQueue != VK_NULL_HANDLE)
		mSparseBindingTimeline = B3DMakeUnique<VulkanGpuTimelineFence>(device);
}

VulkanGpuPageMappingQueue::~VulkanGpuPageMappingQueue() = default;

void VulkanGpuPageMappingQueue::QueueMapInternal(TArrayView<const GpuPageMapping> mappings, const GpuTimelineFenceAndValue& signalFence)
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
