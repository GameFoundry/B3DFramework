//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DMetalPrerequisites.h"
#include "GpuBackend/B3DGpuPageMappingQueue.h"
#include "GpuBackend/B3DGpuTimelineFence.h"

namespace b3d
{
	namespace render
	{
		class MetalGpuDevice;

		/** @addtogroup MetalGpuBackend
		 *  @{
		 */

		/**
		 * Metal implementation of GpuPageMappingQueue. Executes page mappings as sparse mapping updates on a command queue that is none of the
		 * engine's queues, so mappings never wait for work submitted to them.
		 */
		class MetalGpuPageMappingQueue final : public GpuPageMappingQueue
		{
		public:
			/**
			 * Creates the native command queue if @p device supports virtual buffers (RSC_VIRTUAL_BUFFERS). The device's capabilities and heap
			 * allocator must be initialized.
			 */
			MetalGpuPageMappingQueue(MetalGpuDevice& device, const IGpuCompletionTracker& frameCompletionTracker);

		protected:
			void QueueMapInternal(TArrayView<const GpuPageMapping> mappings, const GpuTimelineFenceAndValue& signalFence) override;

		private:
			/** Command allocator of a resource state barrier on the page mapping queue, reusable once its fence value is signalled. */
			struct BarrierAllocator
			{
				id<MTL4CommandAllocator> Allocator = nil;
				u64 FenceValue = 0; /**< Value of the page mapping fence signalled after the barrier. */
			};

			/**
			 * Encodes a barrier on the page mapping queue that makes work after it wait for the texture mappings executed before it, which Metal
			 * requires for texture mappings.
			 */
			void EncodeBarrier(const GpuTimelineFenceAndValue& signalFence);

			/** Queue that executes page mappings. Nil without RSC_VIRTUAL_BUFFERS. */
			id<MTL4CommandQueue> mCommandQueue = nil;

			/** Command buffer of the barriers of EncodeBarrier(), and the allocators of its recordings. Nil without RSC_VIRTUAL_TEXTURES. */
			id<MTL4CommandBuffer> mBarrierCommandBuffer = nil;
			TArray<BarrierAllocator> mBarrierAllocators;
		};

		/** @} */
	} // namespace render
} // namespace b3d
