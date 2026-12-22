//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "GpuBackend/B3DGpuMemoryDefragmenter.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuDeviceCapabilities.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/B3DGpuTransferQueue.h"
#include "GpuBackend/B3DGpuCommandBuffer.h"
#include "GpuBackend/Allocators/B3DGpuResource.h"
#include "Image/B3DPixelUtility.h"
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
}

/** Move of a texture or a buffer into the memory of a target created there. */
struct GpuMemoryDefragmenter::Relocation
{
	TShared<render::Texture> SourceTexture;
	TShared<render::Texture> TargetTexture; /**< Texture created at the destination of the move, which receives the copy. */
	TShared<render::GpuBuffer> SourceBuffer;
	TShared<render::GpuBuffer> TargetBuffer; /**< Buffer created at the destination of the move, which receives the copy. */
	u64 Size = 0;
	GpuTransferQueue::RelocationVersion Version; /**< Version of the source when its background copy started. The move is cancelled if the source has another version at frame end. Unused by frame-end moves. */
};

GpuMemoryDefragmenter::GpuMemoryDefragmenter(GpuDevice& device)
	: mDevice(device)
{ }

GpuMemoryDefragmenter::~GpuMemoryDefragmenter() = default;

GpuQueueType GpuMemoryDefragmenter::GetCopyQueueType() const
{
	if(mDevice.GetQueueCount(GQT_TRANSFER) != 0)
		return GQT_TRANSFER;

	return mDevice.GetQueueCount(GQT_COMPUTE) != 0 ? GQT_COMPUTE : GQT_GRAPHICS;
}

void GpuMemoryDefragmenter::PlanMoves(Pass pass)
{
	mMoves.Clear();

	const u64 maximumByteCount = gGpuDefragmentationBytesPerFrame;
	const u32 maximumMoveCount = gGpuDefragmentationMovesPerFrame;

	const u32 pendingCount = mStatistics.PendingMoveCount;
	u64 plannedByteCount = mStatistics.PendingMoveByteCount;
	if((maximumByteCount && plannedByteCount >= maximumByteCount) || (maximumMoveCount && pendingCount >= maximumMoveCount))
		return;

	TArray<IGpuAllocator*> allocators;
	mDevice.GetMemoryManager().GetPersistentAllocators(allocators);
	if(allocators.Empty())
		return;

	const bool supportsBackgroundTextureMoves = mDevice.GetCapabilities().HasCapability(RSC_CONCURRENT_SAMPLED_TEXTURE_COPIES);
	const bool hasDeferredMoves = !mDeferredMoves.empty();
	const auto fnCanRelocate = [this, pass, supportsBackgroundTextureMoves, hasDeferredMoves](GpuAllocationOwner owner)
	{
		const render::RenderProxy* proxy = nullptr;
		const IGpuResource* resource = nullptr;
		bool movesInBackground = false;
		if(const render::Texture* texture = owner.GetTexture())
		{
			proxy = texture;
			resource = texture->GetGpuResource();

			// Transfer queues can't copy depth formats on every backend. A texture that was never written may still need a layout transition, which
			// other queues wouldn't wait for. Both move at frame end instead.
			const TextureProperties& properties = texture->GetProperties();
			movesInBackground = supportsBackgroundTextureMoves && GpuBackendUtility::IsSampleableOnly(properties.Usage) && !PixelUtility::IsDepth(properties.Format) && resource != nullptr && resource->GetWriteVersion() != 0;
		}
		else
		{
			const render::GpuBuffer* buffer = owner.GetBuffer();
			proxy = buffer;
			resource = buffer->GetGpuResource();
			movesInBackground = !buffer->GetInformation().Flags.IsSet(GpuBufferFlag::GpuWrite);
		}

		if(pass == Pass::Background && !movesInBackground)
			return false;

		if(pass == Pass::Background && hasDeferredMoves && mDeferredMoves.count(proxy))
			return false;

		if(pass == Pass::FrameEnd && movesInBackground)
			return false;

		if(!CanRelocate(owner, mStatistics))
			return false;

		return pass != Pass::Background || !resource->HasQueuedTransfers();
	};

	// Rotate once per frame. The frame-end pass uses the budget left by the background pass.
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

	if(pass != Pass::FrameEnd)
		mFirstAllocatorIndex = (mFirstAllocatorIndex + 1) % allocatorCount;
}

