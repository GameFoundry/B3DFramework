//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "GpuBackend/B3DGpuLoader.h"
#include "B3DApplication.h"
#include "CoreObject/B3DRenderThread.h"
#include "FileSystem/B3DFileSystem.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/B3DGpuDevice.h"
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
		Request(const GpuUploadSource& source, Function<void(Result)> onComplete)
			: Source(source), OnComplete(std::move(onComplete)) { }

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
		: Device(device), CopyFence(device.CreateTimelineFence())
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

		request.Staging = Device.GetTransferQueue().CreateStagingWriteBuffer(stagingByteCount);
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

	/** Inline submission uses command buffers owned by the render thread. */
	template<class Callback>
	static void RunSubmissionTask(Callback&& callback, const char* name)
	{
		if(GpuSubmitThread::IsEnabled())
			callback();
		else
			GetRenderThread().PostTask(SchedulerTask(std::move(callback), name));
	}

	/** Called with CopyMutex held. A second group can be submitted while the first is waiting for its fence. */
	void SubmitReady()
	{
		// Keep the next group queued while the GPU copies the current one. Inline submissions must preserve fence order.
		const u32 maximumGroupsInFlight = GpuSubmitThread::IsEnabled() ? 2u : 1u;
		if(PendingCopies.empty() || InFlightGroupCount >= maximumGroupsInFlight)
			return;

		++InFlightGroupCount;

		const GpuTimelineFenceAndValue signal(CopyFence, ++CopyFenceValue);
		const TShared<Vector<TShared<Request>>> group = B3DMakeShared<Vector<TShared<Request>>>();
		group->swap(PendingCopies);

		auto fnSubmit = [this, signal, group]
		{
			Device.GetSubmitThread().QueueUploadSubmit(CopyQueueType, [group](GpuCommandBuffer& commandBuffer)
			{
				const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write, GpuImageLayout::TransferDestination);
				TInlineArray<IGpuBufferResource*, 8> buffers;
				TInlineArray<GpuImageResourceBarrier, 8> imageBarriers;

				for(const TShared<Request>& request : *group)
				{
					if(request->Buffer)
						buffers.Add(request->Buffer);
					else
						imageBarriers.Add(GpuImageResourceBarrier(*request->Image, GpuAccessState(), transferWrite, request->SubresourceRange));
				}

				// Separate writes to a buffer cover disjoint ranges but share one whole-buffer barrier.
				std::sort(buffers.begin(), buffers.end(), std::less<IGpuBufferResource*>());

				TInlineArray<GpuBufferResourceBarrier, 8> bufferBarriers;
				for(IGpuBufferResource* buffer : buffers)
				{
					if(bufferBarriers.Empty() || bufferBarriers.Back().Object != buffer)
						bufferBarriers.Add(GpuBufferResourceBarrier(*buffer, GpuAccessState(), transferWrite));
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

				for(GpuBufferResourceBarrier& barrier : bufferBarriers)
					std::swap(barrier.Source, barrier.Destination);

				if(!bufferBarriers.Empty())
					commandBuffer.IssueBarriers(GpuResourceBarriers(bufferBarriers, {}));
			}, signal);

			GetApplication().GetTaskScheduler().Post(SchedulerTask([this, signal, group]
			{
				signal.Fence->Wait(signal.Value);

				auto fnFinish = [this, signal, group]
				{
					Device.GetSubmitThread().WaitUntilFence(*Device.GetQueue(CopyQueueType, 0), signal.Fence, signal.Value);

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

				RunSubmissionTask(std::move(fnFinish), "Complete GPU copies");
			}, "Wait for GPU copies"));
		};

		RunSubmissionTask(std::move(fnSubmit), "Submit GPU copies");
	}

	GpuDevice& Device;
	GpuQueueType CopyQueueType;

	TShared<GpuTimelineFence> CopyFence;
	u64 CopyFenceValue = 0;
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

void GpuGenericLoader::LoadBuffer(const GpuUploadSource& source, IGpuBufferResource& destination, u32 destinationOffset, void* mappedMemory, Function<void(Result)> onComplete)
{
	const TShared<State::Request> request = B3DMakeShared<State::Request>(source, std::move(onComplete));
	request->Buffer = &destination;
	request->BufferOffset = destinationOffset;
	request->MappedMemory = static_cast<u8*>(mappedMemory);

	mState->Schedule(request);
}

void GpuGenericLoader::LoadTexture(const GpuUploadSource& source, PixelFormat sourceFormat, IGpuImageResource& destination, const GpuTextureSubresourceRange& subresourceRange, TArrayView<const GpuImageCopyInformation> copies, Function<void(Result)> onComplete)
{
	const TShared<State::Request> request = B3DMakeShared<State::Request>(source, std::move(onComplete));
	request->Image = &destination;
	request->SubresourceRange = subresourceRange;
	request->Format = sourceFormat;

	for(const GpuImageCopyInformation& copy : copies)
		request->Copies.Add(copy);

	mState->Schedule(request);
}
