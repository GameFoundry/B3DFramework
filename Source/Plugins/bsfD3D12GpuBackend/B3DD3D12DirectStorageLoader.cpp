//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DD3D12DirectStorageLoader.h"
#include "B3DApplication.h"
#include "B3DD3D12GpuBuffer.h"
#include "B3DD3D12GpuDevice.h"
#include "B3DD3D12GpuTimelineFence.h"
#include "B3DD3D12Texture.h"
#include "Debug/B3DDebug.h"
#include "GpuBackend/B3DGpuSubmitThread.h"
#include "Image/B3DPixelUtility.h"
#include "String/B3DUnicode.h"
#include "Threading/B3DScheduler.h"
#include "Threading/B3DWaitGroup.h"
#include "Utility/B3DConfigVariable.h"

#include <windows.h>
#include <dstorage.h>

using namespace b3d;
using namespace b3d::render;

namespace b3d
{
	static TConfigVariable<bool> gD3D12DirectStorage("d3d12.DirectStorage",
		"Load asynchronous GPU uploads from files through DirectStorage where it supports them.", true, ConfigVariableFlag::ReadOnly);
} // namespace b3d

/**
 * An upload goes through these stages:
 *  1. TryLoadBuffer() and TryLoadTexture() accept it, and QueueUpload() queues it.
 *  2. SubmitQueuedUploads() runs as a scheduler task. It takes all queued uploads and splits them into batches.
 *  3. SubmitUploadBatch() opens the files of a batch and passes its reads to DirectStorage.
 *  4. ReportFinishedUploads() runs on an OS thread when DirectStorage has finished reads. It closes the files and reports the results.
 */
struct D3D12DirectStorageLoader::State
{
	/** An open file and the number of submitted uploads that read it. */
	struct OpenFileEntry
	{
		ComPtr<IDStorageFile> File;
		u32 UploadCount = 0;
	};

	using OpenFileMap = UnorderedMap<Path, OpenFileEntry>;

	/** An upload that the loader accepted. */
	struct Upload
	{
		Upload(const GpuUploadSource& source, IGpuResource& destination, Function<void(Result)> fnDoOnComplete)
			: Source(source), Destination(destination), OnComplete(std::move(fnDoOnComplete)) { }

		/** Adds a read of @p byteCount bytes, starting @p sourceOffset bytes from the start of the source. The caller sets its destination. */
		DSTORAGE_REQUEST& AddFileRead(u32 sourceOffset, u32 byteCount)
		{
			DSTORAGE_REQUEST read = {};
			read.Options.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
			read.Source.File.Offset = Source.FileOffset + sourceOffset;
			read.Source.File.Size = byteCount;
			read.UncompressedSize = byteCount;

			Reads.Add(read);
			return Reads.Back();
		}

		const GpuUploadSource& Source;
		IGpuResource& Destination;
		Function<void(Result)> OnComplete;

		TInlineArray<DSTORAGE_REQUEST, 1> Reads; /**< One for a buffer, or one for each mip level. The file is set once it is open. */
		OpenFileMap::value_type* OpenFile = nullptr; /**< Entry in OpenFiles, while the upload is submitted. */
	};

	/** An upload that finished, and its result. */
	struct FinishedUpload
	{
		FinishedUpload(TShared<State::Upload> upload, HRESULT result)
			: Upload(std::move(upload)), Result(result) { }

		TShared<State::Upload> Upload;
		HRESULT Result;
	};

	/** Uploads that were submitted to DirectStorage together. */
	struct UploadBatch
	{
		ComPtr<IDStorageStatusArray> Statuses; /**< One entry for each upload, so that a failure doesn't affect the others. */
		Vector<TShared<Upload>> Uploads;
		u32 FinishedUploadCount = 0; /**< Uploads finish in the order they were submitted. */
	};

	/** Bytes of each of DirectStorage's staging buffers. A single read must fit. The default limit of gpu.AsyncUploadInFlightMb. */
	static constexpr u32 kStagingByteCount = 64 * 1024 * 1024;

	/** Finished uploads are reported at least every this many bytes, so that the uploads waiting for them to finish can start. */
	static constexpr u32 kReportByteCount = 4 * 1024 * 1024;

