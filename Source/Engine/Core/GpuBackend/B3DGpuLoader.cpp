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
#include "Allocators/B3DRangeAllocator.h"
#include "Image/B3DPixelUtility.h"
#include "Math/B3DMath.h"
#include "Threading/B3DScheduler.h"
#include "Threading/B3DWaitGroup.h"
#include "Utility/B3DBitwise.h"
#include <numeric>

using namespace b3d;
using namespace b3d::render;

struct GpuGenericLoader::State
{
	/** An open file and the number of requests that read it. */
	struct OpenFile
	{
		TShared<DataStream> Stream;
		u32 RequestCount = 0;
	};

	using OpenFileMap = UnorderedMap<Path, OpenFile>;

	/** Keeps the write and its staging allocation together until the copy completes. */
	struct Request
	{
		Request(const GpuUploadSource& source, Function<void(Result)> fnDoOnComplete)
			: Source(source), OnComplete(std::move(fnDoOnComplete)) { }

		/** Returns the buffer the GPU copies from, starting at StagingOffset. */
		const TShared<render::GpuBuffer>& GetStagingBuffer(const State& state) const { return StagingBlockCount ? state.SharedStaging : OwnStaging.GetBuffer(); }

		const GpuUploadSource& Source;
		Function<void(Result)> OnComplete;

		IGpuBufferResource* Buffer = nullptr;
		u32 BufferOffset = 0;
		u8* MappedMemory = nullptr;

		IGpuImageResource* Image = nullptr;
		GpuTextureSubresourceRange SubresourceRange;
		PixelFormat Format = PF_UNKNOWN;
		TInlineArray<GpuImageCopyInformation, 4> Copies;

		GpuStagingBuffer OwnStaging; /**< Empty if the request uses a range of the shared staging buffer. */
		u32 StagingOffset = 0;
		u32 StagingBlockCount = 0; /**< Number of blocks used in the shared staging buffer. */

		render::GpuBufferMappedScope StagingMapping;
		u8* Destination = nullptr; /**< Mapped destination or staging memory. */
		u32 DirectByteCount = 0; /**< Number of bytes at the start of the source whose layout matches the destination. */
		TOptional<u32> FirstCopyToRepack;

		OpenFileMap::value_type* File = nullptr; /**< Entry in OpenFiles, while the request is being read. */
		TAsyncOp<TShared<MemoryDataStream>> DirectRead{AsyncOpEmpty{}};
		TAsyncOp<TShared<MemoryDataStream>> TailRead{AsyncOpEmpty{}};
	};

	static constexpr u32 kStagingBlockSize = 4096; /**< Alignment that unbuffered reads need to write to the destination directly. */
	static constexpr u32 kStagingBlockCount = 64 * 1024 * 1024 / kStagingBlockSize; /**< 64 MiB, the default limit of gpu.AsyncUploadInFlightMb. */

	explicit State(GpuDevice& device)
		: Device(device)
	{
		CopyQueueType = device.GetQueueCount(GQT_TRANSFER) ? GQT_TRANSFER : device.GetQueueCount(GQT_COMPUTE) ? GQT_COMPUTE : GQT_GRAPHICS;
	}

	~State()
	{
		// Tasks can still be running after they have completed their last request
		ActiveTasks.Wait();
	}

	/** Runs @p fnTask on the task scheduler. The loader isn't destroyed before the task finishes. */
	void PostTask(Function<void()> fnTask, const char* name)
	{
		ActiveTasks.Increment();
		GetApplication().GetTaskScheduler().Post(SchedulerTask([this, fnTask = std::move(fnTask)]
		{
			fnTask();
			ActiveTasks.NotifyDone();
		}, name));
	}

	/** Assigns the open file that @p request reads, opening it if no other request uses it. Returns false if it can't be opened. */
	bool AcquireFile(Request& request)
	{
		Lock lock(FileMutex);

		const auto [iterFile, isNew] = OpenFiles.try_emplace(request.Source.FilePath);
		if(isNew)
		{
			iterFile->second.Stream = FileSystem::OpenFile(request.Source.FilePath, FileAccessFlag::Read | FileAccessFlag::Async | FileAccessFlag::Unbuffered);
			if(!iterFile->second.Stream)
			{
				OpenFiles.erase(iterFile);
				return false;
			}
		}

		request.File = &*iterFile;
		request.File->second.RequestCount++;
		return true;
	}

