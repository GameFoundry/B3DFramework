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

/**
 * An upload goes through these stages:
 *  1. TryLoadBuffer() and TryLoadTexture() pass it to QueueUpload().
 *  2. LoadQueuedFileUploads() or LoadMemoryUpload() runs as a scheduler task. It writes the source to the destination, if that is mapped, or to
 *     staging memory.
 *  3. QueueCopyOrReportResult() adds the upload to the ready copies. An upload that needs no copy, or has failed, is reported right away.
 *  4. SubmitReadyCopies() records a batch of copies from staging memory. Their results are reported when the GPU has executed them.
 */
struct GpuGenericLoader::State
{
	/** An open file and the number of uploads that read it. */
	struct OpenFileEntry
	{
		TShared<DataStream> Stream;
		u32 UploadCount = 0;
	};

	using OpenFileMap = UnorderedMap<Path, OpenFileEntry>;

	/** An upload and its staging allocation, which are kept together until the copy completes. */
	struct Upload
	{
		Upload(const GpuUploadSource& source, Function<void(Result)> fnDoOnComplete)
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

		GpuStagingBuffer OwnStaging; /**< Empty if the upload uses a range of the shared staging buffer. */
		u32 StagingOffset = 0;
		u32 StagingBlockCount = 0; /**< Number of blocks used in the shared staging buffer. */

		render::GpuBufferMappedScope StagingMapping;
		u8* DestinationMemory = nullptr; /**< Mapped destination or staging memory. */
		u32 DirectByteCount = 0; /**< Number of bytes at the start of the source whose layout matches the destination. */
		TOptional<u32> FirstCopyToRepack;

		OpenFileMap::value_type* OpenFile = nullptr; /**< Entry in OpenFiles, while the upload is being read. */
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
		// Tasks can still be running after they have completed their last upload
		ActiveTasks.Wait();
	}

	/** Queues @p upload for loading on the task scheduler. Uploads that read files share a task with others that are waiting. */
	void QueueUpload(const TShared<Upload>& upload);

	/** Loads an upload whose source is in memory. */
	void LoadMemoryUpload(const TShared<Upload>& upload);

	/** Loads every queued upload that reads a file. */
	void LoadQueuedFileUploads();

	/**
	 * Assigns the mapped memory to write the source of @p upload to, and finds the first level that must be repacked. Allocates staging
	 * memory if the destination isn't mapped. Returns false if the upload is too large or there is no staging memory. Release the memory
	 * with ReleaseStaging() in either case.
	 */
	bool AssignDestinationMemory(Upload& upload);

	/** Gives the upload staging memory of @p byteCount bytes and maps it. Returns false if there is no memory. Release it with ReleaseStaging() in either case. */
	bool AllocateStaging(Upload& upload, u32 byteCount);

	/** Releases the staging memory of an upload whose copy has completed, or that has failed. */
	void ReleaseStaging(Upload& upload);

	/** Writes the levels starting at Upload::FirstCopyToRepack to staging memory, in the layout the GPU copy needs. */
	void RepackMipLevels(Upload& upload, const u8* packedBytes);

	/** Reports the result of @p upload if it failed or its destination is mapped. Otherwise adds it to the next batch of copies. */
	void QueueCopyOrReportResult(const TShared<Upload>& upload, bool success);

	/** Submits the ready copies as a batch, unless too many batches are in flight. */
	void SubmitReadyCopies();

	/** Submit mappings once for the whole batch, and only if a destination still needs them. */
	void FlushPageMappings(const Vector<TShared<Upload>>& batch);

	/** Runs @p fnTask on the task scheduler. The loader isn't destroyed before the task finishes. */
	void PostSchedulerTask(Function<void()> fnTask, const char* name);

	GpuDevice& Device;
	GpuQueueType CopyQueueType;

	Mutex QueuedFileUploadsMutex;
	Vector<TShared<Upload>> QueuedFileUploads; /**< Uploads that the next file load task loads. */
	bool IsFileLoadTaskPosted = false; /**< True while a task is posted that hasn't taken QueuedFileUploads yet. */

	Mutex OpenFilesMutex;
	OpenFileMap OpenFiles;

	Mutex StagingMutex;
	TShared<render::GpuBuffer> SharedStaging; /**< Staging memory of file reads. Created by the first one that needs it, and kept. */
	RangeAllocator StagingBlocks{kStagingBlockCount};

