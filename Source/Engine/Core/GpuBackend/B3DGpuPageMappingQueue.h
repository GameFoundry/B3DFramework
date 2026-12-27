//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "GpuBackend/B3DGpuVirtualMemory.h"
#include "Threading/B3DThreading.h"
#include "Utility/B3DTArrayView.h"

namespace b3d
{
	class GpuDevice;
	class GpuPageTable;
	class IGpuCompletionTracker;
	struct GpuTimelineFenceAndValue;

	/** @addtogroup GpuBackend-Internal
	 *  @{
	 */

	/**
	 * Changes of the memory behind pages of virtual buffers and textures, which the submit thread executes with one native call. See
	 * GpuPageMappingQueue::QueueMap().
	 */
	struct GpuPageMappingBatch
	{
		GpuPageMappingBatch() = default;

		TArray<GpuPageMapping> Mappings; /**< In the order they were made. Each resource is pinned until the GPU finishes the batch. */
		bool ChangesBindlessResources = false; /**< True if a mapping changes a resource with a bindless slot. */
	};

	/** @} */

	/** @addtogroup GpuBackend
	 *  @{
	 */

	/**
	 * Maps and unmaps the pages of virtual buffers and textures on a device, updating each resource's GpuPageTable and queuing the native
	 * GPU mapping operations.
	 *
	 * TryCommit() gives pages memory, either from the device's page pool or from a user-provided GpuPageAllocation, and Decommit() removes it.
	 * New memory is visible to command buffers submitted after the call, and to none submitted before. Queued mappings execute on the GPU ahead
	 * of the next submission (or immediately upon Flush()), which waits for them only if it uses the resource, or binds a bindless heap while
	 * the resource has a bindless slot. The CPU can't access newly committed pages through mapped memory until then, so GpuBufferUtility::Write()
	 * and Read() go through a staging buffer meanwhile. TryCommitImmediately() maps them before returning, where the device supports it.
	 *
	 * Decommitted memory stays mapped until the GPU finishes the current frame, since work of that frame may still use it. Until then the pages
	 * have a pending removal, and only a pool commit that gives them their old memory back is accepted.
	 *
	 * @note	Thread safe, except for QueueMap() and NotifyBatchesCompleted(), which only the submit thread calls. State of the backend
	 *			implementation is only accessed by the submit thread, unless noted otherwise.
	 */
	class GpuPageMappingQueue
	{
	public:
		B3D_EXPORT virtual ~GpuPageMappingQueue();

		/**
		 * Gives memory from the device's page pool to the pages of @p range in @p pageTable that have none. Its contents are undefined, except
		 * on pages with a pending removal of pool memory, which get their old memory back, contents included. Returns false and changes nothing
		 * if the pool is out of memory. Pages with a pending removal of memory from a GpuPageAllocation can't be committed until the removal
		 * completes.
		 *
		 * Commit the pages a frame needs early in the frame, before recording the work that uses them, then call Flush() once. The mappings
		 * then execute while the GPU is still busy with the previous frame, instead of making the first submission that uses them wait. Group
		 * commits under one flush, since every flush has a fixed cost regardless of how many pages it maps.
		 */
		B3D_EXPORT bool TryCommit(GpuPageTable& pageTable, const GpuPageRange& range);

		/**
		 * Same as TryCommit(GpuPageTable&, const GpuPageRange&), except the memory is mapped before this method returns, so the CPU can access
		 * the pages through mapped memory right away. Returns false and changes nothing if the device doesn't support it (see
		 * GpuVirtualMemoryCapabilities::SupportsImmediateMapping) or mappings of the resource are queued. Call TryCommit() then instead.
		 * Mappings stay queued until the submit thread executes them, after Flush() or the next submission.
		 */
		B3D_EXPORT bool TryCommitImmediately(GpuPageTable& pageTable, const GpuPageRange& range);

		/**
		 * Gives @p memory to the pages of @p pageTable starting at @p firstPageIndex, one page of the table per page of @p memory. The table
		 * doesn't own @p memory, which must stay alive until the GPU finishes the frame in which Decommit() removes it. Use it to share memory
		 * between resources. Returns false and changes nothing if a page already has memory or a pending removal. To give pages different
		 * memory, Decommit() them first; this succeeds once the GPU finishes the frame of the decommit.
		 */
		B3D_EXPORT bool TryCommit(GpuPageTable& pageTable, u32 firstPageIndex, const GpuPageAllocation& memory);

		/**
		 * Removes the memory of the pages of @p range in @p pageTable. The memory stays mapped until the GPU finishes the current frame, so
		 * work submitted in this frame may still access the pages, and work of later frames must not. Memory from the page pool then goes back
		 * to it.
		 */
		B3D_EXPORT void Decommit(GpuPageTable& pageTable, const GpuPageRange& range);

		/**
		 * Submits the queued page mappings to the submit thread immediately, instead of waiting for the next submission. Call it right after
		 * commits, before recording the work that uses them, so the mappings execute while the GPU is still busy with earlier work. Make all
		 * commits first and flush once, since every flush pays a fixed cost regardless of how many pages it maps.
		 */
		B3D_EXPORT void Flush();

		/** Returns true if mappings are queued and not yet handed to the submit thread. */
		B3D_EXPORT bool HasQueuedMappings() const;

