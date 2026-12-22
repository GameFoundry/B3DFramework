//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "GpuBackend/B3DGpuMemoryDefragmenter.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/B3DGpuTransferQueue.h"
#include "GpuBackend/B3DGpuCommandBuffer.h"
#include "GpuBackend/Allocators/B3DGpuResource.h"
#include "Image/B3DTexture.h"
#include "CoreObject/B3DRenderThread.h"

namespace b3d
{
	TConfigVariable<bool> gGpuDefragmentation("gpu.Defragmentation",
		"Moves textures and buffers in GPU memory, so that free memory coalesces and heaps empty out.", false);
	TConfigVariable<u32> gGpuDefragmentationBytesPerFrame("gpu.DefragmentationBytesPerFrame",
		"Maximum number of bytes gpu.Defragmentation moves per frame. 0 for no limit.", 16 * 1024 * 1024);
	TConfigVariable<u32> gGpuDefragmentationMovesPerFrame("gpu.DefragmentationMovesPerFrame",
		"Maximum number of textures and buffers gpu.Defragmentation moves per frame. 0 for no limit.", 64);
} // namespace b3d

using namespace b3d;
using namespace b3d::render;

namespace
{
	template<class ProxyType>
	bool CanRelocate(const ProxyType& owner, GpuDefragmentationStatistics& statistics)
	{
		if(!owner.IsInitialized() || owner.HasFixedLocation() || owner.GetFrameGraphResourceIndex() != ~0u)
			return false;

		if(owner.IsRelocationLocked())
		{
			statistics.LastPassLockedCount++;
			return false;
		}

		const IGpuResource* resource = owner.GetGpuResource();
		if(resource == nullptr)
			return false;

		// Planning holds the allocator lock. Native resources release their lifetime lock before freeing memory.
		if(resource->HasUnsubmittedReferences())
		{
			statistics.LastPassUnsubmittedCount++;
			return false;
		}

		return true;
	}

	bool CanRelocate(GpuAllocationOwner owner, GpuDefragmentationStatistics& statistics)
	{
		if(const render::Texture* texture = owner.GetTexture())
		{
			const TextureProperties& properties = texture->GetProperties();
			const TextureUsageFlags excludedUsage = TextureUsageFlag::StoreOnCPUWithGPUAccess | TextureUsageFlag::RenderTarget | TextureUsageFlag::DepthStencil;
			return properties.SampleCount <= 1 && !properties.Usage.IsSetAny(excludedUsage) && CanRelocate(*texture, statistics);
		}

		const render::GpuBuffer& buffer = *owner.GetBuffer();
		const GpuBufferInformation& information = buffer.GetInformation();
		const bool isStaging = information.Type == GpuBufferType::StagingRead || information.Type == GpuBufferType::StagingWrite;

		return information.Memory == GpuBufferMemory::Device && !isStaging && CanRelocate(buffer, statistics);
	}

	/** Move of a texture or a buffer into the memory of a target created there. */
	struct Relocation
	{
		TShared<render::Texture> SourceTexture;
		TShared<render::Texture> TargetTexture; /**< Texture created at the destination of the move, which receives the copy. */
		TShared<render::GpuBuffer> SourceBuffer;
		TShared<render::GpuBuffer> TargetBuffer; /**< Buffer created at the destination of the move, which receives the copy. */
		u64 Size = 0;
	};
}

/** Original buffer, its replacement and the version that the copy must still match at frame end. */
struct GpuMemoryDefragmenter::BufferCopy
{
	TShared<render::GpuBuffer> Source;
	TShared<render::GpuBuffer> Target;
	GpuTransferQueue::RelocationVersion Version;
	u64 Size = 0;
};

GpuMemoryDefragmenter::GpuMemoryDefragmenter(GpuDevice& device)
	: mDevice(device)
{ }

GpuMemoryDefragmenter::~GpuMemoryDefragmenter() = default;

