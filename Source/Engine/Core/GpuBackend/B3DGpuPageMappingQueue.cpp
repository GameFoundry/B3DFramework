//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "GpuBackend/B3DGpuPageMappingQueue.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuDeviceCapabilities.h"
#include "GpuBackend/B3DGpuPageTable.h"
#include "GpuBackend/B3DGpuSubmitThread.h"
#include "GpuBackend/B3DGpuTimelineFence.h"
#include "GpuBackend/Allocators/B3DGpuPagePool.h"
#include "GpuBackend/Allocators/B3DGpuResource.h"

using namespace b3d;

GpuPageMappingQueue::GpuPageMappingQueue(GpuDevice& device, const IGpuCompletionTracker& frameCompletionTracker)
	: mDevice(device), mFrameCompletionTracker(frameCompletionTracker)
{ }

GpuPageMappingQueue::~GpuPageMappingQueue()
{
	B3D_ASSERT(mQueuedBatch.Mappings.Empty() && mSubmittedBatches.Empty() && "The backend must clear the page mapping queue before its resource manager.");

	B3D_ASSERT(mTablesWithPendingRemovals.Empty() && "Page tables must be destroyed before their device.");
}

bool GpuPageMappingQueue::TryCommit(GpuPageTable& pageTable, const GpuPageRange& range)
{
	return TryCommitFromPool(pageTable, range, MappingTiming::Queued);
}

bool GpuPageMappingQueue::TryCommitImmediately(GpuPageTable& pageTable, const GpuPageRange& range)
{
	return TryCommitFromPool(pageTable, range, MappingTiming::Immediate);
}

bool GpuPageMappingQueue::TryCommitFromPool(GpuPageTable& pageTable, const GpuPageRange& range, MappingTiming timing)
{
	if(timing == MappingTiming::Immediate && !mDevice.GetCapabilities().VirtualMemory.SupportsImmediateMapping)
		return false;

	if(!B3D_ENSURE_LOG(range.GetEndPageIndex() <= pageTable.mPageCount, "Cannot commit pages {0} to {1} of a page table with {2} pages.", range.FirstPageIndex,
		range.GetEndPageIndex(), pageTable.mPageCount))
	{
		return false;
	}

	if(range.PageCount == 0)
		return true;

	Lock tableLock(pageTable.mMutex);
	FrameAllocatorScope frameScope;

	// A queued removal may unmap the pages this maps, since the table treats them as unmapped once the removal is queued, and running first
	// would let it undo the mapping. Pages that get their old memory back may still wait for a queued add. Under the lock, since only this
	// queue mutates the table and queues mappings of the resource.
	if(timing == MappingTiming::Immediate && (pageTable.mResource.HasQueuedPageMappingAdds() || pageTable.mResource.HasQueuedPageMappingRemovals()))
		return false;

	FrameVector<GpuPageMapping> adds;
	if(!pageTable.TryCommitFromPoolLocked(range, adds))
		return false;

	// Executed or queued under the table lock, so a later change of the same pages is ordered after
	if(!adds.empty())
	{
		const TArrayView<const GpuPageMapping> addsView(adds.data(), adds.size());
		if(timing == MappingTiming::Immediate)
			MapImmediatelyInternal(addsView);
		else
		{
			Lock queueLock(mMutex);
			AddToQueuedBatch(addsView, pageTable.mFlags);
		}
	}

	return true;
}