	/** Releases the file of @p request, and closes it if no other request uses it. */
	void ReleaseFile(Request& request)
	{
		Lock lock(FileMutex);

		OpenFileMap::value_type* const file = std::exchange(request.File, nullptr);
		if(--file->second.RequestCount == 0)
			OpenFiles.erase(OpenFiles.find(file->first));
	}

	/** Gives the request staging memory of @p byteCount bytes and maps it. Returns false if there is no memory. Release it with ReleaseStaging() in either case. */
	bool AllocateStaging(Request& request, u32 byteCount)
	{
		// Vulkan requires copy offsets that are a multiple of the texel size. Block offsets in the shared buffer only are if that size is a
		// power of two, unlike in formats such as 12-byte RGB.
		bool canShare = !request.Source.Memory;
		for(const GpuImageCopyInformation& copy : request.Copies)
			canShare &= Bitwise::IsPow2(PixelUtility::GetBlockSize(copy.Format));

		if(canShare)
		{
			Lock lock(StagingMutex);

			if(!SharedStaging)
			{
				GpuBufferCreateInformation information = GpuBufferCreateInformation::CreateStagingWrite(kStagingBlockSize * kStagingBlockCount);
				information.Memory = GpuBufferMemory::MappedCached;

				// Without memory for it, each upload gets a buffer of its own
				const TShared<render::GpuBuffer> buffer = Device.CreateGpuBuffer(information);
				if(buffer && buffer->GetGpuResource())
					SharedStaging = buffer;
			}

			const u32 blockCount = Math::DivideAndRoundUp(byteCount, kStagingBlockSize);
			const u32 firstBlock = SharedStaging ? StagingBlocks.Allocate(blockCount) : RangeAllocator::kInvalidIndex;
			if(firstBlock != RangeAllocator::kInvalidIndex)
			{
				request.StagingOffset = firstBlock * kStagingBlockSize;
				request.StagingBlockCount = blockCount;
			}
		}

		if(request.StagingBlockCount == 0)
		{
			// Windows spends more CPU time on unbuffered file reads into write-combined memory
			const GpuBufferMemory memory = request.Source.Memory ? GpuBufferMemory::Mapped : GpuBufferMemory::MappedCached;

			request.OwnStaging = Device.GetTransferQueue().CreateStagingWriteBuffer(byteCount, memory);
			if(!request.OwnStaging.GetBuffer())
				return false;
		}

		request.StagingMapping = request.GetStagingBuffer(*this)->Map(request.StagingOffset, byteCount, GpuMapOption::Write);
		request.Destination = static_cast<u8*>(request.StagingMapping.GetMappedMemory());
		return request.StagingMapping.IsValid();
	}

	/** Releases the staging memory of a request whose copy has completed, or that has failed. */
	void ReleaseStaging(Request& request)
	{
		// Drops the reference to the buffer as well, since the request can outlive the device's staging memory
		request.StagingMapping = render::GpuBufferMappedScope();
		request.OwnStaging = GpuStagingBuffer();

		if(request.StagingBlockCount)
		{
			Lock lock(StagingMutex);
			StagingBlocks.Free(request.StagingOffset / kStagingBlockSize, request.StagingBlockCount);
			request.StagingBlockCount = 0;
		}
	}

	/** Starts reading the source of @p request from its file. Returns false if the file can't be opened. Otherwise FinishRead() must be called. */
	bool StartRead(Request& request)
	{
		const GpuUploadSource& source = request.Source;

		if(!AcquireFile(request))
			return false;

		DataStream& stream = *request.File->second.Stream;

		// The stream supplies aligned storage for any levels that must be repacked
		const u32 directSize = request.DirectByteCount;
		const u32 tailSize = source.ByteCount - directSize;

		if(directSize)
			request.DirectRead = stream.ReadAsync(source.FileOffset, directSize, DataRange(request.Destination, directSize));

		if(tailSize)
			request.TailRead = stream.ReadAsync(source.FileOffset + directSize, tailSize);

		return true;
	}