void GpuMemoryDefragmenter::PlanMoves(Pass pass)
{
	mMoves.Clear();

	const u64 maximumByteCount = gGpuDefragmentationBytesPerFrame;
	const u32 maximumMoveCount = gGpuDefragmentationMovesPerFrame;

	const u32 pendingCount = mStatistics.PendingBufferCount;
	u64 plannedByteCount = mStatistics.PendingBufferByteCount;
	if((maximumByteCount && plannedByteCount >= maximumByteCount) || (maximumMoveCount && pendingCount >= maximumMoveCount))
		return;

	TArray<IGpuAllocator*> allocators;
	mDevice.GetMemoryManager().GetPersistentAllocators(allocators);
	if(allocators.Empty())
		return;

	const bool hasDeferredMoves = !mDeferredMoves.empty();
	const auto fnCanRelocate = [this, pass, hasDeferredMoves](GpuAllocationOwner owner)
	{
		const render::GpuBuffer* buffer = owner.GetBuffer();
		const bool useTransferQueue = buffer && !buffer->GetInformation().Flags.IsSet(GpuBufferFlag::GpuWrite);
		if(pass == Pass::TransferQueue && !useTransferQueue)
			return false;

		if(pass == Pass::TransferQueue && hasDeferredMoves && mDeferredMoves.count(buffer))
			return false;

		if(pass == Pass::GraphicsQueue && useTransferQueue)
			return false;

		if(!CanRelocate(owner, mStatistics))
			return false;

		return pass != Pass::TransferQueue || !buffer->GetGpuResource()->HasQueuedTransfers();
	};

	// Rotate once per frame. The graphics pass uses the budget left by the transfer pass.
	const u32 allocatorCount = (u32)allocators.Size();
	for(u32 allocatorOffset = 0; allocatorOffset < allocatorCount; allocatorOffset++)
	{
		IGpuAllocator& allocator = *allocators[(mFirstAllocatorIndex + allocatorOffset) % allocatorCount];
		if(!allocator.SupportsDefragmentation())
			continue;

		GpuDefragmentationBudget budget;
		budget.MaximumByteCount = maximumByteCount != 0 ? maximumByteCount - plannedByteCount : 0;
		budget.MaximumMoveCount = maximumMoveCount != 0 ? maximumMoveCount - pendingCount - (u32)mMoves.Size() : 0;

		const u32 firstMoveIndex = (u32)mMoves.Size();

		// TODO - Optimize this. It's called twice per frame unnecessarily and it's likely too expensive even when called once
		allocator.PlanDefragmentation(budget, fnCanRelocate, mMoves);

		for(u32 moveIndex = firstMoveIndex; moveIndex < (u32)mMoves.Size(); moveIndex++)
			plannedByteCount += mMoves[moveIndex].Source.Size;

		const bool isByteBudgetUsed = maximumByteCount != 0 && plannedByteCount >= maximumByteCount;
		const bool isMoveBudgetUsed = maximumMoveCount != 0 && pendingCount + (u32)mMoves.Size() >= maximumMoveCount;
		if(isByteBudgetUsed || isMoveBudgetUsed)
			break;
	}

	if(pass != Pass::GraphicsQueue)
		mFirstAllocatorIndex = (mFirstAllocatorIndex + 1) % allocatorCount;
}

