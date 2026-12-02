//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DMetalGpuPageMappingQueue.h"
#include "B3DMetalGpuDevice.h"
#include "B3DMetalGpuBuffer.h"
#include "B3DMetalGpuTimelineFence.h"
#include "B3DMetalGpuMemoryManager.h"
#include "B3DMetalTexture.h"
#include "Allocators/B3DFrameAllocator.h"
#include "Debug/B3DLog.h"
#include "GpuBackend/B3DGpuDeviceCapabilities.h"
#include "GpuBackend/B3DGpuVirtualMemory.h"
#include "GpuBackend/Allocators/B3DGpuResource.h"

namespace b3d
{
	namespace render
	{
		namespace
		{
			/**
			 * Adds the operations that update the mappings of the pages of @p mapping, pages of a texture with @p layout, to @p outOperations.
			 * Within a mip level, pages are tiles in raster order, and a map operation assigns heap tiles to its region in the same order. So the
			 * pages of a mip level become up to three regions: the rest of the first row, the whole rows after it and the start of the last row.
			 * Pages of the tail are addressed by their index in the tail, at the first mip level of the tail.
			 */
			void AddTextureMappingOperations(const GpuPageMapping& mapping, const GpuVirtualTextureLayout& layout, FrameVector<MTL4UpdateSparseTextureMappingOperation>& outOperations)
			{
				const auto fnAddOperation = [&mapping, &outOperations](u32 pageIndex, u32 arrayLayer, u32 mipLevel, const MTLRegion& region)
				{
					MTL4UpdateSparseTextureMappingOperation operation;
					operation.mode = mapping.Heap != nullptr ? MTLSparseTextureMappingModeMap : MTLSparseTextureMappingModeUnmap;
					operation.textureRegion = region;
					operation.textureLevel = mipLevel;
					operation.textureSlice = arrayLayer;
					operation.heapOffset = mapping.Heap != nullptr ? mapping.FirstHeapPageIndex + pageIndex - mapping.Pages.FirstPageIndex : 0;
					outOperations.push_back(operation);
				};

				// Every array layer has a tail of its own (see TryGetSparseTextureLayout() in B3DMetalTexture.mm)
				const u32 endPageIndex = mapping.Pages.GetEndPageIndex();
				u32 pageIndex = mapping.Pages.FirstPageIndex;
				while (pageIndex < endPageIndex)
				{
					const u32 arrayLayer = pageIndex / layout.PageCountPerLayer;
					const u32 firstLayerPageIndex = arrayLayer * layout.PageCountPerLayer;

					const u32 tailEndPageIndex = firstLayerPageIndex + layout.TailPageCount;
					if (pageIndex < tailEndPageIndex)
					{
						const u32 rangeEndPageIndex = std::min(tailEndPageIndex, endPageIndex);
						fnAddOperation(pageIndex, arrayLayer, layout.FirstTailMipLevel, MTLRegionMake2D(pageIndex - firstLayerPageIndex, 0, rangeEndPageIndex - pageIndex, 1));
						pageIndex = rangeEndPageIndex;
						continue;
					}

					// Mip levels follow the tail, from the smallest to the largest
					u32 mipLevel = layout.FirstTailMipLevel - 1;
					u32 firstMipPageIndex = tailEndPageIndex;
					Vector3I tileCount = layout.GetTileCount(mipLevel);
					while (pageIndex >= firstMipPageIndex + (u32)(tileCount.X * tileCount.Y))
					{
						firstMipPageIndex += (u32)(tileCount.X * tileCount.Y);
						mipLevel--;
						tileCount = layout.GetTileCount(mipLevel);
					}

					const u32 rangeEndPageIndex = std::min(firstMipPageIndex + (u32)(tileCount.X * tileCount.Y), endPageIndex);
					const u32 rowLength = (u32)tileCount.X;
					const u32 endTileIndex = rangeEndPageIndex - firstMipPageIndex;
					u32 tileIndex = pageIndex - firstMipPageIndex;
					while (tileIndex < endTileIndex)
					{
						const u32 tileX = tileIndex % rowLength;
						const u32 tileY = tileIndex / rowLength;
						const u32 remainingTileCount = endTileIndex - tileIndex;

						MTLRegion region;
						if (tileX != 0 || remainingTileCount < rowLength)
							region = MTLRegionMake2D(tileX, tileY, std::min(rowLength - tileX, remainingTileCount), 1);
						else
							region = MTLRegionMake2D(0, tileY, rowLength, remainingTileCount / rowLength);

						fnAddOperation(firstMipPageIndex + tileIndex, arrayLayer, mipLevel, region);
						tileIndex += (u32)(region.size.width * region.size.height);
					}

					pageIndex = rangeEndPageIndex;
				}
			}
		} // namespace

