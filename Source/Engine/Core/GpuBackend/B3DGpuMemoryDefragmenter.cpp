//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "GpuBackend/B3DGpuMemoryDefragmenter.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/B3DGpuTransferQueue.h"
#include "GpuBackend/Allocators/B3DGpuResource.h"
#include "Image/B3DTexture.h"
#include "CoreObject/B3DRenderThread.h"

namespace b3d
{
	TConfigVariable<bool> gGpuDefragmentation("gpu.Defragmentation",
		"Moves textures and buffers in GPU memory at the end of each frame, so that free memory coalesces and heaps empty out.", false);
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

GpuMemoryDefragmenter::GpuMemoryDefragmenter(GpuDevice& device)
	: mDevice(device)
{ }

void GpuMemoryDefragmenter::Run()
{
	ASSERT_IF_NOT_RENDER_THREAD

	mStatistics.LastPassMoveCount = 0;
	mStatistics.LastPassMovedByteCount = 0;
	mStatistics.LastPassLockedCount = 0;
	mStatistics.LastPassUnsubmittedCount = 0;
	mStatistics.LastPassCancelledCount = 0;

	if(!gGpuDefragmentation)
		return;

	TArray<IGpuAllocator*> allocators;
	mDevice.GetMemoryManager().GetPersistentAllocators(allocators);
	if(allocators.Empty())
		return;

	// Plan with each allocator in turn until the budget runs out, starting with a different one every pass
	const u64 maximumByteCount = gGpuDefragmentationBytesPerFrame;
	const u32 maximumMoveCount = gGpuDefragmentationMovesPerFrame;

	TArray<GpuAllocationMove> moves;
	u64 plannedByteCount = 0;
	const u32 allocatorCount = (u32)allocators.Size();
	for(u32 allocatorOffset = 0; allocatorOffset < allocatorCount; allocatorOffset++)
	{
		IGpuAllocator& allocator = *allocators[(mFirstAllocatorIndex + allocatorOffset) % allocatorCount];
		if(!allocator.SupportsDefragmentation())
			continue;

		GpuDefragmentationBudget budget;
		budget.MaximumByteCount = maximumByteCount != 0 ? maximumByteCount - plannedByteCount : 0;
		budget.MaximumMoveCount = maximumMoveCount != 0 ? maximumMoveCount - (u32)moves.Size() : 0;

		const u32 firstMoveIndex = (u32)moves.Size();
		allocator.PlanDefragmentation(budget, [this](GpuAllocationOwner owner) { return CanRelocate(owner, mStatistics); }, moves);

		for(u32 moveIndex = firstMoveIndex; moveIndex < (u32)moves.Size(); moveIndex++)
			plannedByteCount += moves[moveIndex].Source.Size;

		const bool isByteBudgetUsed = maximumByteCount != 0 && plannedByteCount >= maximumByteCount;
		const bool isMoveBudgetUsed = maximumMoveCount != 0 && (u32)moves.Size() >= maximumMoveCount;
		if(isByteBudgetUsed || isMoveBudgetUsed)
			break;
	}

	mFirstAllocatorIndex = (mFirstAllocatorIndex + 1) % allocatorCount;

	TArray<Relocation> relocations;
	for(GpuAllocationMove& move : moves)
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

	if(relocations.Empty())
		return;

	// The transfer queue copies each owner's contents into its new native resource after the transfers queued to it, and the targets keep the
	// old native resources until then
	GpuTransferQueue& transferQueue = mDevice.GetTransferQueue();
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