void GpuMemoryDefragmenter::BeginFrame()
{
	ASSERT_IF_NOT_RENDER_THREAD

	// Drop destroyed buffers before planning so a new buffer at the same address never inherits the delay.
	if(!mDeferredMoves.empty())
	{
		const u64 frameIndex = mDevice.GetFrameIndex();
		for(auto iter = mDeferredMoves.begin(); iter != mDeferredMoves.end();)
		{
			if(iter->second.RetryFrame <= frameIndex || iter->second.Source.expired())
				iter = mDeferredMoves.erase(iter);
			else
				++iter;
		}
	}

	if(!gGpuDefragmentation || !mDevice.GetQueueCount(GQT_TRANSFER))
		return;

	mFrameEndPass = Pass::GraphicsQueue;
	mStatistics.LastPassLockedCount = 0;
	mStatistics.LastPassUnsubmittedCount = 0;
	mStatistics.LastPassCancelledCount = 0;

	// Keep at most one batch in flight. Submitting a command buffer also submits every queued bindless transfer,
	// so don't start a batch while there are any.
	GpuTransferQueue& transferQueue = mDevice.GetTransferQueue();
	if(!mPendingBufferCopies.Empty() || transferQueue.HasBindlessTransfers())
		return;

	PlanMoves(Pass::TransferQueue);
	if(mMoves.Empty())
		return;

	if(!mCopyPool)
	{
		mCopyPool = mDevice.CreateGpuCommandBufferPool(GpuCommandBufferPoolCreateInformation::CreateForThisThread(GQT_TRANSFER));
		mCopyCompletion.Fence = mDevice.CreateTimelineFence();
	}

	mCopyCompletion.Value++;

	for(GpuAllocationMove& move : mMoves)
	{
		render::GpuBuffer& buffer = *move.Owner.GetBuffer();
		GpuBufferCreateInformation createInformation(buffer.GetInformation());
		createInformation.Flags.Unset(GpuBufferFlag::Bindless);

		BufferCopy copy;
		copy.Source = std::static_pointer_cast<render::GpuBuffer>(buffer.GetShared());
		copy.Target = mDevice.CreateGpuBuffer(createInformation, move.Destination);
		if(!copy.Target)
		{
			move.Destination.Allocator->Free(move.Destination);
			mStatistics.LastPassCancelledCount++;
			continue;
		}

		if(!transferQueue.TryBeginRelocation(buffer, mCopyCompletion, copy.Version))
		{
			mStatistics.LastPassCancelledCount++;
			continue;
		}

		copy.Size = move.Source.Size;
		mStatistics.PendingBufferByteCount += copy.Size;
		mPendingBufferCopies.Add(std::move(copy));
	}

	if(mPendingBufferCopies.Empty())
	{
		// Keep the last submitted value for shutdown if all candidates were rejected.
		mCopyCompletion.Value--;
		return;
	}

	mStatistics.PendingBufferCount = (u32)mPendingBufferCopies.Size();

	GpuSubmissionInformation submissionInformation;
	submissionInformation.CommandBuffer = mCopyPool->FindOrCreate(GpuCommandBufferCreateInformation::Create("Buffer defragmentation"));
	submissionInformation.SyncMask = GpuQueueMask::kNone;
	submissionInformation.SignalFences.Add(mCopyCompletion);

	// The tracker orders the source read after earlier writes on other queues. Transfer barriers chain copies on this queue.
	const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
	const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);
	TInlineArray<GpuBufferResourceBarrier, 16> barriers;
	barriers.Reserve((u32)mPendingBufferCopies.Size() * 2);

	for(const BufferCopy& copy : mPendingBufferCopies)
	{
		IGpuBufferResource& source = *copy.Source->GetGpuResource()->AsBuffer();
		IGpuBufferResource& target = *copy.Target->GetGpuResource()->AsBuffer();

		barriers.Add(GpuBufferResourceBarrier(source, transferWrite, transferRead));
		barriers.Add(GpuBufferResourceBarrier(target, GpuAccessState(), transferWrite));
	}

	submissionInformation.CommandBuffer->IssueBarriers(GpuResourceBarriers(TArrayView<const GpuBufferResourceBarrier>(barriers.Data(), (u32)barriers.Size())));
	barriers.Clear();

	for(const BufferCopy& copy : mPendingBufferCopies)
	{
		IGpuBufferResource& source = *copy.Source->GetGpuResource()->AsBuffer();
		IGpuBufferResource& target = *copy.Target->GetGpuResource()->AsBuffer();
		const GpuBufferCopyRange range(0, 0, copy.Source->GetTotalSize());

		submissionInformation.CommandBuffer->CopyBufferToBuffer(source, target, TArrayView<const GpuBufferCopyRange>(&range, 1));
		barriers.Add(GpuBufferResourceBarrier(target, transferWrite, transferRead));
	}

	submissionInformation.CommandBuffer->IssueBarriers(GpuResourceBarriers(TArrayView<const GpuBufferResourceBarrier>(barriers.Data(), (u32)barriers.Size())));
	mDevice.GetQueue(GQT_TRANSFER, 0)->SubmitCommandBuffer(submissionInformation);
}

