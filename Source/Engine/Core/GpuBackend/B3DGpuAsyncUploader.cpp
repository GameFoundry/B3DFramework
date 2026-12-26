//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "GpuBackend/B3DGpuAsyncUploader.h"
#include "B3DApplication.h"
#include "CoreObject/B3DRenderThread.h"
#include "GpuBackend/B3DGpuBackend.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuTransferQueue.h"
#include "GpuBackend/B3DGpuLoader.h"
#include "GpuBackend/B3DGpuSubmitThread.h"
#include "GpuBackend/Allocators/B3DGpuResource.h"
#include "Image/B3DPixelUtility.h"
#include "Threading/B3DScheduler.h"

using namespace b3d;

void GpuAsyncUploadBatch::AddBufferUpload(TShared<render::GpuBuffer> destination, u32 destinationOffset, GpuUploadSource source)
{
	Upload upload(std::move(source));
	upload.Buffer = std::move(destination);
	upload.BufferOffset = destinationOffset;

	mUploads.Add(std::move(upload));
}

void GpuAsyncUploadBatch::AddTextureUpload(TShared<render::Texture> destination, u32 face, u32 firstMipLevel, u32 mipLevelCount, PixelFormat sourceFormat, GpuUploadSource source)
{
	Upload upload(std::move(source));
	upload.Texture = std::move(destination);
	upload.SubresourceRange = GpuTextureSubresourceRange(firstMipLevel, mipLevelCount, face, 1);
	upload.Format = sourceFormat;

	mUploads.Add(std::move(upload));
}

struct GpuAsyncUploader::State
{
	using Upload = GpuAsyncUploadBatch::Upload;

	/** Owns the requests until publication. Each distinct destination is locked against relocation once. */
	struct Batch
	{
		Batch(GpuAsyncUploadBatch&& batch, Function<void(Result)> fnDoOnComplete)
			: Uploads(std::move(batch.mUploads)), OnComplete(std::move(fnDoOnComplete)) { }

		TArray<Upload> Uploads;
		Function<void(Result)> OnComplete;
		TInlineArray<GpuRelocationLock, 4> RelocationLocks;

		Result Status = Result::Success();
		u32 NextUpload = 0;
		u32 ActiveUploadCount = 0;
	};

	State(GpuDevice& device, TUnique<IGpuLoader> genericLoader, TUnique<IGpuLoader> nativeLoader)
		: Device(device), GenericLoader(std::move(genericLoader)), NativeLoader(std::move(nativeLoader))
	{
		if(render::GpuSubmitThread::IsEnabled())
			Worker.ScheduleRunUntilShutdown(GetApplication().GetTaskScheduler(), false);
	}

	/** Serializes batch scheduling and completion even when the submit thread is disabled. */
	void Post(Function<void()> fnCommand)
	{
		if(render::GpuSubmitThread::IsEnabled())
			Worker.PostCommand(std::move(fnCommand), "GPU upload");
		else
			GetRenderThread().PostTask(SchedulerTask(std::move(fnCommand), "GPU upload"));
	}

	/** Releases the mappings and relocation locks, and reports the result on the render thread. */
	void Publish(const TShared<Batch>& batch)
	{
		GetRenderThread().PostTask(SchedulerTask([this, batch]
		{
			// Uploads that never started are still mapped
			for(Upload& upload : batch->Uploads)
				upload.Mapping.Unmap();

			batch->RelocationLocks.Clear();
			batch->OnComplete(batch->Status);

			// A loader callback may still hold the batch on another thread. Release its resources here before waking waiters.
			batch->OnComplete = nullptr;
			batch->Uploads.Clear();

			if(--OutstandingBatchCount == 0)
				Idle.Signal();
		}, "Publish GPU uploads"));
	}

