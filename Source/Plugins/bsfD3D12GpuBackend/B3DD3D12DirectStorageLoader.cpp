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

struct D3D12DirectStorageLoader::State
{
	/** An open file and the number of requests that read it. */
	struct OpenFile
	{
		ComPtr<IDStorageFile> File;
		u32 RequestCount = 0;
	};

	using OpenFileMap = UnorderedMap<Path, OpenFile>;

	/** An upload that the loader accepted. */
	struct Request
	{
		Request(const GpuUploadSource& source, IGpuResource& destination, Function<void(Result)> fnDoOnComplete)
			: Source(source), Destination(destination), OnComplete(std::move(fnDoOnComplete)) { }

		/** Adds a read of @p byteCount bytes, starting @p sourceOffset bytes from the start of the source. The caller sets its destination. */
		DSTORAGE_REQUEST& AddRead(u32 sourceOffset, u32 byteCount)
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
		OpenFileMap::value_type* File = nullptr; /**< Entry in OpenFiles, while the request is being read. */
	};

	/** A request that finished, and its result. */
	struct FinishedRequest
	{
		FinishedRequest(TShared<Request> request, HRESULT result)
			: Request(std::move(request)), Result(result) { }

		TShared<State::Request> Request;
		HRESULT Result;
	};

	/** Requests that were enqueued together. */
	struct Group
	{
		ComPtr<IDStorageStatusArray> Statuses; /**< One entry for each request, so that a failure doesn't affect the others. */
		Vector<TShared<Request>> Requests;
		u32 CompletedCount = 0; /**< Requests complete in the order they were enqueued. */
	};

	/** Bytes of each of DirectStorage's staging buffers. A single read must fit. The default limit of gpu.AsyncUploadInFlightMb. */
	static constexpr u32 kStagingByteCount = 64 * 1024 * 1024;

	/** Completed requests are reported at least every this many bytes, so that the uploads waiting for them to finish can start. */
	static constexpr u32 kCompletionByteCount = 4 * 1024 * 1024;

	/** While this many groups are unfinished, requests are collected into a larger group. One group is read while the next one waits. */
	static constexpr u32 kMaximumSmallGroupCount = 2;

	explicit State(D3D12GpuDevice& device)
		: Device(device)
	{ }

	~State()
	{
		ActiveTasks.Wait();

		// Waits for a callback that is still running after it completed the last request
		if(CompletionWait != nullptr)
			UnregisterWaitEx(CompletionWait, INVALID_HANDLE_VALUE);

		if(Queue)
			Queue->Close();

		if(CompletionEvent != nullptr)
			CloseHandle(CompletionEvent);
	}

	/** Creates the DirectStorage objects. */
	HRESULT Initialize()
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

		hr = Factory->CreateQueue(&queueDescription, IID_PPV_ARGS(&Queue));
		if(FAILED(hr))
			return hr;

		CompletionEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		if(CompletionEvent == nullptr)
			return HRESULT_FROM_WIN32(GetLastError());

		if(!RegisterWaitForSingleObject(&CompletionWait, CompletionEvent, &OnCompletionEvent, this, INFINITE, WT_EXECUTEDEFAULT))
			return HRESULT_FROM_WIN32(GetLastError());

		return S_OK;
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

	/**
	 * Assigns the open file to the reads of @p request, opening it if no other request uses it. @p lock must hold FileMutex. It is released
	 * while a file is opened, which is slow.
	 */
	HRESULT AcquireFile(Request& request, Lock& lock)
	{
		auto iterFile = OpenFiles.find(request.Source.FilePath);
		if(iterFile == OpenFiles.end())
		{
			OpenFile file;

			lock.unlock();
			const HRESULT hr = Factory->OpenFile(UTF8::ToWide(request.Source.FilePath.ToString()).c_str(), IID_PPV_ARGS(&file.File));
			lock.lock();

			if(FAILED(hr))
				return hr;

			// Uses the existing entry if another thread opened the file in the meantime
			iterFile = OpenFiles.try_emplace(request.Source.FilePath, std::move(file)).first;
		}

		request.File = &*iterFile;
		request.File->second.RequestCount++;

		for(DSTORAGE_REQUEST& read : request.Reads)
			read.Source.File.Source = request.File->second.File.Get();

		return S_OK;
	}