	Mutex ReadyCopiesMutex;
	Vector<TShared<Upload>> ReadyCopies; /**< Uploads in staging memory that the next batch copies. */
	u32 InFlightBatchCount = 0; /**< Batches of copies that the GPU hasn't finished. */

	WaitGroup ActiveTasks;
};

GpuGenericLoader::GpuGenericLoader(GpuDevice& device)
	: mState(B3DMakeUnique<State>(device))
{ }

GpuGenericLoader::~GpuGenericLoader() = default;

bool GpuGenericLoader::TryLoadBuffer(const GpuUploadSource& source, IGpuBufferResource& destination, u32 destinationOffset, void* mappedMemory, Function<void(Result)> fnDoOnComplete)
{
	if(!source.Format.IsGeneric())
		return false;

	const TShared<State::Upload> upload = B3DMakeShared<State::Upload>(source, std::move(fnDoOnComplete));
	upload->Buffer = &destination;
	upload->BufferOffset = destinationOffset;
	upload->MappedMemory = static_cast<u8*>(mappedMemory);

	mState->QueueUpload(upload);
	return true;
}

bool GpuGenericLoader::TryLoadTexture(const GpuUploadSource& source, PixelFormat sourceFormat, IGpuImageResource& destination, const GpuTextureSubresourceRange& subresourceRange, TArrayView<const GpuImageCopyInformation> copies, Function<void(Result)> fnDoOnComplete)
{
	if(!source.Format.IsGeneric())
		return false;

	u64 packedByteCount = 0;
	for(const GpuImageCopyInformation& copy : copies)
		packedByteCount += PixelUtility::GetMemorySize(copy.Width, copy.Height, copy.Depth, sourceFormat);

	if(source.ByteCount != packedByteCount)
	{
		fnDoOnComplete(Result::Fail("The source byte count does not match the tightly packed mip levels."));
		return true;
	}

	const TShared<State::Upload> upload = B3DMakeShared<State::Upload>(source, std::move(fnDoOnComplete));
	upload->Image = &destination;
	upload->SubresourceRange = subresourceRange;
	upload->Format = sourceFormat;

	for(const GpuImageCopyInformation& copy : copies)
		upload->Copies.Add(copy);

	mState->QueueUpload(upload);
	return true;
}

void GpuGenericLoader::State::QueueUpload(const TShared<Upload>& upload)
{
	if(upload->Source.Memory)
		PostSchedulerTask([this, upload] { LoadMemoryUpload(upload); }, "Load GPU upload from memory");
	else
	{
		bool isTaskRequired;
		{
			Lock lock(QueuedFileUploadsMutex);

			QueuedFileUploads.push_back(upload);
			isTaskRequired = !std::exchange(IsFileLoadTaskPosted, true);
		}

		if(isTaskRequired)
			PostSchedulerTask([this] { LoadQueuedFileUploads(); }, "Load GPU uploads from files");
	}
}

void GpuGenericLoader::State::LoadMemoryUpload(const TShared<Upload>& upload)
{
	const u8* const bytes = static_cast<const u8*>(upload->Source.Memory.get());

	const bool success = AssignDestinationMemory(*upload);
	if(success)
	{
		memcpy(upload->DestinationMemory, bytes, upload->DirectByteCount);

		if(upload->FirstCopyToRepack)
			RepackMipLevels(*upload, bytes + upload->DirectByteCount);
	}

	QueueCopyOrReportResult(upload, success);
	SubmitReadyCopies();
}