bool GpuMemoryDefragmenter::TryCreateRelocation(GpuAllocationMove& move, Relocation& outRelocation)
{
	outRelocation.Size = move.Source.Size;

	if(render::Texture* texture = move.Owner.GetTexture())
	{
		TextureCreateInformation createInformation(texture->GetProperties());
		createInformation.Name = texture->GetName();
		createInformation.Usage.Unset(TextureUsageFlag::Bindless);

		outRelocation.SourceTexture = std::static_pointer_cast<render::Texture>(texture->GetShared());
		outRelocation.TargetTexture = mDevice.CreateTexture(createInformation, move.Destination);
	}
	else
	{
		render::GpuBuffer* buffer = move.Owner.GetBuffer();
		GpuBufferCreateInformation createInformation(buffer->GetInformation());
		createInformation.Flags.Unset(GpuBufferFlag::Bindless);

		outRelocation.SourceBuffer = std::static_pointer_cast<render::GpuBuffer>(buffer->GetShared());
		outRelocation.TargetBuffer = mDevice.CreateGpuBuffer(createInformation, move.Destination);
	}

	if(outRelocation.TargetTexture == nullptr && outRelocation.TargetBuffer == nullptr)
	{
		mStatistics.LastPassCancelledCount++;
		move.Destination.Allocator->Free(move.Destination);
		return false;
	}

	return true;
}

