//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DNullGpuCommandBuffer.h"
#include "B3DNullGpuDevice.h"
#include "B3DNullGpuCommandBufferPool.h"
#include "B3DNullResource.h"
#include "GpuBackend/B3DGpuBuffer.h"

namespace b3d
{
	namespace render
	{
		NullGpuCommandBuffer::NullGpuCommandBuffer(NullGpuDevice& device, NullGpuCommandBufferPool& pool, u32 id, GpuQueueType queueType, const GpuCommandBufferCreateInformation& createInformation)
			: GpuCommandBuffer(device, pool, queueType, createInformation)
			, mId(id)
		{
			mState = GpuCommandBufferState::Recording;
		}

		void NullGpuCommandBuffer::End()
		{
			B3D_ASSERT(mState == GpuCommandBufferState::Recording);
			mState = GpuCommandBufferState::RecordingDone;
		}

		void NullGpuCommandBuffer::NotifyWillQueueForSubmit(GpuQueueId queueId, GpuQueueMask syncMask)
		{
			GpuCommandBuffer::NotifyWillQueueForSubmit(queueId, syncMask);
			mResourceTracker.NotifyUsed(queueId);
		}

		void NullGpuCommandBuffer::Execute(GpuQueueId queueId)
		{
			for(const BufferCopy& copy : mBufferCopies)
				memcpy(copy.Destination, copy.Source, copy.Size);

			mBufferCopies.Clear();
			mResourceTracker.NotifyDone(queueId);
			mResourceTracker.Clear();

			NotifyExecutionCompleted();
			OnDidComplete.Clear();
			OnDestroyed.Clear();
		}

		void NullGpuCommandBuffer::CopyBufferToBuffer(IGpuBufferResource& source, IGpuBufferResource& destination, TArrayView<const GpuBufferCopyRange> ranges)
		{
			// The tracker keeps both native allocations alive until the copy executes or the recording is discarded.
			mResourceTracker.TrackBufferUsage(&source, GpuAccessFlag::Read);
			mResourceTracker.TrackBufferUsage(&destination, GpuAccessFlag::Write);

			const u8* const sourceMemory = static_cast<NullBufferResource&>(source).GetMemory();
			u8* const destinationMemory = static_cast<NullBufferResource&>(destination).GetMemory();

			for(const GpuBufferCopyRange& range : ranges)
				mBufferCopies.EmplaceBack(sourceMemory + range.SourceOffset, destinationMemory + range.DestinationOffset, range.Size);
		}

		void NullGpuCommandBuffer::CopyWindowToBuffer(const TShared<RenderWindow>& source, const TShared<GpuBuffer>& destination)
		{
			GpuCommandBuffer::CopyWindowToBuffer(source, destination);

			if(destination == nullptr)
				return;

			GpuBufferMappedScope mapping = destination->Map(GpuMapOption::Write);
			memset(mapping.GetMappedMemory(), 0, destination->GetTotalSize());
		}
	} // namespace render
} // namespace b3d