void GpuGenericLoader::State::LoadQueuedFileUploads()
{
	Vector<TShared<Upload>> uploads;
	{
		Lock lock(QueuedFileUploadsMutex);
		uploads.swap(QueuedFileUploads);
		IsFileLoadTaskPosted = false; // Uploads from here on are loaded by another task, without waiting for this one
	}

	// Start all reads
	for(TShared<Upload>& upload : uploads)
	{
		const GpuUploadSource& source = upload->Source;

		if(AssignDestinationMemory(*upload))
		{
			Lock lock(OpenFilesMutex);

			const auto [iterOpenFile, isNew] = OpenFiles.try_emplace(source.FilePath);
			if(isNew)
				iterOpenFile->second.Stream = FileSystem::OpenFile(source.FilePath, FileAccessFlag::Read | FileAccessFlag::Async | FileAccessFlag::Unbuffered);

			if(iterOpenFile->second.Stream)
			{
				upload->OpenFile = &*iterOpenFile;
				upload->OpenFile->second.UploadCount++;
			}
			else
				OpenFiles.erase(iterOpenFile);
		}

		if(upload->OpenFile == nullptr)
		{
			QueueCopyOrReportResult(upload, false);
			upload = nullptr;
			continue;
		}

		DataStream& stream = *upload->OpenFile->second.Stream;
		const u32 directSize = upload->DirectByteCount;
		const u32 tailSize = source.ByteCount - directSize;

		if(directSize)
			upload->DirectRead = stream.ReadAsync(source.FileOffset, directSize, DataRange(upload->DestinationMemory, directSize));

		// The stream supplies aligned storage for any levels that must be repacked
		if(tailSize)
			upload->TailRead = stream.ReadAsync(source.FileOffset + directSize, tailSize);
	}

	// Wait for the reads, and pass on each upload as soon as it is read
	for(u32 uploadIndex = 0; uploadIndex < (u32)uploads.size(); uploadIndex++)
	{
		const TShared<Upload> upload = std::move(uploads[uploadIndex]);
		if(!upload)
			continue;

		const GpuUploadSource& source = upload->Source;
		const u32 directSize = upload->DirectByteCount;
		const u32 tailSize = source.ByteCount - directSize;

		// Submit the finished ones before waiting
		const TAsyncOp<TShared<MemoryDataStream>>& firstRead = directSize ? upload->DirectRead : upload->TailRead;
		if(!firstRead.HasCompleted())
			SubmitReadyCopies();

		bool success = true;
		if(directSize)
		{
			upload->DirectRead.BlockUntilComplete(false);
			TShared<MemoryDataStream> bytes = upload->DirectRead.GetReturnValue();

			if(!bytes)
			{
				// Some systems cannot lock device-local pages for unbuffered I/O.
				upload->DirectRead = upload->OpenFile->second.Stream->ReadAsync(source.FileOffset, directSize);
				upload->DirectRead.BlockUntilComplete(false);
				bytes = upload->DirectRead.GetReturnValue();

				if(bytes && bytes->Size() == directSize)
					memcpy(upload->DestinationMemory, bytes->Data(), directSize);
			}

			success = bytes && bytes->Size() == directSize;
		}

		TShared<MemoryDataStream> tail;
		if(tailSize)
		{
			upload->TailRead.BlockUntilComplete(false);
			tail = upload->TailRead.GetReturnValue();
			success = success && tail && tail->Size() == tailSize;
		}

		// The upload lives until its GPU copy completes, so don't let it keep the memory that was read to
		upload->DirectRead = TAsyncOp<TShared<MemoryDataStream>>(AsyncOpEmpty{});
		upload->TailRead = TAsyncOp<TShared<MemoryDataStream>>(AsyncOpEmpty{});

		// The file must be closed by the time the last upload that uses it completes, so that the caller can replace or remove it
		{
			Lock lock(OpenFilesMutex);

			OpenFileMap::value_type* const openFile = std::exchange(upload->OpenFile, nullptr);
			if(--openFile->second.UploadCount == 0)
				OpenFiles.erase(OpenFiles.find(openFile->first));
		}

		if(success && upload->FirstCopyToRepack)
		{
			// Takes a while, so don't hold up the other uploads
			PostSchedulerTask([this, upload, tail]
			{
				RepackMipLevels(*upload, tail->Data());
				QueueCopyOrReportResult(upload, true);
				SubmitReadyCopies();
			}, "Repack GPU upload");
		}
		else
			QueueCopyOrReportResult(upload, success);
	}

	SubmitReadyCopies();
}

