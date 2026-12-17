//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Debug/B3DTrace.h"

#if B3D_PROFILING_ENABLED
#include "Debug/B3DDebug.h"
#include "Platform/B3DPlatform.h"
#include <algorithm>

using namespace b3d;

MemoryTraceSample MemoryTraceSample::Capture()
{
	MemoryTraceSample sample;
	sample.AllocatorBytes = MemoryCounter::GetAllocatedBytes();
	sample.ResidentBytes = Platform::GetProcessMemoryUsage();
	return sample;
}

Trace::Trace()
{
	mLogConnection = GetDebug().GetLog().OnEntryCollected.Connect([this](const LogEntry& entry)
	{
		if(IsRecording())
			Record(TraceEvent(entry.Timestamp, entry.ThreadId, 0, entry));
	});

	mFatalConnection = GetDebug().OnFatalLog.Connect([this]()
	{
		if(IsRecording() && GetTraceThreadId() != mCollectorThread.load(std::memory_order_relaxed))
			Flush();
	});
}

Trace::~Trace()
{
	GetDebug().GetLog().Flush();
	mFatalConnection.Disconnect();
	mLogConnection.Disconnect();
	{
		Lock lock(mMutex);
		mRecording.store(false, std::memory_order_relaxed);
		mStopping = true;
	}

	mWake.notify_one();
	if(mWorker)
		mWorker->WaitUntilComplete();
}

void Trace::AddConsumer(const TShared<ITraceConsumer>& consumer)
{
	Lock lock(mMutex);
	if(!consumer || std::find(mConsumers.begin(), mConsumers.end(), consumer) != mConsumers.end())
		return;

	mConsumers.push_back(consumer);
	mRecording.store(true, std::memory_order_relaxed);
	if(mWorker)
		return;

	mWorker = B3DMakeUnique<Thread>([this]()
	{
		Thread::SetName("Trace collector");
		mCollectorThread.store(GetTraceThreadId(), std::memory_order_relaxed);
		ProfilerVector<TraceEvent> events;
		Lock lock(mMutex);
		for(;;)
		{
			mWake.wait_for(lock, std::chrono::milliseconds(16), [this]() { return mStopping || mFlushRequested != mFlushCompleted; });
			if(!mStopping && IsRecording())
				GetDebug().GetLog().Flush();

			mEvents.Drain(events);
			if(!events.empty())
			{
				std::stable_sort(events.begin(), events.end(), [](const TraceEvent& left, const TraceEvent& right) { return left.Timestamp < right.Timestamp; });
				for(const TShared<ITraceConsumer>& consumer : mConsumers)
					consumer->Consume(events);

				events.clear();
			}

			if(mFlushRequested != mFlushCompleted)
			{
				mFlushCompleted = mFlushRequested;
				mWake.notify_all();
			}

			if(mStopping)
				break;
		}
	});
}

void Trace::Flush()
{
	Lock lock(mMutex);
	if(!mWorker)
		return;

	const u64 request = ++mFlushRequested;
	mWake.notify_all();
	mWake.wait(lock, [this, request]() { return mFlushCompleted >= request; });
}

void Trace::RemoveConsumer(const TShared<ITraceConsumer>& consumer)
{
	Lock lock(mMutex);
	mConsumers.erase(std::remove(mConsumers.begin(), mConsumers.end(), consumer), mConsumers.end());
	mRecording.store(!mConsumers.empty(), std::memory_order_relaxed);
}

void Trace::Record(TraceEvent event)
{
	if(IsRecording())
		mEvents.Push(std::move(event));
}

Trace& b3d::GetTrace()
{
	return Trace::Instance();
}
#endif // B3D_PROFILING_ENABLED