void GpuMemoryDefragmenter::EndFrame()
{
	ASSERT_IF_NOT_RENDER_THREAD

	const Pass pass = std::exchange(mFrameEndPass, Pass::AllResources);
	mStatistics.LastPassMoveCount = 0;
	mStatistics.LastPassMovedByteCount = 0;
	if(pass == Pass::AllResources)
	{
		mStatistics.LastPassLockedCount = 0;
		mStatistics.LastPassUnsubmittedCount = 0;
		mStatistics.LastPassCancelledCount = 0;
	}

	const bool hasPendingCopies = !mPendingBufferCopies.Empty();
	if(!gGpuDefragmentation && !hasPendingCopies)
		return;

	// Charge pending copies to this frame's budget even when they finish now.
	if(gGpuDefragmentation)
		PlanMoves(hasPendingCopies ? Pass::GraphicsQueue : pass);
	else
		mMoves.Clear();

	GpuTransferQueue& transferQueue = mDevice.GetTransferQueue();

	// Apply completed background moves at the frame boundary. Leave unfinished copies for the next frame.
	if(hasPendingCopies && mCopyCompletion.Fence->IsSignaled(mCopyCompletion.Value))
	{
		for(const BufferCopy& copy : mPendingBufferCopies)
		{
			if(!transferQueue.TryRelocate(*copy.Source, *copy.Target, copy.Version))
			{
				static constexpr u32 kRetryDelayFrames = 8;

				DeferredMove& deferredMove = mDeferredMoves[copy.Source.get()];
				deferredMove.Source = copy.Source;
				deferredMove.RetryFrame = mDevice.GetFrameIndex() + kRetryDelayFrames;

				mStatistics.LastPassCancelledCount++;
				continue;
			}

			mStatistics.LastPassMoveCount++;
			mStatistics.LastPassMovedByteCount += copy.Size;
		}

		mPendingBufferCopies.Clear();
		mStatistics.PendingBufferCount = 0;
		mStatistics.PendingBufferByteCount = 0;
	}

	TArray<Relocation> relocations;
	for(GpuAllocationMove& move : mMoves)
	{
		Relocation relocation;
		relocation.Size = move.Source.Size;

		if(render::Texture* texture = move.Owner.GetTexture())
		{
			TextureCreateInformation createInformation(texture->GetProperties());
			createInformation.Name = texture->GetName();
			createInformation.Usage.Unset(TextureUsageFlag::Bindless);

			relocation.SourceTexture = std::static_pointer_cast<render::Texture>(texture->GetShared());
			relocation.TargetTexture = mDevice.CreateTexture(createInformation, move.Destination);
		}
		else
		{
			render::GpuBuffer* buffer = move.Owner.GetBuffer();
			GpuBufferCreateInformation createInformation(buffer->GetInformation());
			createInformation.Flags.Unset(GpuBufferFlag::Bindless);

			relocation.SourceBuffer = std::static_pointer_cast<render::GpuBuffer>(buffer->GetShared());
			relocation.TargetBuffer = mDevice.CreateGpuBuffer(createInformation, move.Destination);
		}

		if(relocation.TargetTexture == nullptr && relocation.TargetBuffer == nullptr)
		{
			mStatistics.LastPassCancelledCount++;
			move.Destination.Allocator->Free(move.Destination);
			continue;
		}

		relocations.Add(relocation);
	}

	// The transfer queue copies each owner's contents into its new native resource after the transfers queued to it, and the targets keep the
	// old native resources until then
	for(const Relocation& relocation : relocations)
	{
		const bool moved = relocation.SourceTexture != nullptr
			? transferQueue.TryQueueRelocation(relocation.SourceTexture, relocation.TargetTexture)
			: transferQueue.TryQueueRelocation(relocation.SourceBuffer, relocation.TargetBuffer);

		// The unused target still owns the destination allocation.
		if(!moved)
		{
			mStatistics.LastPassCancelledCount++;
			continue;
		}

		mStatistics.LastPassMoveCount++;
		mStatistics.LastPassMovedByteCount += relocation.Size;
	}

	mStatistics.MoveCount += mStatistics.LastPassMoveCount;
	mStatistics.MovedByteCount += mStatistics.LastPassMovedByteCount;
}

void GpuMemoryDefragmenter::ShutDown()
{
	ASSERT_IF_NOT_RENDER_THREAD

	// The GPU may have signalled the fence before the submit thread retired the command buffer.
	if(mCopyCompletion.Value != 0)
		mDevice.GetQueue(GQT_TRANSFER, 0)->WaitUntilFence(mCopyCompletion.Fence, mCopyCompletion.Value);

	if(!mPendingBufferCopies.Empty())
	{
		Lock lock = mDevice.AcquireRelocationMutex();
		for(const BufferCopy& copy : mPendingBufferCopies)
			copy.Source->NotifyDefragmentationFinished();
	}

	mPendingBufferCopies.Clear();
	mDeferredMoves.clear();
	mCopyCompletion = GpuTimelineFenceAndValue();
	mCopyPool = nullptr;
}