	/** Releases the file of @p request, if it has one, and closes it if no other request uses it. Caller must hold FileMutex. */
	void ReleaseFile(Request& request)
	{
		OpenFileMap::value_type* const file = std::exchange(request.File, nullptr);
		if(file != nullptr && --file->second.RequestCount == 0)
		{
			file->second.File->Close();
			OpenFiles.erase(OpenFiles.find(file->first));
		}
	}

	/** Reports the results of @p finished. Before that, closes the files that no other request uses. */
	void Complete(TArrayView<const FinishedRequest> finished)
	{
		// A file must be closed by the time the last request that uses it completes, so that the caller can replace or remove it. One lock for
		// all requests, as Enqueue() competes for it.
		{
			Lock lock(FileMutex);
			for(const FinishedRequest& entry : finished)
				ReleaseFile(*entry.Request);
		}

		for(const FinishedRequest& entry : finished)
			entry.Request->OnComplete(SUCCEEDED(entry.Result) ? Result::Success() : Result::Fail("DirectStorage could not load the GPU upload.", ResultStatus::Failed, StringUtility::Format("hr={0}, file '{1}'", (u32)entry.Result, entry.Request->Source.FilePath)));
	}

	/**
	 * Marks the task that enqueues the pending requests as posted, and returns true if the caller must post it. Every group costs a task, a
	 * submission and an event, so a few requests wait while other groups are unfinished. Each group that finishes checks again. Caller must
	 * hold PendingMutex.
	 */
	bool TryClaimEnqueueTask()
	{
		if(IsTaskPosted || PendingRequests.empty())
			return false;

		if(PendingByteCount < kCompletionByteCount && UnfinishedGroupCount >= kMaximumSmallGroupCount)
			return false;

		IsTaskPosted = true;
		return true;
	}

	/** Posts the task that enqueues the pending requests. */
	void PostEnqueueTask()
	{
		PostTask([this] { EnqueuePending(); }, "Enqueue DirectStorage reads");
	}

	/**
	 * Removes @p groupCount groups from the unfinished ones, and posts the enqueue task if pending requests can now start. Must be called
	 * when groups finish, or fail to be enqueued.
	 */
	void NotifyGroupsFinished(u32 groupCount)
	{
		bool isTaskRequired;
		{
			Lock lock(PendingMutex);
			UnfinishedGroupCount -= groupCount;
			isTaskRequired = TryClaimEnqueueTask();
		}

		if(isTaskRequired)
			PostEnqueueTask();
	}

	/** Queues @p request. Requests share a task with others that are waiting. */
	void Schedule(const TShared<Request>& request)
	{
		bool isTaskRequired;
		{
			Lock lock(PendingMutex);

			PendingByteCount += request->Source.ByteCount;
			PendingRequests.push_back(request);
			isTaskRequired = TryClaimEnqueueTask();
		}

		if(isTaskRequired)
			PostEnqueueTask();
	}

	/** Enqueues every request that is waiting. */
	void EnqueuePending()
	{
		Vector<TShared<Request>> requests;
		{
			Lock lock(PendingMutex);
			requests.swap(PendingRequests);
			PendingByteCount = 0;
			IsTaskPosted = false; // Requests from here on are enqueued by another task
		}

		const auto fnIsVirtual = [](const TShared<Request>& request)
		{
			if(const IGpuImageResource* const image = request->Destination.AsImage())
				return image->IsVirtual();
			else
				return static_cast<D3D12Buffer&>(request->Destination).IsVirtual();
		};

		const auto iterFirstVirtual = std::stable_partition(requests.begin(), requests.end(), [&fnIsVirtual](const TShared<Request>& request) { return !fnIsVirtual(request); });

		// Shared, so that passing the group between threads doesn't copy it
		const TShared<Vector<TShared<Request>>> virtualRequests = B3DMakeShared<Vector<TShared<Request>>>(std::make_move_iterator(iterFirstVirtual), std::make_move_iterator(requests.end()));
		requests.erase(iterFirstVirtual, requests.end());

		{
			Lock lock(PendingMutex);
			UnfinishedGroupCount += (requests.empty() ? 0 : 1) + (virtualRequests->empty() ? 0 : 1);
		}

		if(!requests.empty())
			Enqueue(requests, GpuTimelineFenceAndValue());

		if(!virtualRequests->empty())
		{
			FrameAllocatorScope frameScope;
			FrameVector<IGpuResource*> destinations;
			for(const TShared<Request>& request : *virtualRequests)
				destinations.push_back(&request->Destination);

			ActiveTasks.Increment();
			Device.GetSubmitThread().FlushPageMappingsAndGetFence(TArrayView<IGpuResource* const>(destinations.data(), destinations.size()), [this, virtualRequests](const GpuTimelineFenceAndValue& mappingFence)
			{
				PostTask([this, virtualRequests, mappingFence] { Enqueue(*virtualRequests, mappingFence); }, "Enqueue DirectStorage reads");
				ActiveTasks.NotifyDone();
			});
		}
	}