	/** Queued uploads with at least this many bytes are submitted regardless of how many batches are unfinished. */
	static constexpr u32 kFullBatchByteCount = 4 * 1024 * 1024;

	/** While this many batches are unfinished, uploads are collected into a full batch. One batch is read while the next one waits. */
	static constexpr u32 kMaximumSmallBatchCount = 2;

	explicit State(D3D12GpuDevice& device)
		: Device(device)
	{ }

	~State();

	/** Creates the DirectStorage objects. */
	HRESULT Initialize();

	/** Queues @p upload for submission to DirectStorage. */
	void QueueUpload(const TShared<Upload>& upload);

	/**
	 * Posts a task that submits the queued uploads, unless one is already posted or the uploads should wait to be part of a larger batch. Must
	 * be called when an upload is queued and when a batch finishes. @p lock must hold QueuedUploadsMutex, and is released.
	 */
	void PostSubmissionTaskIfNeeded(Lock& lock);

	/** Submits every queued upload. Uploads to virtual resources are submitted once the memory of their pages is mapped. */
	void SubmitQueuedUploads();

	/** Submits @p uploads to DirectStorage as a batch. They write their destinations once @p mappingFence, if it has a fence, reaches its value. */
	void SubmitUploadBatch(Vector<TShared<Upload>> uploads, const GpuTimelineFenceAndValue& mappingFence);

	/** Reports the results of the submitted uploads that have finished. */
	void ReportFinishedUploads();

	/** Closes the files that only @p finishedUploads used, then reports the results. */
	void CloseFilesAndReportResults(TArrayView<const FinishedUpload> finishedUploads);

	/** Runs @p fnTask on the task scheduler. The loader isn't destroyed before the task finishes. */
	void PostSchedulerTask(Function<void()> fnTask, const char* name);

	D3D12GpuDevice& Device;
	ComPtr<IDStorageFactory> Factory;

	Mutex QueuedUploadsMutex;
	Vector<TShared<Upload>> QueuedUploads; /**< Uploads that the next submission task submits. */
	u64 QueuedByteCount = 0; /**< Bytes that QueuedUploads read. */
	u32 UnfinishedBatchCount = 0; /**< Batches taken from QueuedUploads that haven't finished. */
	bool IsSubmissionTaskPosted = false; /**< True while a task is posted that hasn't taken QueuedUploads yet. */

	Mutex OpenFilesMutex;
	OpenFileMap OpenFiles;

	Mutex DirectStorageQueueMutex;
	ComPtr<IDStorageQueue3> DirectStorageQueue;

	Mutex SubmittedBatchesMutex;
	Deque<UploadBatch> SubmittedBatches; /**< Batches with unfinished uploads, in the order they were submitted. */

	HANDLE ReadsFinishedEvent = nullptr; /**< Set by DirectStorage when reads have finished. */
	HANDLE ReadsFinishedWait = nullptr; /**< Thread pool wait that calls ReportFinishedUploads() when ReadsFinishedEvent is set. */

	WaitGroup ActiveTasks;
};

D3D12DirectStorageLoader::D3D12DirectStorageLoader(TUnique<State> state)
	: mState(std::move(state))
{ }

D3D12DirectStorageLoader::~D3D12DirectStorageLoader() = default;

TUnique<IGpuLoader> D3D12DirectStorageLoader::TryCreate(D3D12GpuDevice& device)
{
	if(!gD3D12DirectStorage)
		return nullptr;

	TUnique<State> state = B3DMakeUnique<State>(device);
	const HRESULT hr = state->Initialize();
	if(FAILED(hr))
	{
		B3D_LOG(Warning, LogRenderBackend, "Failed to initialize DirectStorage (hr={0}). GPU uploads use the generic loader instead.", (u32)hr);
		return nullptr;
	}

	return B3DMakeUnique<D3D12DirectStorageLoader>(std::move(state));
}