		MetalGpuPageMappingQueue::MetalGpuPageMappingQueue(MetalGpuDevice& device, const IGpuCompletionTracker& frameCompletionTracker)
			: GpuPageMappingQueue(device, frameCompletionTracker)
		{
			const GpuDeviceCapabilities& capabilities = device.GetCapabilities();
			if (!capabilities.HasCapability(RSC_VIRTUAL_BUFFERS))
				return;

			id<MTLDevice> metalDevice = device.GetMetalDevice();

			MTL4CommandQueueDescriptor* pageMappingQueueDescriptor = [[MTL4CommandQueueDescriptor alloc] init];
			pageMappingQueueDescriptor.label = @"Banshee page mapping queue";

			NSError* error = nil;
			mCommandQueue = [metalDevice newMTL4CommandQueueWithDescriptor:pageMappingQueueDescriptor error:&error];
			if (mCommandQueue == nil)
			{
				B3D_LOG(Fatal, LogRenderBackend, "Failed to create the Metal page mapping queue: {0}",
					error ? String([[error localizedDescription] UTF8String]) : String("No error details were provided."));
			}

			[mCommandQueue addResidencySet:device.GetMemoryManager().GetResidencySet().GetMetalResidencySet()];

			if (capabilities.HasCapability(RSC_VIRTUAL_TEXTURES))
			{
				mBarrierCommandBuffer = [metalDevice newCommandBuffer];
				if (mBarrierCommandBuffer == nil)
					B3D_LOG(Fatal, LogRenderBackend, "Failed to create the Metal page mapping barrier command buffer.");
			}
		}

		void MetalGpuPageMappingQueue::QueueMapInternal(TArrayView<const GpuPageMapping> mappings, const GpuTimelineFenceAndValue& signalFence)
		{
			// Without RSC_VIRTUAL_BUFFERS no page table makes mappings
			if (!B3D_ENSURE_LOG(mCommandQueue != nil, "The Metal device doesn't support page mappings."))
				return;

			id<MTLSharedEvent> signalEvent = signalFence.Fence != nullptr ? static_cast<MetalGpuTimelineFence&>(*signalFence.Fence).GetSharedEvent() : nil;
			if (!B3D_ENSURE_LOG(signalEvent != nil, "Cannot execute page mappings without an event to signal."))
				return;

			FrameAllocatorScope frameScope;
			FrameVector<MTL4UpdateSparseBufferMappingOperation> bufferOperations;
			FrameVector<MTL4UpdateSparseTextureMappingOperation> textureOperations;
			bufferOperations.reserve(mappings.size());
			textureOperations.reserve(mappings.size());

			// Commits the residency of page heaps created since the last submission, before the mappings refer to them
			static_cast<MetalGpuDevice&>(GetDevice()).GetMemoryManager().GetResidencySet().Commit([this, mappings, signalEvent, &signalFence, &bufferOperations, &textureOperations]()
			{
				// Consecutive mappings of one resource to one heap are one update. Mappings are only grouped while consecutive, so they execute
				// in the order they were made.
				bool hasTextureMappings = false;
				for (u32 mappingIndex = 0; mappingIndex < (u32)mappings.size(); mappingIndex++)
				{
					const GpuPageMapping& mapping = mappings[mappingIndex];

					IGpuImageResource* const imageResource = mapping.Resource->AsImage();
					MetalImage* const image = static_cast<MetalImage*>(imageResource);
					if (image != nullptr)
					{
						if (B3D_ENSURE(image->IsSparse()))
							AddTextureMappingOperations(mapping, static_cast<MetalSparseImage*>(image)->GetPageLayout(), textureOperations);
					}
					else
					{
						// Sparse tiles are pages, see RSC_VIRTUAL_BUFFERS
						MTL4UpdateSparseBufferMappingOperation operation;
						operation.mode = mapping.Heap != nullptr ? MTLSparseTextureMappingModeMap : MTLSparseTextureMappingModeUnmap;
						operation.bufferRange = NSMakeRange(mapping.Pages.FirstPageIndex, mapping.Pages.PageCount);
						operation.heapOffset = mapping.Heap != nullptr ? mapping.FirstHeapPageIndex : 0;

						bufferOperations.push_back(operation);
					}

					const bool isLastOfGroup = mappingIndex + 1 == (u32)mappings.size() || mappings[mappingIndex + 1].Resource != mapping.Resource || mappings[mappingIndex + 1].Heap != mapping.Heap;
					if (!isLastOfGroup)
						continue;

					// Unmapping takes no heap
					id<MTLHeap> heap = mapping.Heap != nullptr ? ToMetalGpuHeap(mapping.Heap).Heap : nil;
					if (image != nullptr)
					{
						if (!textureOperations.empty())
						{
							[mCommandQueue updateTextureMappings:image->GetMetalHandle() heap:heap operations:textureOperations.data() count:textureOperations.size()];
							hasTextureMappings = true;
						}

						textureOperations.clear();
					}
					else
					{
						id<MTLBuffer> buffer = static_cast<MetalBuffer*>(mapping.Resource->AsBuffer())->GetMetalHandle();
						[mCommandQueue updateBufferMappings:buffer heap:heap operations:bufferOperations.data() count:bufferOperations.size()];
						bufferOperations.clear();
					}
				}

				// Metal documents a barrier against MTLStageResourceState only for texture mappings, so buffer mappings are ordered by the
				// event alone
				if (hasTextureMappings)
					EncodeBarrier(signalFence);

				// Submissions that access the changed pages wait for the event on their own queue
				[mCommandQueue signalEvent:signalEvent value:signalFence.Value];
			});
		}

