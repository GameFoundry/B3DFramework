//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "GpuBackend/B3DGpuLoader.h"
#include "B3DApplication.h"
#include "FileSystem/B3DFileSystem.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuPageMappingQueue.h"
#include "GpuBackend/B3DGpuSubmitThread.h"
#include "GpuBackend/B3DGpuTransferQueue.h"
#include "Image/B3DPixelUtility.h"
#include "Math/B3DMath.h"
#include "Threading/B3DScheduler.h"
#include <numeric>

using namespace b3d;
using namespace b3d::render;

struct GpuGenericLoader::State
{
	/** Keeps the write and its staging allocation together until the copy completes. */
	struct Request
	{
		Request(const GpuUploadSource& source, Function<void(Result)> fnDoOnComplete)
			: Source(source), OnComplete(std::move(fnDoOnComplete)) { }

		const GpuUploadSource& Source;
		Function<void(Result)> OnComplete;

		IGpuBufferResource* Buffer = nullptr;
		u32 BufferOffset = 0;
		u8* MappedMemory = nullptr;

		IGpuImageResource* Image = nullptr;
		GpuTextureSubresourceRange SubresourceRange;
		PixelFormat Format = PF_UNKNOWN;
		TInlineArray<GpuImageCopyInformation, 4> Copies;

		GpuStagingBuffer Staging;
	};

	explicit State(GpuDevice& device)
		: Device(device)
	{
		CopyQueueType = device.GetQueueCount(GQT_TRANSFER) ? GQT_TRANSFER : device.GetQueueCount(GQT_COMPUTE) ? GQT_COMPUTE : GQT_GRAPHICS;
	}

	/** Writes the first @p directSize bytes to @p outDestination. For file reads, returns the remaining bytes in @p outTail. */
	bool Read(const GpuUploadSource& source, u32 directSize, u8* outDestination, TShared<MemoryDataStream>& outTail)
	{
		if(source.Memory)
		{
			if(directSize)
				memcpy(outDestination, source.Memory.get(), directSize);

			return true;
		}

		TShared<DataStream> stream;
		{
			Lock lock(StreamMutex);

			TShared<DataStream>& entry = Streams[source.FilePath];
			if(!entry)
				entry = FileSystem::OpenFile(source.FilePath, FileAccessFlag::Read | FileAccessFlag::Async | FileAccessFlag::Unbuffered);

			stream = entry;
			if(!stream)
			{
				Streams.erase(source.FilePath);
				return false;
			}
		}

		// Issue both reads before yielding. The stream supplies aligned storage for any levels that must be repacked.
		const u32 tailSize = source.ByteCount - directSize;
		TAsyncOp<TShared<MemoryDataStream>> directRead(AsyncOpEmpty{});
		TAsyncOp<TShared<MemoryDataStream>> tailRead(AsyncOpEmpty{});

		if(directSize)
			directRead = stream->ReadAsync(source.FileOffset, directSize, DataRange(outDestination, directSize));

		if(tailSize)
			tailRead = stream->ReadAsync(source.FileOffset + directSize, tailSize);

		bool success = true;

		if(directSize)
		{
			directRead.BlockUntilComplete(false);
			TShared<MemoryDataStream> bytes = directRead.GetReturnValue();

			if(!bytes)
			{
				// Some systems cannot lock device-local pages for unbuffered I/O.
				directRead = stream->ReadAsync(source.FileOffset, directSize);
				directRead.BlockUntilComplete(false);
				bytes = directRead.GetReturnValue();

				if(bytes && bytes->Size() == directSize)
					memcpy(outDestination, bytes->Data(), directSize);
			}

			success = bytes && bytes->Size() == directSize;
		}

		if(tailSize)
		{
			tailRead.BlockUntilComplete(false);
			outTail = tailRead.GetReturnValue();
			success = success && outTail && outTail->Size() == tailSize;
		}

		{
			Lock lock(StreamMutex);
			stream.reset();

			const auto iterStream = Streams.find(source.FilePath);
			if(iterStream->second.use_count() == 1)
				Streams.erase(iterStream);
		}

		return success;
	}

