//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "GpuBackend/B3DGpuPageMappingQueue.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuPageTable.h"
#include "GpuBackend/B3DGpuSubmitThread.h"
#include "GpuBackend/B3DGpuTimelineFence.h"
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

void GpuPageMappingQueue::QueueAdds(TArrayView<const GpuPageMapping> mappings, GpuPageTableFlags flags)
{
	if(mappings.IsEmpty())
		return;

	Lock lock(mMutex);
	AddToQueuedBatch(mappings, flags);
}

void GpuPageMappingQueue::QueueRemovals(TArrayView<const GpuPageMapping> mappings, GpuPageTableFlags flags)
{
	if(mappings.IsEmpty())
		return;

	Lock lock(mMutex);

	AddToQueuedBatch(mappings, flags);
}

void GpuPageMappingQueue::AddToQueuedBatch(TArrayView<const GpuPageMapping> mappings, GpuPageTableFlags flags)
{
	for(const GpuPageMapping& mapping : mappings)
	{
		// The resource must exist until the batch executes, even if its owner destroys it right away
		mapping.Resource->NotifyPinned();
		mapping.Resource->NotifyPageMappingQueued(mapping);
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

void GpuPageMappingQueue::RegisterPendingRemovals(GpuPageTable& table)
{
	Lock lock(mTableMutex);
	if(!mTablesWithPendingRemovals.Contains(&table))
		mTablesWithPendingRemovals.Add(&table);
}

void GpuPageMappingQueue::UnregisterTable(GpuPageTable& table)
{
	Lock lock(mTableMutex);
	for(u32 tableIndex = 0; tableIndex < (u32)mTablesWithPendingRemovals.Size(); tableIndex++)
	{
		if(mTablesWithPendingRemovals[tableIndex] == &table)
		{
			mTablesWithPendingRemovals.Remove(tableIndex);
			return;
		}
	}
}

void GpuPageMappingQueue::QueueCompletedRemovals()
{
	// Held under the whole loop, so a table can't be destroyed while it releases its mappings
	Lock lock(mTableMutex);

	for(u32 tableIndex = 0; tableIndex < (u32)mTablesWithPendingRemovals.Size();)
	{
		if(mTablesWithPendingRemovals[tableIndex]->QueueCompletedRemovals(mFrameCompletionTracker))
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
		mapping.Resource->NotifyPageMappingDequeued(mapping);

	Lock lock(mSubmittedBatchMutex);
	B3D_ASSERT(mSubmittedBatches.Empty() || mSubmittedBatches.Back().FenceValue < signalFence.Value);
	mSubmittedBatches.Add(SubmittedBatch(std::move(batch), signalFence.Value));
}

void GpuPageMappingQueue::MapImmediately(TArrayView<const GpuPageMapping> mappings)
{
	if(mappings.IsEmpty())
		return;

	MapImmediatelyInternal(mappings);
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
		mapping.Resource->NotifyPageMappingDequeued(mapping);

	Unpin(queuedBatch);

	for(const SubmittedBatch& submittedBatch : submittedBatches)
		Unpin(submittedBatch.Batch);
}

void GpuPageMappingQueue::Unpin(const GpuPageMappingBatch& batch)
{
	for(const GpuPageMapping& mapping : batch.Mappings)
		mapping.Resource->NotifyUnpinned();
}
