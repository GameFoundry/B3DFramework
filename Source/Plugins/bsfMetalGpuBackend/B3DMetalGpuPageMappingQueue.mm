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
			 * Within a mip level, pages are tiles in raster order, and a map operation assigns heap tiles to its region in row-major order. So the
			 * pages of each depth slice of tiles of a mip level become up to three regions: the rest of the first row, the whole rows after it and
			 * the start of the last row. Regions stay within one depth slice of tiles, since Metal doesn't document the order of tiles over depth.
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
				for (const GpuVirtualTexturePageRun& run : layout.GetPageRuns(mapping.Pages))
				{
					B3D_ASSERT(run.Type != GpuVirtualTexturePageRunType::SharedTail);

					if (run.IsTail())
					{
						fnAddOperation(run.Pages.FirstPageIndex, run.ArrayLayer, run.MipLevel, MTLRegionMake2D(run.FirstTileIndex, 0, run.Pages.PageCount, 1));
						continue;
					}

					const u32 rowLength = (u32)run.TileCount.X;
					const u32 sliceLength = rowLength * (u32)run.TileCount.Y;
					u32 tileOffset = 0;
					while (tileOffset < run.Pages.PageCount)
					{
						const Vector3I tile = run.GetTileCoordinate(tileOffset);
						const u32 remainingSliceTileCount = sliceLength - ((u32)tile.Y * rowLength + (u32)tile.X);
						const u32 remainingTileCount = std::min(run.Pages.PageCount - tileOffset, remainingSliceTileCount);

						MTLRegion region;
						if (tile.X != 0 || remainingTileCount < rowLength)
							region = MTLRegionMake3D((u32)tile.X, (u32)tile.Y, (u32)tile.Z, std::min(rowLength - (u32)tile.X, remainingTileCount), 1, 1);
						else
							region = MTLRegionMake3D(0, (u32)tile.Y, (u32)tile.Z, rowLength, remainingTileCount / rowLength, 1);

						fnAddOperation(run.Pages.FirstPageIndex + tileOffset, run.ArrayLayer, run.MipLevel, region);
						tileOffset += (u32)(region.size.width * region.size.height);
					}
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
						const GpuVirtualTextureLayout* layout = image->GetVirtualLayout();
						if (B3D_ENSURE(layout != nullptr))
							AddTextureMappingOperations(mapping, *layout, textureOperations);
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