bool D3D12DirectStorageLoader::TryLoadBuffer(const GpuUploadSource& source, IGpuBufferResource& destination, u32 destinationOffset, void*, Function<void(Result)> fnDoOnComplete)
{
	if(source.Memory || !source.Format.IsGeneric() || source.ByteCount > State::kStagingByteCount)
		return false;

	// DirectStorage isn't ordered after the engine's queues, so an earlier write could overwrite the loaded data. The generic loader is.
	if(destination.HasQueuedTransfers() || !destination.GetUseInfo(GpuAccessFlag::Write).IsEmpty())
		return false;

	const TShared<State::Upload> upload = B3DMakeShared<State::Upload>(source, destination, std::move(fnDoOnComplete));

	DSTORAGE_REQUEST& read = upload->AddFileRead(0, source.ByteCount);
	read.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_BUFFER;
	read.Destination.Buffer.Resource = static_cast<D3D12Buffer&>(destination).GetD3D12Resource();
	read.Destination.Buffer.Offset = destinationOffset;
	read.Destination.Buffer.Size = source.ByteCount;

	destination.NotifyWrittenOutsideCommandBuffers();
	mState->QueueUpload(upload);
	return true;
}

bool D3D12DirectStorageLoader::TryLoadTexture(const GpuUploadSource& source, PixelFormat sourceFormat, IGpuImageResource& destination, const GpuTextureSubresourceRange&, TArrayView<const GpuImageCopyInformation> copies, Function<void(Result)> fnDoOnComplete)
{
	if(source.Memory || !source.Format.IsGeneric() || source.ByteCount > State::kStagingByteCount || PixelUtility::IsDepth(sourceFormat))
		return false;

	// See TryLoadBuffer()
	if(destination.HasQueuedTransfers())
		return false;

	D3D12Image& image = static_cast<D3D12Image&>(destination);
	u64 packedByteCount = 0;
	for(const GpuImageCopyInformation& copy : copies)
	{
		packedByteCount += PixelUtility::GetMemorySize(copy.Width, copy.Height, copy.Depth, sourceFormat);

		u32 packedRowPitch, packedSlicePitch;
		PixelUtility::GetPitch(copy.Width, copy.Height, copy.Depth, sourceFormat, packedRowPitch, packedSlicePitch);

		u32 rowPitch, slicePitch;
		TextureUtility::GetPitchInBytes(copy.BufferPitch, copy.Format, rowPitch, slicePitch);

		if(copy.Format != sourceFormat || rowPitch != packedRowPitch || slicePitch != packedSlicePitch)
			return false;

		if(!image.GetSubresourceUseInfo(copy.ArrayLayer, copy.MipLevel, GpuAccessFlag::Write).IsEmpty())
			return false;

		// A copy, such as that of a background move, can still read the level, and DirectStorage isn't ordered after it either. Shaders use the
		// full range of a virtual texture while its levels load, but don't read a level that is loading.
		const u32 useCount = image.IsVirtual() ? image.GetSubresource(copy.ArrayLayer, copy.MipLevel, GpuTextureAspectFlag::Color)->GetUseCount() : image.GetSubresourceUseCount(copy.ArrayLayer, copy.MipLevel);

		if(useCount != 0)
			return false;
	}

	// The generic loader reports the error
	if(source.ByteCount != packedByteCount)
		return false;

	const TShared<State::Upload> upload = B3DMakeShared<State::Upload>(source, destination, std::move(fnDoOnComplete));

	u32 sourceOffset = 0;
	for(const GpuImageCopyInformation& copy : copies)
	{
		const u32 byteCount = PixelUtility::GetMemorySize(copy.Width, copy.Height, copy.Depth, sourceFormat);

		DSTORAGE_REQUEST& read = upload->AddFileRead(sourceOffset, byteCount);
		read.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_MULTIPLE_SUBRESOURCES_RANGE;
		read.Destination.MultipleSubresourcesRange.Resource = image.GetD3D12Resource();
		read.Destination.MultipleSubresourcesRange.FirstSubresource = image.GetNativeSubresourceIndex(copy.ArrayLayer, copy.MipLevel);
		read.Destination.MultipleSubresourcesRange.NumSubresources = 1;

		sourceOffset += byteCount;
		image.NotifySubresourceWrittenOutsideCommandBuffers(copy.ArrayLayer, copy.MipLevel);
	}

	mState->QueueUpload(upload);
	return true;
}