	/**
	 * Waits for the reads started by StartRead() and releases the file. Returns false if any bytes couldn't be read.
	 * @p outTail receives the bytes to repack, if there are any.
	 */
	bool FinishRead(Request& request, TShared<MemoryDataStream>& outTail)
	{
		const GpuUploadSource& source = request.Source;
		const u32 directSize = request.DirectByteCount;
		const u32 tailSize = source.ByteCount - directSize;
		bool success = true;

		if(directSize)
		{
			request.DirectRead.BlockUntilComplete(false);
			TShared<MemoryDataStream> bytes = request.DirectRead.GetReturnValue();

			if(!bytes)
			{
				// Some systems cannot lock device-local pages for unbuffered I/O.
				request.DirectRead = request.File->second.Stream->ReadAsync(source.FileOffset, directSize);
				request.DirectRead.BlockUntilComplete(false);
				bytes = request.DirectRead.GetReturnValue();

				if(bytes && bytes->Size() == directSize)
					memcpy(request.Destination, bytes->Data(), directSize);
			}

			success = bytes && bytes->Size() == directSize;
		}

		if(tailSize)
		{
			request.TailRead.BlockUntilComplete(false);
			outTail = request.TailRead.GetReturnValue();
			success = success && outTail && outTail->Size() == tailSize;
		}

		// The request lives until its GPU copy completes, so don't let it keep the memory that was read to
		request.DirectRead = TAsyncOp<TShared<MemoryDataStream>>(AsyncOpEmpty{});
		request.TailRead = TAsyncOp<TShared<MemoryDataStream>>(AsyncOpEmpty{});

		// The file must be closed by the time the last request that uses it completes, so that the caller can replace or remove it
		ReleaseFile(request);
		return success;
	}

	/**
	 * Assigns the mapped memory to write the source of @p request to, and finds the first level that must be repacked. Allocates staging
	 * memory if the destination isn't mapped. Returns false if the upload is too large or there is no staging memory. Release the memory
	 * with ReleaseStaging() in either case.
	 */
	bool Prepare(Request& request)
	{
		const GpuUploadSource& source = request.Source;
		request.DirectByteCount = source.ByteCount;

		if(request.MappedMemory)
		{
			request.Destination = request.MappedMemory;
			return true;
		}

		const u32 copyCount = (u32)request.Copies.Size();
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
			if(!request.FirstCopyToRepack)
			{
				u32 packedRowPitch, packedSlicePitch;
				PixelUtility::GetPitch(copy.Width, copy.Height, copy.Depth, request.Format, packedRowPitch, packedSlicePitch);

				const bool needsAlignmentPadding = mipOffset > previousMipEnd;
				const bool needsPitchAdjustment = stagingRowPitch != packedRowPitch || stagingSlicePitch != packedSlicePitch;
				const bool needsFormatConversion = copy.Format != request.Format;

				if(needsAlignmentPadding || needsPitchAdjustment || needsFormatConversion)
				{
					request.FirstCopyToRepack = copyIndex;
					request.DirectByteCount = (u32)previousMipEnd;
				}
			}

			previousMipEnd = mipEnd;
		}

