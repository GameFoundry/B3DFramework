//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DD3D12Prerequisites.h"
#include "GpuBackend/B3DGpuPageMappingQueue.h"

namespace b3d::render
{
	class D3D12GpuDevice;

	/** @addtogroup D3D12GpuBackend
	 *  @{
	 */

	/** DirectX 12 implementation of GpuPageMappingQueue. Executes page mappings as tile mapping updates of reserved resources. */
	class D3D12GpuPageMappingQueue final : public GpuPageMappingQueue
	{
	public:
		/**
		 * @param	device					Device whose virtual buffers and textures the mappings change.
		 * @param	frameCompletionTracker	See GpuPageMappingQueue::GpuPageMappingQueue().
		 * @param	commandQueue			Copy queue that executes the mappings, outside the engine's queues. Null if the device doesn't support
		 *									virtual buffers.
		 */
		D3D12GpuPageMappingQueue(D3D12GpuDevice& device, const IGpuCompletionTracker& frameCompletionTracker, ID3D12CommandQueue* commandQueue);

	protected:
		void QueueMapInternal(TArrayView<const GpuPageMapping> mappings, const GpuTimelineFenceAndValue& signalFence) override;

	private:
		ComPtr<ID3D12CommandQueue> mCommandQueue;
	};

	/** @} */
} // namespace b3d::render
