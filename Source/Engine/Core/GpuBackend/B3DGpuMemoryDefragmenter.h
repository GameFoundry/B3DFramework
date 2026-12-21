//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Utility/B3DConfigVariable.h"

namespace b3d
{
	class GpuDevice;
	class GpuWorkContext;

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
		u32 LastPassLockedCount = 0; /**< Candidates skipped during planning because of a relocation lock. */
		u32 LastPassUnsubmittedCount = 0; /**< Candidates skipped during planning because a command buffer still holds an unsubmitted reference. */
		u32 LastPassCancelledCount = 0; /**< Planned moves abandoned before the copy could be queued. */
		u64 LastPassMovedByteCount = 0; /**< Number of bytes moved by the last pass. */
	};

	/**
	 * Moves textures and buffers in persistent GPU memory, so that free memory coalesces and heaps empty out. Each pass plans moves
	 * with the device's persistent allocators (see IGpuAllocator::PlanDefragmentation()), copies the contents of each moved resource
	 * into a texture or buffer created at the reserved memory, and exchanges their native resources (see render::Texture::Relocate()
	 * and render::GpuBuffer::Relocate()). Moved resources keep their proxies and bindless indices. Enabled by gpu.Defragmentation.
	 *
	 * Moves resources at rest once all command buffers referencing them have been queued for submission. They may still be executing.
	 * Render targets, depth-stencil targets, frame graph resources and CPU-accessible textures stay in place. Only non-staging buffers in
	 * GpuBufferMemory::Device can move. Use GpuBufferUtility::Write() or TextureUtility::Write() to order writes after a pending copy.
	 * A direct CPU write through a mapping can be overwritten by the copy.
	 */
	class B3D_EXPORT GpuMemoryDefragmenter
	{
	public:
		explicit GpuMemoryDefragmenter(GpuDevice& device);

		/**
		 * Plans and queues moves within the per-frame budget, if gpu.Defragmentation is enabled. Must run before the device applies the
		 * frame's pending bindless changes. Finish recording and queuing work that accesses movable resources before running the pass.
		 * Hold a GpuRelocationLock for any such access that spans the pass. Render thread only.
		 */
		void Run();

		/** Returns the counters of the moves made so far. */
		const GpuDefragmentationStatistics& GetStatistics() const { return mStatistics; }

	private:
		GpuDevice& mDevice;
		u32 mFirstAllocatorIndex = 0; /**< Index of the allocator the next pass plans with first, so no allocator takes every budget. */
		GpuDefragmentationStatistics mStatistics;
	};

	/** @} */
} // namespace b3d