void GpuMemoryDefragmenter::BeginFrame()
{
	ASSERT_IF_NOT_RENDER_THREAD

	// Drop destroyed resources before planning so a new one at the same address never inherits the delay.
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

	const GpuQueueType copyQueueType = GetCopyQueueType();
	if(!gGpuDefragmentation || copyQueueType == GQT_GRAPHICS)
		return;

	mFrameEndPass = Pass::FrameEnd;
	mStatistics.LastPassLockedCount = 0;
	mStatistics.LastPassUnsubmittedCount = 0;
	mStatistics.LastPassCancelledCount = 0;

	// Keep at most one batch in flight. Submitting a command buffer also submits every queued bindless transfer,
	// so don't start a batch while there are any.
	GpuTransferQueue& transferQueue = mDevice.GetTransferQueue();
	if(!mPendingRelocations.Empty() || transferQueue.HasBindlessTransfers())
		return;

	PlanMoves(Pass::Background);
	if(mMoves.Empty())
		return;

	if(!mCopyPool)
	{
		mCopyPool = mDevice.CreateGpuCommandBufferPool(GpuCommandBufferPoolCreateInformation::CreateForThisThread(copyQueueType));
		mCopyCompletion.Fence = mDevice.CreateTimelineFence();
	}

	mCopyCompletion.Value++;

	for(GpuAllocationMove& move : mMoves)
	{
		Relocation relocation;
		if(!TryCreateRelocation(move, relocation))
			continue;

		bool isStarted;
		if(relocation.SourceTexture != nullptr)
			isStarted = transferQueue.TryBeginRelocation(*relocation.SourceTexture, relocation.Version);
		else
			isStarted = transferQueue.TryBeginRelocation(*relocation.SourceBuffer, mCopyCompletion, relocation.Version);

		if(!isStarted)
		{
			mStatistics.LastPassCancelledCount++;
			continue;
		}

		mStatistics.PendingMoveByteCount += relocation.Size;
		mPendingRelocations.Add(std::move(relocation));
	}

	if(mPendingRelocations.Empty())
	{
		// Keep the last submitted value for shutdown if all candidates were rejected.
		mCopyCompletion.Value--;
		return;
	}

	mStatistics.PendingMoveCount = (u32)mPendingRelocations.Size();

	GpuSubmissionInformation submissionInformation;
	submissionInformation.CommandBuffer = mCopyPool->FindOrCreate(GpuCommandBufferCreateInformation::Create("Background defragmentation"));
	submissionInformation.SyncMask = GpuQueueMask::kNone;
	submissionInformation.SignalFences.Add(mCopyCompletion);

	// The tracker orders the source read after earlier writes on other queues. Transfer barriers chain copies on this queue.
	// Source textures keep their resting layout, since other queues may be sampling them. The barriers don't cover the shader stages of a
	// compute queue: nothing uses a target before a later frame, whose first submission on each queue waits for all work of the earlier frames.
	const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
	const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);
	const GpuAccessState textureTransferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write, GpuImageLayout::TransferDestination);
	const GpuAccessState restingTextureTransferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read, GpuImageLayout::ShaderReadOnly);
	const GpuAccessState restingTextureTransferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write, GpuImageLayout::ShaderReadOnly);
	const GpuTextureSubresourceRange allSubresources = GpuTextureSubresourceRange::AllSubresources();

	TInlineArray<GpuBufferResourceBarrier, 16> bufferBarriers;
	TInlineArray<GpuImageResourceBarrier, 16> imageBarriers;

	for(const Relocation& relocation : mPendingRelocations)
	{
		if(relocation.SourceTexture != nullptr)
		{
			IGpuImageResource& source = *relocation.SourceTexture->GetGpuResource()->AsImage();
			IGpuImageResource& target = *relocation.TargetTexture->GetGpuResource()->AsImage();

			// The source stage orders the discard after the transition that brings the new native texture to rest
			imageBarriers.Add(GpuImageResourceBarrier(source, restingTextureTransferWrite, restingTextureTransferRead, allSubresources));
			imageBarriers.Add(GpuImageResourceBarrier(target, transferRead, textureTransferWrite, allSubresources));
		}
		else
		{
			IGpuBufferResource& source = *relocation.SourceBuffer->GetGpuResource()->AsBuffer();
			IGpuBufferResource& target = *relocation.TargetBuffer->GetGpuResource()->AsBuffer();

			bufferBarriers.Add(GpuBufferResourceBarrier(source, transferWrite, transferRead));
			bufferBarriers.Add(GpuBufferResourceBarrier(target, GpuAccessState(), transferWrite));
		}
	}

	submissionInformation.CommandBuffer->IssueBarriers(GpuResourceBarriers(bufferBarriers, imageBarriers));
	bufferBarriers.Clear();
	imageBarriers.Clear();

	for(const Relocation& relocation : mPendingRelocations)
	{
		if(relocation.SourceTexture != nullptr)
		{
			const GpuTransferQueue::TransferResourceInformation targetInformation = GpuTransferQueue::GetTransferResourceInformation(*relocation.TargetTexture, copyQueueType);

			GpuTransferQueue::RecordRelocationCopy(*submissionInformation.CommandBuffer, *relocation.SourceTexture->GetGpuResource(), targetInformation);
			imageBarriers.Add(GpuImageResourceBarrier(*targetInformation.Resource->AsImage(), textureTransferWrite, restingTextureTransferRead, allSubresources));
		}
		else
		{
			const GpuTransferQueue::TransferResourceInformation targetInformation = GpuTransferQueue::GetTransferResourceInformation(*relocation.TargetBuffer, copyQueueType);

			GpuTransferQueue::RecordRelocationCopy(*submissionInformation.CommandBuffer, *relocation.SourceBuffer->GetGpuResource(), targetInformation);
			bufferBarriers.Add(GpuBufferResourceBarrier(*targetInformation.Resource->AsBuffer(), transferWrite, transferRead));
		}
	}

	submissionInformation.CommandBuffer->IssueBarriers(GpuResourceBarriers(bufferBarriers, imageBarriers));

	mDevice.GetQueue(copyQueueType, 0)->SubmitCommandBuffer(submissionInformation);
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

	const bool hasPendingRelocations = !mPendingRelocations.Empty();
	if(!gGpuDefragmentation && !hasPendingRelocations)
		return;

	// Charge pending moves to this frame's budget even when their copies finish now.
	if(gGpuDefragmentation)
		PlanMoves(hasPendingRelocations ? Pass::FrameEnd : pass);
	else
		mMoves.Clear();

	GpuTransferQueue& transferQueue = mDevice.GetTransferQueue();

	// Apply completed background moves at the frame boundary. Leave unfinished copies for the next frame.
	if(hasPendingRelocations && mCopyCompletion.Fence->IsSignaled(mCopyCompletion.Value))
	{
		for(const Relocation& relocation : mPendingRelocations)
		{
			bool isMoved;
			if(relocation.SourceTexture != nullptr)
				isMoved = transferQueue.TryRelocate(*relocation.SourceTexture, *relocation.TargetTexture, relocation.Version);
			else
				isMoved = transferQueue.TryRelocate(*relocation.SourceBuffer, *relocation.TargetBuffer, relocation.Version);

			if(!isMoved)
			{
				static constexpr u32 kRetryDelayFrames = 8;

				TShared<render::RenderProxy> source = relocation.SourceBuffer;
				if(relocation.SourceTexture != nullptr)
					source = relocation.SourceTexture;

				DeferredMove& deferredMove = mDeferredMoves[source.get()];
				deferredMove.Source = source;
				deferredMove.RetryFrame = mDevice.GetFrameIndex() + kRetryDelayFrames;

				mStatistics.LastPassCancelledCount++;
				continue;
			}

			mStatistics.LastPassMoveCount++;
			mStatistics.LastPassMovedByteCount += relocation.Size;
		}

		mPendingRelocations.Clear();
		mStatistics.PendingMoveCount = 0;
		mStatistics.PendingMoveByteCount = 0;
	}

	TArray<Relocation> relocations;
	for(GpuAllocationMove& move : mMoves)
	{
		Relocation relocation;
		if(TryCreateRelocation(move, relocation))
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
		mDevice.GetQueue(GetCopyQueueType(), 0)->WaitUntilFence(mCopyCompletion.Fence, mCopyCompletion.Value);

	if(!mPendingRelocations.Empty())
	{
		Lock lock = mDevice.AcquireRelocationMutex();
		for(const Relocation& relocation : mPendingRelocations)
		{
			if(relocation.SourceBuffer != nullptr)
				relocation.SourceBuffer->NotifyDefragmentationFinished();
		}
	}

	mPendingRelocations.Clear();
	mDeferredMoves.clear();
	mCopyCompletion = GpuTimelineFenceAndValue();
	mCopyPool = nullptr;
}