	/** Starts queued work within the byte budget. An oversized upload may run alone. */
	void StartUploads()
	{
		const u64 limit = (u64)gGpuAsyncUploadInFlightMb * 1024 * 1024;

		while(!HighPriority.empty() || !NormalPriority.empty())
		{
			Deque<TShared<Batch>>& queue = HighPriority.empty() ? NormalPriority : HighPriority;
			const TShared<Batch> batch = queue.front();

			if(Stopping || !batch->Status.IsSuccessful())
			{
				queue.pop_front();
				batch->NextUpload = (u32)batch->Uploads.Size();

				if(Stopping)
					batch->Status = Result::Fail("GPU uploader is shutting down.");

				if(batch->ActiveUploadCount == 0)
					Publish(batch);

				continue;
			}

			Upload& upload = batch->Uploads[batch->NextUpload];
			const u32 size = upload.Source.ByteCount;
			if(BytesInFlight != 0 && BytesInFlight + size > limit)
				break;

			BytesInFlight += size;
			++batch->ActiveUploadCount;

			if(++batch->NextUpload == batch->Uploads.Size())
				queue.pop_front();

			auto fnDoOnComplete = [this, batch, &upload](Result result)
			{
				Post([this, batch, &upload, result = std::move(result)]
				{
					BytesInFlight -= upload.Source.ByteCount;
					upload.Mapping.Unmap();

					if(!result.IsSuccessful())
						batch->Status = result;

					if(--batch->ActiveUploadCount == 0 && batch->NextUpload == batch->Uploads.Size())
						Publish(batch);

					StartUploads();
				});
			};

			// Each loader gets a copy of the callback, since one that refuses the upload discards it
			auto fnTryLoad = [&upload, &fnDoOnComplete](IGpuLoader& loader)
			{
				if(upload.Buffer)
					return loader.TryLoadBuffer(upload.Source, *static_cast<IGpuBufferResource*>(upload.Resource), upload.BufferOffset, upload.Mapping.GetMappedMemory(), fnDoOnComplete);
				else
					return loader.TryLoadTexture(upload.Source, upload.Format, *static_cast<IGpuImageResource*>(upload.Resource), upload.SubresourceRange, upload.Copies, fnDoOnComplete);
			};

			const bool isAccepted = (NativeLoader && fnTryLoad(*NativeLoader)) || fnTryLoad(*GenericLoader);
			if(!isAccepted)
				fnDoOnComplete(Result::Fail("No loader supports the GPU upload."));
		}
	}

	GpuDevice& Device;
	TUnique<IGpuLoader> GenericLoader;
	TUnique<IGpuLoader> NativeLoader; /**< Offered each upload before GenericLoader. Null if there is none. */
	SingleConsumerQueue Worker;

	Deque<TShared<Batch>> HighPriority;
	Deque<TShared<Batch>> NormalPriority;

	u64 BytesInFlight = 0;
	bool Stopping = false;

	// Only the render thread counts outstanding callbacks.
	u32 OutstandingBatchCount = 0;
	SignalEvent Idle;
};

GpuAsyncUploader::GpuAsyncUploader(GpuDevice& device, TUnique<IGpuLoader> genericLoader, TUnique<IGpuLoader> nativeLoader)
	: mState(B3DMakeUnique<State>(device, std::move(genericLoader), std::move(nativeLoader)))
{ }

GpuAsyncUploader::~GpuAsyncUploader()
{
	if(mState->OutstandingBatchCount != 0)
	{
		auto fnStop = [this]
		{
			mState->Stopping = true;
			mState->StartUploads();
		};

		if(render::GpuSubmitThread::IsEnabled())
			mState->Post(std::move(fnStop));
		else
			fnStop();

		WaitForAllBatches();
	}

	if(render::GpuSubmitThread::IsEnabled())
		mState->Worker.PostRequestShutdownCommand(true);
}

