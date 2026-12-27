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
		class GpuBuffer;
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
		u32 PendingMoveCount = 0; /**< Background moves whose copies await publication at a frame boundary. */
		u64 PendingMoveByteCount = 0; /**< Destination memory reserved by those moves. */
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
	 * While a texture or buffer is copied in the background, reads continue to use its original allocation. A write invalidates the copy.
	 */
	class GpuMemoryDefragmenter
	{
	public:
		B3D_EXPORT explicit GpuMemoryDefragmenter(GpuDevice& device);
		B3D_EXPORT ~GpuMemoryDefragmenter();

		GpuMemoryDefragmenter(const GpuMemoryDefragmenter&) = delete;
		GpuMemoryDefragmenter& operator=(const GpuMemoryDefragmenter&) = delete;

		/** Starts background moves before recording the frame. Called by GpuDevice::BeginFrame(). Pair with EndFrame(). Render thread only. */
		B3D_EXPORT void BeginFrame();

		/**
		 * Applies completed background moves and queues the frame's other moves. Called by GpuDevice::EndFrame() after
		 * command buffers have been queued for submission and before bindless heap updates. Render thread only.
		 */
		B3D_EXPORT void EndFrame();

		/** Returns the counters of the moves made so far. */
		const GpuDefragmentationStatistics& GetStatistics() const { return mStatistics; }

	private:
		friend class GpuBackendManager;
		friend class render::GpuBuffer;

		/** Resources considered during a planning pass. */
		enum class Pass
		{
			AllResources, /**< All movable resources when there is no background pass. */
			/**
			 * Buffers without GpuBufferFlag::GpuWrite, and on devices with RSC_CONCURRENT_SAMPLED_TEXTURE_COPIES, sampleable-only textures that were
			 * written and don't have a depth format. Copied while the frame renders.
			 */
			Background,
			FrameEnd /**< Remaining textures and buffers, copied on the graphics queue at frame end. */
		};

		struct Relocation;

		/** A cancelled move yields the budget to other textures and buffers until RetryFrame. */
		struct DeferredMove
		{
			WeakSPtr<render::RenderProxy> Source;
			u64 RetryFrame = 0;
		};

		/**
		 * Returns the type of the queue that copies background moves: the transfer queue, or the compute queue on devices without one. Returns
		 * GQT_GRAPHICS if the device has neither, and then nothing moves in the background. Thread safe.
		 */
		GpuQueueType GetCopyQueueType() const;

		/** Plans moves for @p pass within the frame's remaining budget. */
		void PlanMoves(Pass pass);

		/**
		 * Creates a texture or buffer at the destination of @p move, which then owns that memory, and returns it with its source in
		 * @p outRelocation. Returns false if creation fails. The destination is then freed and the move counts as cancelled.
		 */
		bool TryCreateRelocation(GpuAllocationMove& move, Relocation& outRelocation);

		/** Waits for background reads and releases the resources and command pool on the render thread before device destruction. */
		void ShutDown();

		GpuDevice& mDevice;
		TArray<GpuAllocationMove> mMoves; /**< Scratch storage shared by the two planning passes. */
		Pass mFrameEndPass = Pass::AllResources; /**< Excludes resources that move in the background when BeginFrame() ran a background pass. */
		u32 mFirstAllocatorIndex = 0; /**< Rotate the first allocator so that each gets a turn with the full budget. */
		GpuDefragmentationStatistics mStatistics;

		TShared<render::GpuCommandBufferPool> mCopyPool; /**< Created on the first frame with background moves. */
		GpuTimelineFenceAndValue mCopyCompletion; /**< Shared by the copies of all pending relocations. The next submission reuses it once they all finish. */
		TArray<Relocation> mPendingRelocations; /**< Background moves whose copies were submitted. */
		UnorderedMap<const render::RenderProxy*, DeferredMove> mDeferredMoves; /**< Keyed by the texture or buffer that couldn't move. */
	};

	/** @} */
} // namespace b3d