		/**
		 * @name Internal
		 * @{
		 */

		/**
		 * Queues the pending removals of every page table whose frame has completed, and returns their owned memory to the page pool. Tables
		 * left without pending removals are unregistered.
		 */
		B3D_EXPORT void QueueCompletedRemovals();

		/**
		 * Unregisters @p pageTable, which Decommit() registers while it has pending removals. Its destructor calls it, before the table is
		 * gone, so QueueCompletedRemovals() never takes removals of a destroyed table. Does nothing if it is not registered.
		 */
		B3D_EXPORT void UnregisterTable(GpuPageTable& pageTable);

		/**
		 * Queues the mappings of @p batch, which Flush() handed to the submit thread, on the GPU. They apply after every mapping queued on the
		 * GPU before them, and no longer count as queued by HasQueuedMappings(). The queue keeps the batch, and its resources pinned, until
		 * NotifyBatchesCompleted() reports the value of @p signalFence complete.
		 *
		 * @param	batch			Batch to map.
		 * @param	signalFence		Submit thread's page mapping fence, and the value the batch signals once its mappings apply. The value
		 *							increases with every batch.
		 */
		B3D_EXPORT void QueueMap(GpuPageMappingBatch&& batch, const GpuTimelineFenceAndValue& signalFence);

		/** Releases the pins of the executed batches whose fence value is @p completedFenceValue or less, see QueueMap(). */
		B3D_EXPORT void NotifyBatchesCompleted(u64 completedFenceValue);

		/** Drops the queued and executed batches and releases their pins. The GPU must be idle. */
		B3D_EXPORT void Clear();

		/** @} */

	protected:
		/** @p frameCompletionTracker decides when pending removals are queued. Its marker is the device's frame index. */
		B3D_EXPORT GpuPageMappingQueue(GpuDevice& device, const IGpuCompletionTracker& frameCompletionTracker);

		/** Returns the device whose virtual buffers and textures the mappings change. */
		GpuDevice& GetDevice() const { return mDevice; }

		/**
		 * Changes the memory behind pages of virtual buffers and textures (GpuBufferFlag::Virtual, TextureUsageFlag::Virtual). A virtual
		 * resource has GPU addresses but no memory of its own. Its address range is split into pages of kGpuPageSize bytes, and each page is
		 * mapped to a page of memory in a heap, or to none. This is the native operation that maps them: sparse binding on Vulkan, tile mappings
		 * on D3D12, sparse mappings on Metal.
		 *
		 * The mappings are applied after every page mapping executed before, without waiting for any queue. Work submitted before may still be
		 * executing, and only uses pages whose memory the mappings neither take away nor replace.
		 *
		 * @param	mappings		Page ranges of virtual resources, each with the heap memory it maps to from now on, or none.
		 * @param	signalFence		Timeline fence and value to signal once the mappings are applied. Submissions that wait for it see the new
		 *							memory.
		 */
		virtual void QueueMapInternal(TArrayView<const GpuPageMapping> mappings, const GpuTimelineFenceAndValue& signalFence) = 0;

		/** Native operation of TryCommitImmediately(). The default implementation reports an error. Thread safe. */
		B3D_EXPORT virtual void MapImmediatelyInternal(TArrayView<const GpuPageMapping> mappings);

	private:
		/** When the mappings of a commit execute. */
		enum class MappingTiming
		{
			Queued, /**< On the submit thread, see QueueMap(). */
			Immediate /**< Before the commit returns, see MapImmediatelyInternal(). */
		};

		/** Batch the submit thread executed, and the value of its page mapping fence that the batch signals. */
		struct SubmittedBatch
		{
			SubmittedBatch(GpuPageMappingBatch&& batch, u64 fenceValue)
				: Batch(std::move(batch)), FenceValue(fenceValue)
			{ }

			GpuPageMappingBatch Batch;
			u64 FenceValue = 0;
		};

		/** Implements TryCommit(GpuPageTable&, const GpuPageRange&) and TryCommitImmediately(). */
		bool TryCommitFromPool(GpuPageTable& pageTable, const GpuPageRange& range, MappingTiming timing);

		/** Releases the pins of the resources of @p batch. Must be called with no lock held, since unpinning may destroy a resource. */
		static void Unpin(const GpuPageMappingBatch& batch);

		/** Appends @p mappings to the queued batch, and pins their resources and counts the mappings in them. Must be called with mMutex locked. */
		void AddToQueuedBatch(TArrayView<const GpuPageMapping> mappings, GpuPageTableFlags flags);

		GpuDevice& mDevice;
		const IGpuCompletionTracker& mFrameCompletionTracker;

		GpuPageMappingBatch mQueuedBatch;
		mutable Mutex mMutex;

		TArray<SubmittedBatch> mSubmittedBatches; /**< Oldest first. */
		Mutex mSubmittedBatchMutex; /**< Guards mSubmittedBatches. Locked after mMutex, since a batch can be submitted inline from Flush(). */

		TArray<GpuPageTable*> mTablesWithPendingRemovals;
		Mutex mTableMutex; /**< Guards mTablesWithPendingRemovals. Locked before any table, which is locked before mMutex. */
	};

	/** @} */
} // namespace b3d
