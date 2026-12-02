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
		TArray<GpuPageMapping> Mappings; /**< In the order they were made. Each resource is pinned until the GPU finishes the batch. */
		bool ChangesBindlessResources = false; /**< True if a mapping changes a resource with a bindless slot. */
	};

	/**
	 * Page mappings of one device's virtual buffers and textures that haven't executed yet. Adds, which map memory to unmapped pages, are
	 * queued immediately. Removals, which unmap pages, stay pending in their GpuPageTable until the frame they were made in completes, since
	 * earlier work may still use the old memory, and are queued then. Flush() hands the queued mappings to the submit thread as one batch,
	 * which executes before the next command, so every command buffer submitted after a mapping was queued sees it. Batches the submit thread
	 * submitted are kept, with their resources pinned, until the GPU finishes them.
	 *
	 * Backends implement the native operations that execute the mappings, see QueueMapInternal() and MapImmediatelyInternal().
	 *
	 * @note	Thread safe, except for QueueMap() and NotifyBatchesCompleted(), which only the submit thread calls. State of the backend
	 *			implementation is only accessed by the submit thread, unless noted otherwise.
	 */
	class B3D_EXPORT GpuPageMappingQueue
	{
	public:
		virtual ~GpuPageMappingQueue();

		/** Queues mappings that map memory to unmapped pages. They execute after every mapping queued before them. */
		void QueueAdds(TArrayView<const GpuPageMapping> mappings, GpuPageTableFlags flags);

		/** Queues mappings that unmap pages. They execute after every mapping queued before them. */
		void QueueRemovals(TArrayView<const GpuPageMapping> mappings, GpuPageTableFlags flags);

		/** Hands the queued mappings to the submit thread, which executes them before any command posted after this call. */
		void Flush();

		/** Returns true if mappings are queued and not yet handed to the submit thread. */
		bool HasQueuedMappings() const;

		/**
		 * Registers @p table, which has pending removals, so that QueueCompletedRemovals() queues them once their frame completes. Does
		 * nothing if it is registered already.
		 */
		void RegisterPendingRemovals(GpuPageTable& table);

		/** Unregisters @p table, registered by RegisterPendingRemovals(). Does nothing if it is not registered. */
		void UnregisterTable(GpuPageTable& table);

		/**
		 * Queues the pending removals of every registered table whose frame has completed, see GpuPageTable::QueueCompletedRemovals(). Tables
		 * left without pending removals are unregistered.
		 */
		void QueueCompletedRemovals();

		/**
		 * Queues the mappings of @p batch, which Flush() handed to the submit thread, on the GPU. They apply after every mapping queued on the
		 * GPU before them, and no longer count as queued by HasQueuedMappings(). The queue keeps the batch, and its resources pinned, until
		 * NotifyBatchesCompleted() reports the value of @p signalFence complete.
		 *
		 * @param	batch			Batch to map.
		 * @param	signalFence		Submit thread's page mapping fence, and the value the batch signals once its mappings apply. The value
		 *							increases with every batch.
		 */
		void QueueMap(GpuPageMappingBatch&& batch, const GpuTimelineFenceAndValue& signalFence);

		/**
		 * Maps memory to unmapped pages of virtual buffers and textures immediately: the memory is mapped once this method returns. The
		 * mappings aren't ordered against submitted GPU work, unlike QueueMap(). Every mapping must have memory. Only supported on devices with
		 * GpuVirtualMemoryCapabilities::SupportsImmediateMapping. Thread safe.
		 */
		void MapImmediately(TArrayView<const GpuPageMapping> mappings);

		/** Releases the pins of the executed batches whose fence value is @p completedFenceValue or less, see QueueMap(). */
		void NotifyBatchesCompleted(u64 completedFenceValue);

		/** Drops the queued and executed batches and releases their pins. The GPU must be idle. */
		void Clear();

	protected:
		/** @p frameCompletionTracker decides when pending removals are queued. Its marker is the device's frame index. */
		GpuPageMappingQueue(GpuDevice& device, const IGpuCompletionTracker& frameCompletionTracker);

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

		/** Native operation of MapImmediately(). The default implementation reports an error. Thread safe. */
		virtual void MapImmediatelyInternal(TArrayView<const GpuPageMapping> mappings);

	private:
		/** Batch the submit thread executed, and the value of its page mapping fence that the batch signals. */
		struct SubmittedBatch
		{
			SubmittedBatch(GpuPageMappingBatch&& batch, u64 fenceValue)
				: Batch(std::move(batch)), FenceValue(fenceValue)
			{ }

			GpuPageMappingBatch Batch;
			u64 FenceValue = 0;
		};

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