	/** Submits @p requests to DirectStorage as a group, and empties it. They write their destinations once @p mappingFence, if it has a fence, reaches its value. */
	void Enqueue(Vector<TShared<Request>>& requests, const GpuTimelineFenceAndValue& mappingFence)
	{
		FrameAllocatorScope frameScope;
		FrameVector<FinishedRequest> failed;
		Group group;
		{
			Lock lock(FileMutex);
			for(TShared<Request>& request : requests)
			{
				const HRESULT hr = AcquireFile(*request, lock);
				if(SUCCEEDED(hr))
					group.Requests.push_back(std::move(request));
				else
					failed.emplace_back(std::move(request), hr);
			}

			requests.clear();
		}

		if(group.Requests.empty())
			NotifyGroupsFinished(1);

		if(!failed.empty())
			Complete(TArrayView<const FinishedRequest>(failed.data(), failed.size()));

		if(group.Requests.empty())
			return;

		const u32 requestCount = (u32)group.Requests.size();
		const HRESULT hr = Factory->CreateStatusArray(requestCount, nullptr, IID_PPV_ARGS(&group.Statuses));
		if(FAILED(hr))
		{
			failed.clear();
			for(TShared<Request>& request : group.Requests)
				failed.emplace_back(std::move(request), hr);

			NotifyGroupsFinished(1);
			Complete(TArrayView<const FinishedRequest>(failed.data(), failed.size()));
			return;
		}

		ID3D12Fence* const fence = mappingFence.Fence ? static_cast<D3D12GpuTimelineFence&>(*mappingFence.Fence).GetD3D12Fence() : nullptr;

		// Keeps the reads and statuses of a group together, and the groups in the order they were enqueued
		Lock queueLock(QueueMutex);

		u64 unreportedByteCount = 0;
		for(u32 requestIndex = 0; requestIndex < requestCount; requestIndex++)
		{
			const Request& request = *group.Requests[requestIndex];
			Queue->EnqueueRequests(request.Reads.Data(), (u32)request.Reads.Size(), fence, mappingFence.Value, DSTORAGE_ENQUEUE_REQUEST_FLAG_NONE);
			Queue->EnqueueStatus(group.Statuses.Get(), requestIndex);

			unreportedByteCount += request.Source.ByteCount;
			if(unreportedByteCount >= kCompletionByteCount)
			{
				Queue->EnqueueSetEvent(CompletionEvent);
				unreportedByteCount = 0;
			}
		}

		{
			Lock lock(GroupMutex);
			Groups.push_back(std::move(group));
		}

		// DirectStorage can start reads before Submit(), so the events above can be set before the group is visible. This one can't.
		Queue->EnqueueSetEvent(CompletionEvent);
		Queue->Submit();
	}

	/** Reports the results of the requests that have finished. */
	void CompleteFinished()
	{
		// Not frame allocated, as this runs on threads of the OS thread pool. Their frame allocators are never freed.
		Vector<FinishedRequest> finished;
		u32 finishedGroupCount = 0;
		{
			Lock lock(GroupMutex);
			while(!Groups.empty())
			{
				Group& group = Groups.front();

				const u32 requestCount = (u32)group.Requests.size();
				while(group.CompletedCount < requestCount && group.Statuses->IsComplete(group.CompletedCount))
				{
					finished.emplace_back(std::move(group.Requests[group.CompletedCount]), group.Statuses->GetHResult(group.CompletedCount));
					group.CompletedCount++;
				}

				if(group.CompletedCount < requestCount)
					break;

				Groups.pop_front();
				finishedGroupCount++;
			}
		}

		if(finishedGroupCount != 0)
			NotifyGroupsFinished(finishedGroupCount);

		if(!finished.empty())
			Complete(TArrayView<const FinishedRequest>(finished.data(), finished.size()));
	}