	/** Fills the device mapping or the staging buffer. Unmaps staging before handing the request to the copy queue. */
	bool Prepare(Request& request)
	{
		const GpuUploadSource& source = request.Source;
		TShared<MemoryDataStream> tail;

		if(request.MappedMemory)
			return Read(source, source.ByteCount, request.MappedMemory + request.BufferOffset, tail);

		const u32 copyCount = (u32)request.Copies.Size();
		TOptional<u32> firstCopyToRepack;
		u32 directReadByteCount = source.ByteCount;
		u64 previousMipEnd = 0;

		for(u32 copyIndex = 0; copyIndex < copyCount; ++copyIndex)
		{
			GpuImageCopyInformation& copy = request.Copies[copyIndex];

			u32 stagingRowPitch, stagingSlicePitch;
			TextureUtility::GetPitchInBytes(copy.BufferPitch, copy.Format, stagingRowPitch, stagingSlicePitch);

			// D3D12 requires 512-byte placement. Vulkan also requires a whole number of texel blocks, including 12-byte RGB texels.
			constexpr u64 kPlacementAlignment = 512;
			const u64 alignment = std::lcm(kPlacementAlignment, (u64)PixelUtility::GetBlockSize(copy.Format));

			const u64 mipOffset = Math::CeilToMultiple(previousMipEnd, alignment);
			const u64 mipByteCount = (u64)stagingSlicePitch * copy.Depth;
			const u64 mipEnd = mipOffset + mipByteCount;

			if(mipEnd > ~0u)
				return false;

			copy.BufferOffset = (u32)mipOffset;

			// The first incompatible mip ends the contiguous read. All later mips share the same packed tail.
			if(!firstCopyToRepack)
			{
				u32 packedRowPitch, packedSlicePitch;
				PixelUtility::GetPitch(copy.Width, copy.Height, copy.Depth, request.Format, packedRowPitch, packedSlicePitch);

				const bool needsAlignmentPadding = mipOffset > previousMipEnd;
				const bool needsPitchAdjustment = stagingRowPitch != packedRowPitch || stagingSlicePitch != packedSlicePitch;
				const bool needsFormatConversion = copy.Format != request.Format;

				if(needsAlignmentPadding || needsPitchAdjustment || needsFormatConversion)
				{
					firstCopyToRepack = copyIndex;
					directReadByteCount = (u32)previousMipEnd;
				}
			}

			previousMipEnd = mipEnd;
		}

		const u32 stagingByteCount = request.Buffer ? source.ByteCount : (u32)previousMipEnd;

		// Windows spends more CPU time on unbuffered file reads into write-combined memory
		const GpuBufferMemory stagingMemory = source.Memory ? GpuBufferMemory::Mapped : GpuBufferMemory::MappedCached;

		request.Staging = Device.GetTransferQueue().CreateStagingWriteBuffer(stagingByteCount, stagingMemory);
		if(!request.Staging.GetBuffer())
			return false;

		render::GpuBufferMappedScope mapping = request.Staging.GetBuffer()->Map(GpuMapOption::Write);
		if(!mapping.IsValid())
			return false;

		u8* destination = static_cast<u8*>(mapping.GetMappedMemory());

		if(!Read(source, directReadByteCount, destination, tail))
			return false;

		if(!firstCopyToRepack)
			return true;

		const u8* packedBytes = tail ? tail->Data() : static_cast<const u8*>(source.Memory.get()) + directReadByteCount;

		for(u32 copyIndex = *firstCopyToRepack; copyIndex < copyCount; ++copyIndex)
		{
			const GpuImageCopyInformation& copy = request.Copies[copyIndex];

			PixelData packed(copy.Width, copy.Height, copy.Depth, request.Format);
			packed.SetExternalBuffer(const_cast<u8*>(packedBytes));
			packedBytes += packed.GetSize();

			u32 stagingRowPitch, stagingSlicePitch;
			TextureUtility::GetPitchInBytes(copy.BufferPitch, copy.Format, stagingRowPitch, stagingSlicePitch);

			PixelData output(copy.Width, copy.Height, copy.Depth, copy.Format);
			output.SetRowPitch(stagingRowPitch);
			output.SetSlicePitch(stagingSlicePitch);
			output.SetExternalBuffer(destination + copy.BufferOffset);

			// TODO - This needs to be a GPU operation
			PixelUtility::BulkPixelConversion(packed, output);
		}

		return true;
	}