bool GpuPageMappingQueue::TryCommit(GpuPageTable& pageTable, u32 firstPageIndex, const GpuPageAllocation& memory)
{
	const GpuPageRange range(firstPageIndex, memory.Pages.PageCount);
	if(!B3D_ENSURE_LOG(range.GetEndPageIndex() <= pageTable.mPageCount, "Cannot commit pages {0} to {1} of a page table with {2} pages.", range.FirstPageIndex,
		range.GetEndPageIndex(), pageTable.mPageCount))
	{
		return false;
	}

	if(!B3D_ENSURE_LOG(memory.Heap != nullptr, "Cannot commit memory without a heap. Use Decommit() to remove the memory of pages."))
		return false;

	if(range.PageCount == 0)
		return true;

	Lock tableLock(pageTable.mMutex);

	GpuPageMapping add;
	if(!pageTable.TryCommitExternalLocked(firstPageIndex, memory, add))
		return false;

	// Queued under the table lock, so a later change of the same pages is queued after
	Lock queueLock(mMutex);
	AddToQueuedBatch(TArrayView<const GpuPageMapping>(&add, 1), pageTable.mFlags);
	return true;
}

void GpuPageMappingQueue::Decommit(GpuPageTable& pageTable, const GpuPageRange& range)
{
	if(!B3D_ENSURE_LOG(range.GetEndPageIndex() <= pageTable.mPageCount, "Cannot decommit pages {0} to {1} of a page table with {2} pages.", range.FirstPageIndex,
		range.GetEndPageIndex(), pageTable.mPageCount))
	{
		return;
	}

	bool hasPendingRemovals = false;
	{
		Lock tableLock(pageTable.mMutex);
		hasPendingRemovals = pageTable.DecommitLocked(range, mDevice.GetFrameIndex());
	}

	// Without the table locked, since QueueCompletedRemovals() locks tables after mTableMutex
	if(hasPendingRemovals)
	{
		Lock lock(mTableMutex);
		if(!mTablesWithPendingRemovals.Contains(&pageTable))
			mTablesWithPendingRemovals.Add(&pageTable);
	}
}

void GpuPageMappingQueue::UnregisterTable(GpuPageTable& pageTable)
{
	Lock lock(mTableMutex);
	for(u32 tableIndex = 0; tableIndex < (u32)mTablesWithPendingRemovals.Size(); tableIndex++)
	{
		if(mTablesWithPendingRemovals[tableIndex] == &pageTable)
		{
			mTablesWithPendingRemovals.Remove(tableIndex);
			return;
		}
	}
}

void GpuPageMappingQueue::AddToQueuedBatch(TArrayView<const GpuPageMapping> mappings, GpuPageTableFlags flags)
{
	for(const GpuPageMapping& mapping : mappings)
	{
		// The resource must exist until the batch executes, even if its owner destroys it right away
		mapping.Resource->NotifyPinned();
		mapping.Resource->NotifyPageMappingQueued(mapping.Heap != nullptr);
		mQueuedBatch.Mappings.Add(mapping);
	}

	if(flags.IsSet(GpuPageTableFlag::Bindless))
		mQueuedBatch.ChangesBindlessResources = true;
}

void GpuPageMappingQueue::Flush()
{
	// Handed over under the lock, so batches reach the submit thread in the order they were queued
	Lock lock(mMutex);
	if(mQueuedBatch.Mappings.Empty())
		return;

	GpuPageMappingBatch batch = std::move(mQueuedBatch);
	mQueuedBatch = GpuPageMappingBatch();

	mDevice.GetSubmitThread().QueuePageMappings(std::move(batch));
}

bool GpuPageMappingQueue::HasQueuedMappings() const
{
	Lock lock(mMutex);
	return !mQueuedBatch.Mappings.Empty();
}