		void MetalGpuPageMappingQueue::EncodeBarrier(const GpuTimelineFenceAndValue& signalFence)
		{
			// TODO - Risk: Whether this barrier orders anything is unverified. The encoder has no dispatches, and the work that reads the mapped
			// textures runs on other queues, which only wait for the event. Apple's "issue a barrier against MTLStageResourceState" may mean a
			// barrier in the consuming encoders instead, which would mean emitting it when a texture is first used after mappings (for example
			// through the transition waits on the page mapping fence). Confirm on darwin CI with validation enabled before relying on it.

			// The memory of an allocator can be reused once the GPU finished the barrier recorded with it
			const u64 completedFenceValue = signalFence.Fence->GetCompletedValue();
			BarrierAllocator* barrierAllocator = nullptr;
			for (BarrierAllocator& entry : mBarrierAllocators)
			{
				if (entry.FenceValue <= completedFenceValue)
				{
					[entry.Allocator reset];
					barrierAllocator = &entry;
					break;
				}
			}

			if (barrierAllocator == nullptr)
			{
				BarrierAllocator newAllocator;
				newAllocator.Allocator = [static_cast<MetalGpuDevice&>(GetDevice()).GetMetalDevice() newCommandAllocator];
				if (newAllocator.Allocator == nil)
				{
					B3D_LOG(Fatal, LogRenderBackend, "Failed to create a Metal command allocator for page mappings.");
					return;
				}

				mBarrierAllocators.Add(newAllocator);
				barrierAllocator = &mBarrierAllocators.Back();
			}

			barrierAllocator->FenceValue = signalFence.Value;

			// Work committed to the queue after the barrier, the signal of the page mapping fence included, waits for the mappings
			[mBarrierCommandBuffer beginCommandBufferWithAllocator:barrierAllocator->Allocator];
			id<MTL4ComputeCommandEncoder> encoder = [mBarrierCommandBuffer computeCommandEncoder];
			[encoder barrierAfterQueueStages:MTLStageResourceState beforeStages:MTLStageDispatch visibilityOptions:MTL4VisibilityOptionDevice];
			[encoder endEncoding];
			[mBarrierCommandBuffer endCommandBuffer];

			id<MTL4CommandBuffer> commandBuffers[1] = { mBarrierCommandBuffer };
			[mCommandQueue commit:commandBuffers count:1];
		}
	} // namespace render
} // namespace b3d