	/** Reads independently of other requests and groups finished reads for submission. */
	void Schedule(const TShared<Request>& request)
	{
		GetApplication().GetTaskScheduler().Post(SchedulerTask([this, request]
		{
			const bool success = Prepare(*request);

			if(!success || request->MappedMemory)
			{
				request->Staging = GpuStagingBuffer();
				request->OnComplete(success ? Result::Success() : Result::Fail("Could not read or stage the GPU upload."));
			}
			else
			{
				Lock lock(CopyMutex);

				PendingCopies.push_back(request);
				SubmitReady();
			}
		}, "Read GPU upload"));
	}

	/** Submit mappings once for the whole group, and only if a destination still needs them. */
	void FlushPendingPageMappings(const Vector<TShared<Request>>& group)
	{
		for(const TShared<Request>& request : group)
		{
			if(request->Buffer ? request->Buffer->HasQueuedPageMappingAdds() : request->Image->HasQueuedPageMappingAdds())
			{
				Device.GetPageMappingQueue().Flush();
				break;
			}
		}
	}

	/** Submits the copies that are ready, with CopyMutex held. */
	void SubmitReady()
	{
		// Overlap recording the next group with the current copy when a separate submission worker is available.
		const u32 maximumGroupsInFlight = GpuSubmitThread::IsEnabled() ? 2u : 1u;
		if(PendingCopies.empty() || InFlightGroupCount >= maximumGroupsInFlight)
			return;

		++InFlightGroupCount;

		const TShared<Vector<TShared<Request>>> group = B3DMakeShared<Vector<TShared<Request>>>();
		group->swap(PendingCopies);

		// Queue mappings ahead of the copy command. With inline submission, only the render thread can execute them.
		if(GpuSubmitThread::IsEnabled())
			FlushPendingPageMappings(*group);

		auto fnRecord = [this, group](GpuCommandBuffer& commandBuffer)
		{
			if(!GpuSubmitThread::IsEnabled())
				FlushPendingPageMappings(*group);

			// Group disjoint writes to the same destination so they can share a barrier.
			std::sort(group->begin(), group->end(), [](const TShared<Request>& left, const TShared<Request>& right)
			{
				if(left->Image != right->Image)
					return std::less<IGpuImageResource*>()(left->Image, right->Image);

				return std::less<IGpuBufferResource*>()(left->Buffer, right->Buffer);
			});

			// No other work uses the destinations, except for a background move, whose copy may still read them on this queue
			const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
			const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write, GpuImageLayout::TransferDestination);
			TInlineArray<GpuBufferResourceBarrier, 8> bufferBarriers;
			TInlineArray<GpuImageResourceBarrier, 8> imageBarriers;

			for(const TShared<Request>& request : *group)
			{
				if(request->Buffer)
				{
					if(bufferBarriers.Empty() || bufferBarriers.Back().Object != request->Buffer)
						bufferBarriers.Add(GpuBufferResourceBarrier(*request->Buffer, transferRead, transferWrite));

					continue;
				}

				IGpuImageResource& image = *request->Image;
				if(!imageBarriers.Empty() && imageBarriers.Back().Object == &image && image.IsFullRange(imageBarriers.Back().SubresourceRange))
					continue;

				// On first use the creation-time transition must also put untouched mips at rest. Subsequent
				// uploads discard and transition only the levels they overwrite.
				const bool initializeImage = image.ConsumeRestingTransition() != GpuImageLayout::Undefined;
				const GpuTextureSubresourceRange& range = initializeImage ? image.GetRange() : request->SubresourceRange;
				imageBarriers.Add(GpuImageResourceBarrier(image, transferRead, transferWrite, range));
			}

			commandBuffer.IssueBarriers(GpuResourceBarriers(bufferBarriers, imageBarriers));

			for(const TShared<Request>& request : *group)
			{
				IGpuBufferResource& staging = static_cast<IGpuBufferResource&>(*request->Staging.GetBuffer()->GetGpuResource());

				if(request->Buffer)
				{
					const GpuBufferCopyRange range(0, request->BufferOffset, request->Source.ByteCount);

					commandBuffer.CopyBufferToBuffer(staging, *request->Buffer, TArrayView<const GpuBufferCopyRange>(&range, 1));
				}
				else
				{
					for(const GpuImageCopyInformation& copy : request->Copies)
						commandBuffer.CopyBufferToTexture(staging, *request->Image, copy);
				}
			}

			const GpuQueueType queueType = commandBuffer.GetQueueType();
			GpuAccessState bufferAfterCopy = GpuBackendUtility::GetDeviceBufferRestingState(queueType);
			GpuAccessState textureAfterCopy = GpuBackendUtility::GetSampledTextureRestingState(queueType);

			// Transfer queues don't support the stages of the resting states above, leaving their synchronization scopes empty.
			// Include transfer reads to make uploaded data visible to subsequent copies on the same queue.
			// Other queues acquire visibility when they wait on this submission.
			if(queueType == GQT_TRANSFER)
			{
				bufferAfterCopy.Stages |= GpuStageFlag::Transfer;
				bufferAfterCopy.Access |= GpuAccessFlag::Read;
				textureAfterCopy.Stages |= GpuStageFlag::Transfer;
				textureAfterCopy.Access |= GpuAccessFlag::Read;
			}

			for(GpuBufferResourceBarrier& barrier : bufferBarriers)
			{
				barrier.Source = transferWrite;
				barrier.Destination = bufferAfterCopy;
			}

			for(GpuImageResourceBarrier& barrier : imageBarriers)
			{
				barrier.Source = transferWrite;
				barrier.Destination = textureAfterCopy;
			}

			commandBuffer.IssueBarriers(GpuResourceBarriers(bufferBarriers, imageBarriers));
		};

