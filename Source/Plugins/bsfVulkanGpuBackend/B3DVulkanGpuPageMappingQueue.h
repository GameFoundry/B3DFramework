//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DVulkanPrerequisites.h"
#include "GpuBackend/B3DGpuPageMappingQueue.h"

namespace b3d
{
	class VulkanGpuTimelineFence;

	namespace render
	{
		class VulkanGpuDevice;

		/** @addtogroup Vulkan
		 *  @{
		 */

		/** Vulkan implementation of GpuPageMappingQueue. Executes page mappings through sparse binding. */
		class VulkanGpuPageMappingQueue final : public GpuPageMappingQueue
		{
		public:
			/**
			 * @param	device					Device whose virtual buffers and textures the mappings change.
			 * @param	frameCompletionTracker	See GpuPageMappingQueue::GpuPageMappingQueue().
			 * @param	sparseBindingQueue		Queue with sparse binding support that executes the mappings. No other thread may use it while the
			 *									submit thread runs. Null if the device doesn't support virtual buffers.
			 */
			VulkanGpuPageMappingQueue(VulkanGpuDevice& device, const IGpuCompletionTracker& frameCompletionTracker, VkQueue sparseBindingQueue);
			~VulkanGpuPageMappingQueue() override;

		protected:
			void QueueMapInternal(TArrayView<const GpuPageMapping> mappings, const GpuTimelineFenceAndValue& signalFence) override;

		private:
			VkQueue mSparseBindingQueue = VK_NULL_HANDLE;

			/** Orders each sparse bind on mSparseBindingQueue after the one before. Null without mSparseBindingQueue. */
			TUnique<VulkanGpuTimelineFence> mSparseBindingTimeline;

			/** Value the last sparse bind signalled mSparseBindingTimeline with. */
			u64 mSparseBindingTimelineValue = 0;
		};

		/** @} */
	} // namespace render
} // namespace b3d