bool GpuGenericLoader::State::AssignDestinationMemory(Upload& upload)
{
	const GpuUploadSource& source = upload.Source;
	upload.DirectByteCount = source.ByteCount;

	if(upload.MappedMemory)
	{
		upload.DestinationMemory = upload.MappedMemory;
		return true;
	}

	const u32 copyCount = (u32)upload.Copies.Size();
	u64 previousMipEnd = 0;

	for(u32 copyIndex = 0; copyIndex < copyCount; ++copyIndex)
	{
		GpuImageCopyInformation& copy = upload.Copies[copyIndex];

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
		if(!upload.FirstCopyToRepack)
		{
			u32 packedRowPitch, packedSlicePitch;
			PixelUtility::GetPitch(copy.Width, copy.Height, copy.Depth, upload.Format, packedRowPitch, packedSlicePitch);

			const bool needsAlignmentPadding = mipOffset > previousMipEnd;
			const bool needsPitchAdjustment = stagingRowPitch != packedRowPitch || stagingSlicePitch != packedSlicePitch;
			const bool needsFormatConversion = copy.Format != upload.Format;

			if(needsAlignmentPadding || needsPitchAdjustment || needsFormatConversion)
			{
				upload.FirstCopyToRepack = copyIndex;
				upload.DirectByteCount = (u32)previousMipEnd;
			}
		}

		previousMipEnd = mipEnd;
	}

	return AllocateStaging(upload, upload.Buffer ? source.ByteCount : (u32)previousMipEnd);
}

bool GpuGenericLoader::State::AllocateStaging(Upload& upload, u32 byteCount)
{
	// Vulkan requires copy offsets that are a multiple of the texel size. Block offsets in the shared buffer only are if that size is a
	// power of two, unlike in formats such as 12-byte RGB.
	bool canShare = !upload.Source.Memory;
	for(const GpuImageCopyInformation& copy : upload.Copies)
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
			upload.StagingOffset = firstBlock * kStagingBlockSize;
			upload.StagingBlockCount = blockCount;
		}
	}

	if(upload.StagingBlockCount == 0)
	{
		// Windows spends more CPU time on unbuffered file reads into write-combined memory
		const GpuBufferMemory memory = upload.Source.Memory ? GpuBufferMemory::Mapped : GpuBufferMemory::MappedCached;

		upload.OwnStaging = Device.GetTransferQueue().CreateStagingWriteBuffer(byteCount, memory);
		if(!upload.OwnStaging.GetBuffer())
			return false;
	}

	upload.StagingMapping = upload.GetStagingBuffer(*this)->Map(upload.StagingOffset, byteCount, GpuMapOption::Write);
	upload.DestinationMemory = static_cast<u8*>(upload.StagingMapping.GetMappedMemory());
	return upload.StagingMapping.IsValid();
}

void GpuGenericLoader::State::ReleaseStaging(Upload& upload)
{
	// Drops the reference to the buffer as well, since the upload can outlive the device's staging memory
	upload.StagingMapping = render::GpuBufferMappedScope();
	upload.OwnStaging = GpuStagingBuffer();

	if(upload.StagingBlockCount)
	{
		Lock lock(StagingMutex);
		StagingBlocks.Free(upload.StagingOffset / kStagingBlockSize, upload.StagingBlockCount);
		upload.StagingBlockCount = 0;
	}
}

void GpuGenericLoader::State::RepackMipLevels(Upload& upload, const u8* packedBytes)
{
	for(u32 copyIndex = *upload.FirstCopyToRepack; copyIndex < (u32)upload.Copies.Size(); ++copyIndex)
	{
		const GpuImageCopyInformation& copy = upload.Copies[copyIndex];

		PixelData packed(copy.Width, copy.Height, copy.Depth, upload.Format);
		packed.SetExternalBuffer(const_cast<u8*>(packedBytes));
		packedBytes += packed.GetSize();

		u32 stagingRowPitch, stagingSlicePitch;
		TextureUtility::GetPitchInBytes(copy.BufferPitch, copy.Format, stagingRowPitch, stagingSlicePitch);

		PixelData output(copy.Width, copy.Height, copy.Depth, copy.Format);
		output.SetRowPitch(stagingRowPitch);
		output.SetSlicePitch(stagingSlicePitch);
		output.SetExternalBuffer(upload.DestinationMemory + copy.BufferOffset);

		// TODO - This needs to be a GPU operation
		PixelUtility::BulkPixelConversion(packed, output);
	}
}

void GpuGenericLoader::State::QueueCopyOrReportResult(const TShared<Upload>& upload, bool success)
{
	if(!success || upload->MappedMemory)
	{
		ReleaseStaging(*upload);
		upload->OnComplete(success ? Result::Success() : Result::Fail("Could not read or stage the GPU upload."));
	}
	else
	{
		upload->StagingMapping.Unmap();

		Lock lock(ReadyCopiesMutex);
		ReadyCopies.push_back(upload);
	}
}