D3D12DirectStorageLoader::State::~State()
{
	ActiveTasks.Wait();

	// Waits for a callback that is still running after it reported the last upload
	if(ReadsFinishedWait != nullptr)
		UnregisterWaitEx(ReadsFinishedWait, INVALID_HANDLE_VALUE);

	if(DirectStorageQueue)
		DirectStorageQueue->Close();

	if(ReadsFinishedEvent != nullptr)
		CloseHandle(ReadsFinishedEvent);
}

HRESULT D3D12DirectStorageLoader::State::Initialize()
{
	// The configuration and the staging size are shared by the process, and can only be set while nothing else in it uses DirectStorage.
	// Fail otherwise, as reads could be larger than the staging size that is in use.
	DSTORAGE_CONFIGURATION1 configuration = {};
	configuration.DisableTelemetry = TRUE;

	HRESULT hr = DStorageSetConfiguration1(&configuration);
	if(FAILED(hr))
		return hr;

	hr = DStorageGetFactory(IID_PPV_ARGS(&Factory));
	if(FAILED(hr))
		return hr;

	hr = Factory->SetStagingBufferSize(kStagingByteCount);
	if(FAILED(hr))
		return hr;

	DSTORAGE_QUEUE_DESC queueDescription = {};
	queueDescription.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
	queueDescription.Capacity = DSTORAGE_MAX_QUEUE_CAPACITY;
	queueDescription.Priority = DSTORAGE_PRIORITY_NORMAL;
	queueDescription.Name = "GPU uploads";
	queueDescription.Device = Device.GetD3D12Device();

	hr = Factory->CreateQueue(&queueDescription, IID_PPV_ARGS(&DirectStorageQueue));
	if(FAILED(hr))
		return hr;

	ReadsFinishedEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	if(ReadsFinishedEvent == nullptr)
		return HRESULT_FROM_WIN32(GetLastError());

	const WAITORTIMERCALLBACK fnOnReadsFinished = [](void* context, BOOLEAN) { static_cast<State*>(context)->ReportFinishedUploads(); };
	if(!RegisterWaitForSingleObject(&ReadsFinishedWait, ReadsFinishedEvent, fnOnReadsFinished, this, INFINITE, WT_EXECUTEDEFAULT))
		return HRESULT_FROM_WIN32(GetLastError());

	return S_OK;
}

void D3D12DirectStorageLoader::State::QueueUpload(const TShared<Upload>& upload)
{
	Lock lock(QueuedUploadsMutex);
	QueuedByteCount += upload->Source.ByteCount;
	QueuedUploads.push_back(upload);

	PostSubmissionTaskIfNeeded(lock);
}

void D3D12DirectStorageLoader::State::PostSubmissionTaskIfNeeded(Lock& lock)
{
	// Every batch costs a task, a submission and an event, so a few uploads wait while other batches are unfinished
	const bool isBatchWorthSubmitting = QueuedByteCount >= kFullBatchByteCount || UnfinishedBatchCount < kMaximumSmallBatchCount;
	const bool isTaskNeeded = !IsSubmissionTaskPosted && !QueuedUploads.empty() && isBatchWorthSubmitting;

	if(isTaskNeeded)
		IsSubmissionTaskPosted = true;

	lock.unlock();

	if(isTaskNeeded)
		PostSchedulerTask([this] { SubmitQueuedUploads(); }, "Submit DirectStorage uploads");
}