void GpuAsyncUploader::QueueBatch(GpuAsyncUploadBatch&& batch, GpuUploadPriority priority, Function<void(Result)> fnDoOnComplete)
{
	ASSERT_IF_NOT_RENDER_THREAD;
	B3D_ASSERT(fnDoOnComplete);

	const TShared<State::Batch> pending = B3DMakeShared<State::Batch>(std::move(batch), std::move(fnDoOnComplete));
	if(mState->OutstandingBatchCount++ == 0)
		mState->Idle.Reset();

	const auto fnFail = [this, &pending](const char* reason)
	{
		pending->Status = Result::Fail(reason);
		mState->Publish(pending);
	};

	if(pending->Uploads.Empty())
		return fnFail("An upload batch cannot be empty.");

	TInlineArray<State::Upload*, 16> writes;

	for(State::Upload& upload : pending->Uploads)
	{
		const GpuUploadSource& source = upload.Source;
		if(source.ByteCount == 0 || (!source.Memory && (source.FilePath.IsEmpty() || source.FileOffset > ~0ull - source.ByteCount)))
			return fnFail("An upload needs nonempty memory or a valid file region.");

		if(upload.Buffer)
		{
			if(!upload.Buffer->IsInitialized() || upload.Buffer->IsAliased() || &upload.Buffer->GetDevice() != &mState->Device || upload.Buffer->GetFrameGraphResourceIndex() != ~0u)
				return fnFail("The buffer must be initialized on this device, non-aliased and outside the frame graph.");

			const GpuBufferInformation& information = upload.Buffer->GetInformation();

			if(information.Memory != GpuBufferMemory::Device || information.Type == GpuBufferType::StagingRead || information.Type == GpuBufferType::StagingWrite)
				return fnFail("Uploads require device buffers.");

			if((u64)upload.BufferOffset + source.ByteCount > upload.Buffer->GetTotalSize())
				return fnFail("The upload extends past the end of the buffer.");

			if(const GpuPageTable* pages = upload.Buffer->GetPageTable())
			{
				const u32 firstPage = upload.BufferOffset / kGpuPageSize;
				const u32 endPage = GetGpuPageCount((u64)upload.BufferOffset + source.ByteCount);

				if(!pages->IsCommitted(GpuPageRange(firstPage, endPage - firstPage)))
					return fnFail("The upload spans uncommitted buffer pages.");
			}
		}
		else if(upload.Texture)
		{
			if(!upload.Texture->IsInitialized() || upload.Texture->IsAliased() || &upload.Texture->GetDevice() != &mState->Device || upload.Texture->GetFrameGraphResourceIndex() != ~0u)
				return fnFail("The texture must be initialized on this device, non-aliased and outside the frame graph.");

			const TextureProperties& properties = upload.Texture->GetProperties();
			GpuTextureSubresourceRange& range = upload.SubresourceRange;

			if(properties.SampleCount > 1 || !GpuBackendUtility::IsSampleableOnly(properties.Usage))
				return fnFail("Uploads require single-sample textures used only for sampling.");

			if(range.BaseArrayLayer >= properties.GetFaceCount() || range.MipLevelCount == 0 || (u64)range.BaseMipLevel + range.MipLevelCount > properties.MipMapCount + 1)
				return fnFail("The texture does not contain the requested face or mip levels.");

			const PixelFormat destinationFormat = upload.Texture->GetSupportedFormat();
			if(upload.Format <= PF_UNKNOWN || upload.Format >= PF_COUNT || destinationFormat <= PF_UNKNOWN || destinationFormat >= PF_COUNT)
				return fnFail("Invalid source or destination pixel format.");

			if(upload.Format != destinationFormat && (PixelUtility::IsCompressed(upload.Format) || PixelUtility::IsCompressed(destinationFormat)))
				return fnFail("Block-compressed uploads require matching source and native texture formats.");

			range.AspectMask = GpuBackendUtility::GetFormatAspects(destinationFormat);

			u64 byteCount = 0;
			for(u32 level = range.BaseMipLevel; level < range.BaseMipLevel + range.MipLevelCount; ++level)
			{
				if(const GpuPageTable* pages = upload.Texture->GetPageTable())
				{
					const GpuVirtualTextureLayout* layout = upload.Texture->GetVirtualLayout();

					if(!pages->IsCommitted(layout->GetMipLevelPages(range.BaseArrayLayer, level)))
						return fnFail("The upload spans uncommitted texture pages.");
				}

				const GpuImageCopyInformation copy = render::TextureUtility::GetImageCopyInformation(*upload.Texture, level, range.BaseArrayLayer);
				byteCount += PixelUtility::GetMemorySize(copy.Width, copy.Height, copy.Depth, upload.Format);
				upload.Copies.Add(copy);
			}

			if(byteCount != source.ByteCount)
				return fnFail("The source byte count does not match the tightly packed mip levels.");
		}
		else
			return fnFail("The upload has no destination.");

		writes.Add(&upload);
	}

	// Sort only the validation view. The loader still starts writes in the order they were added.
	std::sort(writes.begin(), writes.end(), [](const State::Upload* left, const State::Upload* right)
	{
		if(left->GetDestination() != right->GetDestination())
			return std::less<const render::RenderProxy*>()(left->GetDestination(), right->GetDestination());

		if(left->Buffer)
			return left->BufferOffset < right->BufferOffset;

		if(left->SubresourceRange.BaseArrayLayer != right->SubresourceRange.BaseArrayLayer)
			return left->SubresourceRange.BaseArrayLayer < right->SubresourceRange.BaseArrayLayer;

		return left->SubresourceRange.BaseMipLevel < right->SubresourceRange.BaseMipLevel;
	});

	const State::Upload* previous = nullptr;

	for(State::Upload* upload : writes)
	{
		if(!previous || previous->GetDestination() != upload->GetDestination())
		{
			pending->RelocationLocks.Add(upload->Buffer ? upload->Buffer->LockRelocation() : upload->Texture->LockRelocation());
			upload->Resource = upload->Buffer ? upload->Buffer->GetGpuResource() : upload->Texture->GetGpuResource();
			if(upload->Resource == nullptr)
				return fnFail("The upload destination has no native resource.");

			// Stage uploads that would otherwise have to wait for the GPU
			if(upload->Buffer && !upload->Resource->HasQueuedPageMappingAdds() && !upload->Buffer->WillMapWait(GpuMapOption::Write))
				upload->Mapping = upload->Buffer->Map(upload->BufferOffset, upload->Source.ByteCount, GpuMapOption::Write);

			if(upload->Resource->HasQueuedTransfers())
			{
				GpuTransferQueue& transfers = mState->Device.GetTransferQueue();
				if(upload->Buffer)
					transfers.SubmitQueuedTransfers(*upload->Buffer);
				else
					transfers.SubmitQueuedTransfers(*upload->Texture);
			}

			previous = upload;
			continue;
		}

		upload->Resource = previous->Resource;

		if(upload->Buffer)
		{
			if(upload->BufferOffset < (u64)previous->BufferOffset + previous->Source.ByteCount)
				return fnFail("Buffer uploads in the same batch overlap.");

			if(previous->Mapping.IsValid())
				upload->Mapping = upload->Buffer->Map(upload->BufferOffset, upload->Source.ByteCount, GpuMapOption::Write);
		}
		else
		{
			const GpuTextureSubresourceRange& range = upload->SubresourceRange;
			const GpuTextureSubresourceRange& previousRange = previous->SubresourceRange;

			if(range.BaseArrayLayer == previousRange.BaseArrayLayer && range.BaseMipLevel < previousRange.BaseMipLevel + previousRange.MipLevelCount)
				return fnFail("Texture uploads in the same batch overlap.");
		}

		previous = upload;
	}

	mState->Post([this, priority, pending]
	{
		Deque<TShared<State::Batch>>& queue = priority == GpuUploadPriority::High ? mState->HighPriority : mState->NormalPriority;
		queue.push_back(pending);

		mState->StartUploads();
	});
}

void GpuAsyncUploader::WaitForAllBatches()
{
	ASSERT_IF_NOT_RENDER_THREAD;

	while(mState->OutstandingBatchCount != 0)
		mState->Idle.Wait();
}