void GpuGenericLoader::State::SubmitReadyCopies()
{
	Lock lock(ReadyCopiesMutex);

	// Overlap recording the next batch with the current copy when a separate submission worker is available.
	const u32 maximumBatchesInFlight = GpuSubmitThread::IsEnabled() ? 2u : 1u;
	if(ReadyCopies.empty() || InFlightBatchCount >= maximumBatchesInFlight)
		return;

	++InFlightBatchCount;

	const TShared<Vector<TShared<Upload>>> batch = B3DMakeShared<Vector<TShared<Upload>>>();
	batch->swap(ReadyCopies);

	// Queue mappings ahead of the copy command. With inline submission, only the render thread can execute them.
	if(GpuSubmitThread::IsEnabled())
		FlushPageMappings(*batch);

	auto fnRecord = [this, batch](GpuCommandBuffer& commandBuffer)
	{
		if(!GpuSubmitThread::IsEnabled())
			FlushPageMappings(*batch);

		// Group disjoint writes to the same destination so they can share a barrier.
		std::sort(batch->begin(), batch->end(), [](const TShared<Upload>& left, const TShared<Upload>& right)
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

		for(const TShared<Upload>& upload : *batch)
		{
			if(upload->Buffer)
			{
				if(bufferBarriers.Empty() || bufferBarriers.Back().Object != upload->Buffer)
					bufferBarriers.Add(GpuBufferResourceBarrier(*upload->Buffer, transferRead, transferWrite));

				continue;
			}

			IGpuImageResource& image = *upload->Image;
			if(!imageBarriers.Empty() && imageBarriers.Back().Object == &image && image.IsFullRange(imageBarriers.Back().SubresourceRange))
				continue;

			// On first use the creation-time transition must also put untouched mips at rest. Subsequent
			// uploads discard and transition only the levels they overwrite.
			const bool initializeImage = image.ConsumeRestingTransition() != GpuImageLayout::Undefined;
			const GpuTextureSubresourceRange& range = initializeImage ? image.GetRange() : upload->SubresourceRange;
			imageBarriers.Add(GpuImageResourceBarrier(image, transferRead, transferWrite, range));
		}

		commandBuffer.IssueBarriers(GpuResourceBarriers(bufferBarriers, imageBarriers));

		for(const TShared<Upload>& upload : *batch)
		{
			IGpuBufferResource& staging = static_cast<IGpuBufferResource&>(*upload->GetStagingBuffer(*this)->GetGpuResource());

			if(upload->Buffer)
			{
				const GpuBufferCopyRange range(upload->StagingOffset, upload->BufferOffset, upload->Source.ByteCount);

				commandBuffer.CopyBufferToBuffer(staging, *upload->Buffer, TArrayView<const GpuBufferCopyRange>(&range, 1));
			}
			else
			{
				for(GpuImageCopyInformation copy : upload->Copies)
				{
					copy.BufferOffset += upload->StagingOffset;
					commandBuffer.CopyBufferToTexture(staging, *upload->Image, copy);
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

	auto fnDoOnComplete = [this, batch]
	{
		{
			Lock lock(ReadyCopiesMutex);
			--InFlightBatchCount;
		}

		SubmitReadyCopies();

		for(const TShared<Upload>& upload : *batch)
		{
			ReleaseStaging(*upload);
			upload->OnComplete(Result::Success());
		}
	};

	Device.GetSubmitThread().QueueRecordAndSubmit(CopyQueueType, "GPU uploads", std::move(fnRecord), std::move(fnDoOnComplete));
}

void GpuGenericLoader::State::FlushPageMappings(const Vector<TShared<Upload>>& batch)
{
	for(const TShared<Upload>& upload : batch)
	{
		if(upload->Buffer ? upload->Buffer->HasQueuedPageMappingAdds() : upload->Image->HasQueuedPageMappingAdds())
		{
			Device.GetPageMappingQueue().Flush();
			break;
		}
	}
}

void GpuGenericLoader::State::PostSchedulerTask(Function<void()> fnTask, const char* name)
{
	ActiveTasks.Increment();
	GetApplication().GetTaskScheduler().Post(SchedulerTask([this, fnTask = std::move(fnTask)]
	{
		fnTask();
		ActiveTasks.NotifyDone();
	}, name));
}