void D3D12DirectStorageLoader::State::SubmitQueuedUploads()
{
	Vector<TShared<Upload>> uploads;
	{
		Lock lock(QueuedUploadsMutex);
		uploads.swap(QueuedUploads);
		QueuedByteCount = 0;
		IsSubmissionTaskPosted = false; // Uploads queued from here on are submitted by another task
	}

	// Uploads to virtual resources get a batch of their own, as they must wait for page mappings
	const auto fnIsVirtual = [](const TShared<Upload>& upload)
	{
		if(const IGpuImageResource* const image = upload->Destination.AsImage())
			return image->IsVirtual();
		else
			return static_cast<D3D12Buffer&>(upload->Destination).IsVirtual();
	};

	const auto iterFirstVirtual = std::stable_partition(uploads.begin(), uploads.end(), [&fnIsVirtual](const TShared<Upload>& upload) { return !fnIsVirtual(upload); });

	// Shared, so that passing the uploads between threads doesn't copy them
	const TShared<Vector<TShared<Upload>>> virtualUploads = B3DMakeShared<Vector<TShared<Upload>>>(std::make_move_iterator(iterFirstVirtual), std::make_move_iterator(uploads.end()));
	uploads.erase(iterFirstVirtual, uploads.end());

	{
		Lock lock(QueuedUploadsMutex);
		UnfinishedBatchCount += (uploads.empty() ? 0 : 1) + (virtualUploads->empty() ? 0 : 1);
	}

	if(!uploads.empty())
		SubmitUploadBatch(std::move(uploads), GpuTimelineFenceAndValue());

	if(!virtualUploads->empty())
	{
		FrameAllocatorScope frameScope;
		FrameVector<IGpuResource*> destinations;
		for(const TShared<Upload>& upload : *virtualUploads)
			destinations.push_back(&upload->Destination);

		ActiveTasks.Increment();
		Device.GetSubmitThread().FlushPageMappingsAndGetFence(TArrayView<IGpuResource* const>(destinations.data(), destinations.size()), [this, virtualUploads](const GpuTimelineFenceAndValue& mappingFence)
		{
			PostSchedulerTask([this, virtualUploads, mappingFence] { SubmitUploadBatch(std::move(*virtualUploads), mappingFence); }, "Submit DirectStorage uploads to virtual resources");
			ActiveTasks.NotifyDone();
		});
	}
}

void D3D12DirectStorageLoader::State::SubmitUploadBatch(Vector<TShared<Upload>> uploads, const GpuTimelineFenceAndValue& mappingFence)
{
	FrameAllocatorScope frameScope;
	FrameVector<FinishedUpload> failedUploads;
	UploadBatch batch;

	// Open the files, and assign them to the reads
	{
		Lock lock(OpenFilesMutex);
		for(TShared<Upload>& upload : uploads)
		{
			auto iterOpenFile = OpenFiles.find(upload->Source.FilePath);
			if(iterOpenFile == OpenFiles.end())
			{
				OpenFileEntry openFileEntry;

				// Opening a file is slow, so other threads can use the open files meanwhile
				lock.unlock();
				const HRESULT hr = Factory->OpenFile(UTF8::ToWide(upload->Source.FilePath.ToString()).c_str(), IID_PPV_ARGS(&openFileEntry.File));
				lock.lock();

				if(FAILED(hr))
				{
					failedUploads.emplace_back(std::move(upload), hr);
					continue;
				}

				// Uses the existing entry if another thread opened the file in the meantime
				iterOpenFile = OpenFiles.try_emplace(upload->Source.FilePath, std::move(openFileEntry)).first;
			}

			upload->OpenFile = &*iterOpenFile;
			upload->OpenFile->second.UploadCount++;

			for(DSTORAGE_REQUEST& read : upload->Reads)
				read.Source.File.Source = upload->OpenFile->second.File.Get();

			batch.Uploads.push_back(std::move(upload));
		}
	}

	if(!batch.Uploads.empty())
	{
		const HRESULT hr = Factory->CreateStatusArray((u32)batch.Uploads.size(), nullptr, IID_PPV_ARGS(&batch.Statuses));
		if(FAILED(hr))
		{
			for(TShared<Upload>& upload : batch.Uploads)
				failedUploads.emplace_back(std::move(upload), hr);

			batch.Uploads.clear();
		}
	}

	// A batch with nothing left to submit is finished
	if(batch.Uploads.empty())
	{
		Lock lock(QueuedUploadsMutex);
		UnfinishedBatchCount--;
		PostSubmissionTaskIfNeeded(lock);
	}

	if(!failedUploads.empty())
		CloseFilesAndReportResults(TArrayView<const FinishedUpload>(failedUploads.data(), failedUploads.size()));

	if(batch.Uploads.empty())
		return;

	ID3D12Fence* const fence = mappingFence.Fence ? static_cast<D3D12GpuTimelineFence&>(*mappingFence.Fence).GetD3D12Fence() : nullptr;

	// Keeps the reads and statuses of a batch together, and the batches in the order they were submitted
	Lock directStorageQueueLock(DirectStorageQueueMutex);

	const u32 uploadCount = (u32)batch.Uploads.size();
	u64 unreportedByteCount = 0;
	for(u32 uploadIndex = 0; uploadIndex < uploadCount; uploadIndex++)
	{
		const Upload& upload = *batch.Uploads[uploadIndex];
		DirectStorageQueue->EnqueueRequests(upload.Reads.Data(), (u32)upload.Reads.Size(), fence, mappingFence.Value, DSTORAGE_ENQUEUE_REQUEST_FLAG_NONE);
		DirectStorageQueue->EnqueueStatus(batch.Statuses.Get(), uploadIndex);

		unreportedByteCount += upload.Source.ByteCount;
		if(unreportedByteCount >= kReportByteCount)
		{
			DirectStorageQueue->EnqueueSetEvent(ReadsFinishedEvent);
			unreportedByteCount = 0;
		}
	}

	{
		Lock lock(SubmittedBatchesMutex);
		SubmittedBatches.push_back(std::move(batch));
	}

	// DirectStorage can start reads before Submit(), so the events above can be set before the batch is visible. This one can't.
	DirectStorageQueue->EnqueueSetEvent(ReadsFinishedEvent);
	DirectStorageQueue->Submit();
}

