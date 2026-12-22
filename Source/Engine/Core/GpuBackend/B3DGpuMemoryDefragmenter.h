//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "GpuBackend/B3DGpuTimelineFence.h"
#include "Utility/B3DConfigVariable.h"

namespace b3d
{
	class GpuDevice;
	struct GpuAllocationMove;

	namespace render
	{
		class GpuCommandBufferPool;
	}

	/** Enables GpuMemoryDefragmenter. */
	extern B3D_EXPORT TConfigVariable<bool> gGpuDefragmentation;

	/** @addtogroup GpuBackend
	 *  @{
	 */

	/** Counters of the moves made by GpuMemoryDefragmenter. */
	struct GpuDefragmentationStatistics
	{
		u64 MoveCount = 0; /**< Number of textures and buffers moved since the device was created. */
		u64 MovedByteCount = 0; /**< Number of bytes moved since the device was created. */
		u32 LastPassMoveCount = 0; /**< Number of textures and buffers moved by the last pass. */
		u64 LastPassMovedByteCount = 0; /**< Number of bytes moved by the last pass. */
		u32 LastPassLockedCount = 0; /**< Candidates skipped during planning because of a relocation lock. */
		u32 LastPassUnsubmittedCount = 0; /**< Candidates skipped during planning because a command buffer still holds an unsubmitted reference. */
		u32 LastPassCancelledCount = 0; /**< Planned moves abandoned before publication. */
		u32 PendingBufferCount = 0; /**< Copies awaiting publication at a frame boundary. */
		u64 PendingBufferByteCount = 0; /**< Destination memory reserved by those copies. */
	};

	/**
	 * Moves textures and buffers in persistent GPU memory, so that free memory coalesces and heaps empty out. Each pass plans moves
	 * with the device's persistent allocators (see IGpuAllocator::PlanDefragmentation()), copies the contents of each moved resource
	 * into a texture or buffer created at the reserved memory, and exchanges their native resources (see render::Texture::Relocate()
	 * and render::GpuBuffer::Relocate()). Moved resources keep their proxies and bindless indices. Enabled by gpu.Defragmentation.
	 *
	 * Moves resources at rest once all command buffers referencing them have been queued for submission. They may still be executing.
	 * Render targets, depth-stencil targets, frame graph resources and CPU-accessible textures stay in place. Only non-staging buffers in
	 * GpuBufferMemory::Device can move. Use GpuBufferUtility::Write() or TextureUtility::Write() to order writes with moves.
	 * While a buffer is copied in the background, reads continue to use its original allocation. A write invalidates the copy.
	 */
	class B3D_EXPORT GpuMemoryDefragmenter
	{
	public:
		explicit GpuMemoryDefragmenter(GpuDevice& device);
		~GpuMemoryDefragmenter();

		GpuMemoryDefragmenter(const GpuMemoryDefragmenter&) = delete;
		GpuMemoryDefragmenter& operator=(const GpuMemoryDefragmenter&) = delete;

		/** Starts background moves before recording the frame. Called by GpuDevice::BeginFrame(). Pair with EndFrame(). Render thread only. */
		void BeginFrame();

		/**
		 * Applies completed background moves and queues the frame's other moves. Called by GpuDevice::EndFrame() after
		 * command buffers have been queued for submission and before bindless heap updates. Render thread only.
		 */
		void EndFrame();

		/** Returns the counters of the moves made so far. */
		const GpuDefragmentationStatistics& GetStatistics() const { return mStatistics; }

	private:
		friend class GpuBackendManager;

		/** Resources considered during a planning pass. */
		enum class Pass
		{
			AllResources, /**< All movable resources when there is no background pass. */
			TransferQueue, /**< Buffers without GpuBufferFlag::GpuWrite, copied while the frame renders. */
			GraphicsQueue /**< Textures and GPU-writable buffers, moved at frame end. */
		};

		struct BufferCopy;

		/** A cancelled move yields the budget to other buffers until RetryFrame. */
		struct DeferredMove
		{
			WeakSPtr<render::GpuBuffer> Source;
			u64 RetryFrame = 0;
		};

		/** Plans moves for @p pass within the frame's remaining budget. */
		void PlanMoves(Pass pass);

		/** Waits for background reads and releases the buffers and command pool on the render thread before device destruction. */
		void ShutDown();

		GpuDevice& mDevice;
		TArray<GpuAllocationMove> mMoves; /**< Scratch storage shared by the two planning passes. */
		Pass mFrameEndPass = Pass::AllResources; /**< Excludes buffers handled by the transfer queue when BeginFrame() ran a background pass. */
		u32 mFirstAllocatorIndex = 0; /**< Rotate the first allocator so that each gets a turn with the full budget. */
		GpuDefragmentationStatistics mStatistics;

		TShared<render::GpuCommandBufferPool> mCopyPool; /**< Created on the first frame with background moves. */
		GpuTimelineFenceAndValue mCopyCompletion; /**< Shared by all pending buffer copies. The next submission reuses it once they all finish. */
		TArray<BufferCopy> mPendingBufferCopies;
		UnorderedMap<const render::GpuBuffer*, DeferredMove> mDeferredMoves;
	};

	/** @} */
} // namespace b3d