		return AllocateStaging(request, request.Buffer ? source.ByteCount : (u32)previousMipEnd);
	}

	/** Writes the levels starting at Request::FirstCopyToRepack to staging memory, in the layout the GPU copy needs. */
	void Repack(Request& request, const u8* packedBytes)
	{
		for(u32 copyIndex = *request.FirstCopyToRepack; copyIndex < (u32)request.Copies.Size(); ++copyIndex)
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
			output.SetExternalBuffer(request.Destination + copy.BufferOffset);

			// TODO - This needs to be a GPU operation
			PixelUtility::BulkPixelConversion(packed, output);
		}
	}

	/** Completes the request if it failed or its destination is mapped. Otherwise adds it to the next group of copies. */
	void FinishWrite(const TShared<Request>& request, bool success)
	{
		if(!success || request->MappedMemory)
		{
			ReleaseStaging(*request);
			request->OnComplete(success ? Result::Success() : Result::Fail("Could not read or stage the GPU upload."));
		}
		else
		{
			request->StagingMapping.Unmap();

			Lock lock(CopyMutex);
			PendingCopies.push_back(request);
		}
	}

	/** Submits the copies that are ready. */
	void SubmitPendingCopies()
	{
		Lock lock(CopyMutex);
		SubmitReady();
	}

	/** Writes a request whose source is in memory. */
	void WriteFromMemory(const TShared<Request>& request)
	{
		const u8* const bytes = static_cast<const u8*>(request->Source.Memory.get());

		const bool success = Prepare(*request);
		if(success)
		{
			memcpy(request->Destination, bytes, request->DirectByteCount);

			if(request->FirstCopyToRepack)
				Repack(*request, bytes + request->DirectByteCount);
		}

		FinishWrite(request, success);
		SubmitPendingCopies();
	}

	/** Starts the reads of every request that is waiting for one, then waits for them. */
	void ReadPending()
	{
		Vector<TShared<Request>> requests;
		{
			Lock lock(ReadMutex);
			requests.swap(PendingReads);
			IsReadTaskPosted = false; // Requests from here on are read by another task, without waiting for this one
		}

		for(TShared<Request>& request : requests)
		{
			if(!Prepare(*request) || !StartRead(*request))
			{
				FinishWrite(request, false);
				request = nullptr;
			}
		}

		for(u32 requestIndex = 0; requestIndex < (u32)requests.size(); requestIndex++)
		{
			const TShared<Request> request = std::move(requests[requestIndex]);
			if(!request)
				continue;

			// Submit the finished ones before waiting
			const TAsyncOp<TShared<MemoryDataStream>>& firstRead = request->DirectByteCount ? request->DirectRead : request->TailRead;
			if(!firstRead.HasCompleted())
				SubmitPendingCopies();

			TShared<MemoryDataStream> tail;
			const bool success = FinishRead(*request, tail);

			if(success && request->FirstCopyToRepack)
			{
				// Takes a while, so don't hold up the other requests
				PostTask([this, request, tail]
				{
					Repack(*request, tail->Data());
					FinishWrite(request, true);
					SubmitPendingCopies();
				}, "Repack GPU upload");
			}
			else
				FinishWrite(request, success);
		}

		SubmitPendingCopies();
	}

	/** Queues the request for reading or writing on the task scheduler. Requests that read files share a task with others that are waiting. */
	void Schedule(const TShared<Request>& request)
	{
		if(request->Source.Memory)
			PostTask([this, request] { WriteFromMemory(request); }, "Write GPU upload");
		else
		{
			bool isTaskRequired;
			{
				Lock lock(ReadMutex);

				PendingReads.push_back(request);
				isTaskRequired = !std::exchange(IsReadTaskPosted, true);
			}

			if(isTaskRequired)
				PostTask([this] { ReadPending(); }, "Read GPU uploads");
		}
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
				IGpuBufferResource& staging = static_cast<IGpuBufferResource&>(*request->GetStagingBuffer(*this)->GetGpuResource());

				if(request->Buffer)
				{
					const GpuBufferCopyRange range(request->StagingOffset, request->BufferOffset, request->Source.ByteCount);

					commandBuffer.CopyBufferToBuffer(staging, *request->Buffer, TArrayView<const GpuBufferCopyRange>(&range, 1));
				}
				else
				{
					for(GpuImageCopyInformation copy : request->Copies)
					{
						copy.BufferOffset += request->StagingOffset;
						commandBuffer.CopyBufferToTexture(staging, *request->Image, copy);
					}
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
				ReleaseStaging(*request);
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

	Mutex ReadMutex;
	Vector<TShared<Request>> PendingReads; /**< Requests that the next read task starts. */
	bool IsReadTaskPosted = false; /**< True while a read task is posted that hasn't taken PendingReads yet. */

	Mutex FileMutex;
	OpenFileMap OpenFiles;

	Mutex StagingMutex;
	TShared<render::GpuBuffer> SharedStaging; /**< Staging memory of file reads. Created by the first one that needs it, and kept. */
	RangeAllocator StagingBlocks{kStagingBlockCount};

	WaitGroup ActiveTasks;
};

GpuGenericLoader::GpuGenericLoader(GpuDevice& device)
	: mState(B3DMakeUnique<State>(device))
{ }

GpuGenericLoader::~GpuGenericLoader() = default;

bool GpuGenericLoader::TryLoadBuffer(const GpuUploadSource& source, IGpuBufferResource& destination, u32 destinationOffset, void* mappedMemory, Function<void(Result)> fnDoOnComplete)
{
	const TShared<State::Request> request = B3DMakeShared<State::Request>(source, std::move(fnDoOnComplete));
	request->Buffer = &destination;
	request->BufferOffset = destinationOffset;
	request->MappedMemory = static_cast<u8*>(mappedMemory);

	mState->Schedule(request);
	return true;
}

bool GpuGenericLoader::TryLoadTexture(const GpuUploadSource& source, PixelFormat sourceFormat, IGpuImageResource& destination, const GpuTextureSubresourceRange& subresourceRange, TArrayView<const GpuImageCopyInformation> copies, Function<void(Result)> fnDoOnComplete)
{
	const TShared<State::Request> request = B3DMakeShared<State::Request>(source, std::move(fnDoOnComplete));
	request->Image = &destination;
	request->SubresourceRange = subresourceRange;
	request->Format = sourceFormat;

	for(const GpuImageCopyInformation& copy : copies)
		request->Copies.Add(copy);

	mState->Schedule(request);
	return true;
}