void D3D12DirectStorageLoader::State::ReportFinishedUploads()
{
	// Not frame allocated, as this runs on threads of the OS thread pool. Their frame allocators are never freed.
	Vector<FinishedUpload> finishedUploads;
	u32 finishedBatchCount = 0;
	{
		Lock lock(SubmittedBatchesMutex);
		while(!SubmittedBatches.empty())
		{
			UploadBatch& batch = SubmittedBatches.front();

			const u32 uploadCount = (u32)batch.Uploads.size();
			while(batch.FinishedUploadCount < uploadCount && batch.Statuses->IsComplete(batch.FinishedUploadCount))
			{
				finishedUploads.emplace_back(std::move(batch.Uploads[batch.FinishedUploadCount]), batch.Statuses->GetHResult(batch.FinishedUploadCount));
				batch.FinishedUploadCount++;
			}

			if(batch.FinishedUploadCount < uploadCount)
				break;

			SubmittedBatches.pop_front();
			finishedBatchCount++;
		}
	}

	if(finishedBatchCount != 0)
	{
		Lock lock(QueuedUploadsMutex);
		UnfinishedBatchCount -= finishedBatchCount;
		PostSubmissionTaskIfNeeded(lock);
	}

	if(!finishedUploads.empty())
		CloseFilesAndReportResults(TArrayView<const FinishedUpload>(finishedUploads.data(), finishedUploads.size()));
}

void D3D12DirectStorageLoader::State::CloseFilesAndReportResults(TArrayView<const FinishedUpload> finishedUploads)
{
	// A file must be closed by the time the last upload that uses it is reported, so that the caller can replace or remove it. One lock for all
	// uploads, as SubmitUploadBatch() competes for it.
	{
		Lock lock(OpenFilesMutex);
		for(const FinishedUpload& finishedUpload : finishedUploads)
		{
			// Null if the file couldn't be opened
			OpenFileMap::value_type* const openFile = std::exchange(finishedUpload.Upload->OpenFile, nullptr);
			if(openFile != nullptr && --openFile->second.UploadCount == 0)
			{
				openFile->second.File->Close();
				OpenFiles.erase(OpenFiles.find(openFile->first));
			}
		}
	}

	for(const FinishedUpload& finishedUpload : finishedUploads)
		finishedUpload.Upload->OnComplete(SUCCEEDED(finishedUpload.Result) ? Result::Success() : Result::Fail("DirectStorage could not load the GPU upload.", ResultStatus::Failed, StringUtility::Format("hr={0}, file '{1}'", (u32)finishedUpload.Result, finishedUpload.Upload->Source.FilePath)));
}

void D3D12DirectStorageLoader::State::PostSchedulerTask(Function<void()> fnTask, const char* name)
{
	ActiveTasks.Increment();
	GetApplication().GetTaskScheduler().Post(SchedulerTask([this, fnTask = std::move(fnTask)]
	{
		fnTask();
		ActiveTasks.NotifyDone();
	}, name));
}