void GpuPageMappingQueue::QueueCompletedRemovals()
{
	FrameAllocatorScope frameScope;

	// Held over the whole loop, so a table can't be destroyed while its removals are taken, see UnregisterTable()
	Lock lock(mTableMutex);
	for(u32 tableIndex = 0; tableIndex < (u32)mTablesWithPendingRemovals.Size();)
	{
		GpuPageTable& table = *mTablesWithPendingRemovals[tableIndex];

		FrameVector<GpuPageMapping> removals;
		TInlineArray<GpuPageAllocation, 4> releasedMemory;
		bool hasPendingRemovals = false;
		{
			Lock tableLock(table.mMutex);
			hasPendingRemovals = table.TakeCompletedRemovalsLocked(mFrameCompletionTracker, removals, releasedMemory);

			// The removals are queued before the memory goes back to the pool, so whoever gets the memory next maps it after they execute
			if(!removals.empty())
			{
				Lock queueLock(mMutex);
				AddToQueuedBatch(TArrayView<const GpuPageMapping>(removals.data(), removals.size()), table.mFlags);
			}

			for(const GpuPageAllocation& allocation : releasedMemory)
				table.mPagePool.FreeAndReclaim(allocation);
		}

		if(hasPendingRemovals)
			tableIndex++;
		else
			mTablesWithPendingRemovals.Remove(tableIndex);
	}
}

void GpuPageMappingQueue::QueueMap(GpuPageMappingBatch&& batch, const GpuTimelineFenceAndValue& signalFence)
{
	QueueMapInternal(TArrayView<const GpuPageMapping>(batch.Mappings.Data(), batch.Mappings.Size()), signalFence);

	for(const GpuPageMapping& mapping : batch.Mappings)
		mapping.Resource->NotifyPageMappingsExecuted(signalFence.Value);

	// Doesn't lock mMutex, since the submit thread may run a batch inline, on a thread that holds it in Flush()
	for(const GpuPageMapping& mapping : batch.Mappings)
		mapping.Resource->NotifyPageMappingDequeued(mapping.Heap != nullptr);

	Lock lock(mSubmittedBatchMutex);
	B3D_ASSERT(mSubmittedBatches.Empty() || mSubmittedBatches.Back().FenceValue < signalFence.Value);
	mSubmittedBatches.Add(SubmittedBatch(std::move(batch), signalFence.Value));
}

void GpuPageMappingQueue::MapImmediatelyInternal(TArrayView<const GpuPageMapping> /*mappings*/)
{
	B3D_ENSURE_LOG(false, "The GPU device doesn't support immediate page mappings.");
}

void GpuPageMappingQueue::NotifyBatchesCompleted(u64 completedFenceValue)
{
	TArray<SubmittedBatch> completedBatches;
	{
		Lock lock(mSubmittedBatchMutex);

		u32 completedBatchCount = 0;
		while(completedBatchCount < (u32)mSubmittedBatches.Size() && mSubmittedBatches[completedBatchCount].FenceValue <= completedFenceValue)
		{
			completedBatches.Add(std::move(mSubmittedBatches[completedBatchCount]));
			completedBatchCount++;
		}

		mSubmittedBatches.Erase(mSubmittedBatches.Begin(), mSubmittedBatches.Begin() + completedBatchCount);
	}

	for(const SubmittedBatch& submittedBatch : completedBatches)
		Unpin(submittedBatch.Batch);
}

void GpuPageMappingQueue::Clear()
{
	GpuPageMappingBatch queuedBatch;
	{
		Lock lock(mMutex);
		queuedBatch = std::move(mQueuedBatch);
		mQueuedBatch = GpuPageMappingBatch();
	}

	TArray<SubmittedBatch> submittedBatches;
	{
		Lock lock(mSubmittedBatchMutex);
		submittedBatches = std::move(mSubmittedBatches);
		mSubmittedBatches = TArray<SubmittedBatch>();
	}

	for(const GpuPageMapping& mapping : queuedBatch.Mappings)
		mapping.Resource->NotifyPageMappingDequeued(mapping.Heap != nullptr);

	Unpin(queuedBatch);

	for(const SubmittedBatch& submittedBatch : submittedBatches)
		Unpin(submittedBatch.Batch);
}

void GpuPageMappingQueue::Unpin(const GpuPageMappingBatch& batch)
{
	for(const GpuPageMapping& mapping : batch.Mappings)
		mapping.Resource->NotifyUnpinned();
}