	/** Called on a thread of the OS thread pool when CompletionEvent is set. */
	static void CALLBACK OnCompletionEvent(void* context, BOOLEAN)
	{
		static_cast<State*>(context)->CompleteFinished();
	}

	D3D12GpuDevice& Device;
	ComPtr<IDStorageFactory> Factory;

	Mutex QueueMutex;
	ComPtr<IDStorageQueue3> Queue;

	Mutex PendingMutex;
	Vector<TShared<Request>> PendingRequests; /**< Requests that the next task enqueues. */
	u64 PendingByteCount = 0; /**< Bytes that PendingRequests read. */
	u32 UnfinishedGroupCount = 0; /**< Groups taken from PendingRequests that haven't finished. */
	bool IsTaskPosted = false; /**< True while a task is posted that hasn't taken PendingRequests yet. */

	Mutex GroupMutex;
	Deque<Group> Groups; /**< Groups with unfinished requests, in the order they were enqueued. */

	Mutex FileMutex;
	OpenFileMap OpenFiles;

	HANDLE CompletionEvent = nullptr; /**< Set by DirectStorage when requests have finished. */
	HANDLE CompletionWait = nullptr; /**< Thread pool wait that calls OnCompletionEvent(). */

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
	if(source.Memory || source.ByteCount > State::kStagingByteCount)
		return false;

	// DirectStorage isn't ordered after the engine's queues, so an earlier write could overwrite the loaded data. The generic loader is.
	if(destination.HasQueuedTransfers() || !destination.GetUseInfo(GpuAccessFlag::Write).IsEmpty())
		return false;

	const TShared<State::Request> request = B3DMakeShared<State::Request>(source, destination, std::move(fnDoOnComplete));

	DSTORAGE_REQUEST& read = request->AddRead(0, source.ByteCount);
	read.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_BUFFER;
	read.Destination.Buffer.Resource = static_cast<D3D12Buffer&>(destination).GetD3D12Resource();
	read.Destination.Buffer.Offset = destinationOffset;
	read.Destination.Buffer.Size = source.ByteCount;

	destination.NotifyWrittenOutsideCommandBuffers();
	mState->Schedule(request);
	return true;
}

bool D3D12DirectStorageLoader::TryLoadTexture(const GpuUploadSource& source, PixelFormat sourceFormat, IGpuImageResource& destination, const GpuTextureSubresourceRange&, TArrayView<const GpuImageCopyInformation> copies, Function<void(Result)> fnDoOnComplete)
{
	if(source.Memory || source.ByteCount > State::kStagingByteCount || PixelUtility::IsDepth(sourceFormat))
		return false;

	// See TryLoadBuffer()
	if(destination.HasQueuedTransfers())
		return false;

	D3D12Image& image = static_cast<D3D12Image&>(destination);
	for(const GpuImageCopyInformation& copy : copies)
	{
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

	const TShared<State::Request> request = B3DMakeShared<State::Request>(source, destination, std::move(fnDoOnComplete));

	u32 sourceOffset = 0;
	for(const GpuImageCopyInformation& copy : copies)
	{
		const u32 byteCount = PixelUtility::GetMemorySize(copy.Width, copy.Height, copy.Depth, sourceFormat);

		DSTORAGE_REQUEST& read = request->AddRead(sourceOffset, byteCount);
		read.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_MULTIPLE_SUBRESOURCES_RANGE;
		read.Destination.MultipleSubresourcesRange.Resource = image.GetD3D12Resource();
		read.Destination.MultipleSubresourcesRange.FirstSubresource = image.GetNativeSubresourceIndex(copy.ArrayLayer, copy.MipLevel);
		read.Destination.MultipleSubresourcesRange.NumSubresources = 1;

		sourceOffset += byteCount;
		image.NotifySubresourceWrittenOutsideCommandBuffers(copy.ArrayLayer, copy.MipLevel);
	}

	mState->Schedule(request);
	return true;
}