		auto fnDoOnComplete = [this, group]
		{
			{
				Lock lock(CopyMutex);

				--InFlightGroupCount;
				SubmitReady();
			}

			for(const TShared<Request>& request : *group)
			{
				request->Staging = GpuStagingBuffer();
				request->OnComplete(Result::Success());
			}
		};

		Device.GetSubmitThread().QueueRecordAndSubmit(CopyQueueType, "GPU uploads", std::move(fnRecord), std::move(fnDoOnComplete));
	}

	GpuDevice& Device;
	GpuQueueType CopyQueueType;

	u32 InFlightGroupCount = 0;
	Mutex CopyMutex;
	Vector<TShared<Request>> PendingCopies;

	Mutex StreamMutex;
	UnorderedMap<Path, TShared<DataStream>> Streams;
};

GpuGenericLoader::GpuGenericLoader(GpuDevice& device)
	: mState(B3DMakeUnique<State>(device))
{ }

GpuGenericLoader::~GpuGenericLoader() = default;

void GpuGenericLoader::LoadBuffer(const GpuUploadSource& source, IGpuBufferResource& destination, u32 destinationOffset, void* mappedMemory, Function<void(Result)> fnDoOnComplete)
{
	const TShared<State::Request> request = B3DMakeShared<State::Request>(source, std::move(fnDoOnComplete));
	request->Buffer = &destination;
	request->BufferOffset = destinationOffset;
	request->MappedMemory = static_cast<u8*>(mappedMemory);

	mState->Schedule(request);
}

void GpuGenericLoader::LoadTexture(const GpuUploadSource& source, PixelFormat sourceFormat, IGpuImageResource& destination, const GpuTextureSubresourceRange& subresourceRange, TArrayView<const GpuImageCopyInformation> copies, Function<void(Result)> fnDoOnComplete)
{
	const TShared<State::Request> request = B3DMakeShared<State::Request>(source, std::move(fnDoOnComplete));
	request->Image = &destination;
	request->SubresourceRange = subresourceRange;
	request->Format = sourceFormat;

	for(const GpuImageCopyInformation& copy : copies)
		request->Copies.Add(copy);

	mState->Schedule(request);
}
