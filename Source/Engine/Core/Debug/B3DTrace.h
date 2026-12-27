//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Debug/B3DTraceUtility.h"

#if B3D_PROFILING_ENABLED
#include "Utility/B3DModule.h"
#include "Utility/B3DTArrayView.h"
#include "Debug/B3DLog.h"
#include "Threading/B3DThread.h"
#include "Threading/B3DThreadEventQueue.h"
#include <variant>

namespace b3d
{
	struct GpuProfilerResults;

	/** A complete CPU interval. Counts include nested scopes on the same thread. */
	struct CpuTraceSample
	{
		CpuTraceSample() = default;

		ProfilerString Name;
		u64 Duration = 0; /**< Elapsed nanoseconds. */
		u64 Allocations = 0;
		u64 Frees = 0;
		u64 CounterTicks = 0; /**< Hardware counter delta for precise samples, zero for ordinary samples. */
		u32 Depth = 0; /**< A thread interval has depth zero. */
	};

	/** All samples of one command buffer, available only after the device has completed its timestamp queries. */
	struct GpuTraceSample
	{
		GpuTraceSample(const ProfilerString& name, TShared<const GpuProfilerResults> results)
			: Name(name), Results(std::move(results)) { }

		ProfilerString Name;
		TShared<const GpuProfilerResults> Results;
	};

	/** Independent measurements in bytes. The ranges may overlap and must not be added together. */
	struct MemoryTraceSample
	{
		MemoryTraceSample() = default;

		/** Returns current process and allocator usage, without querying any GPU. */
		static B3D_EXPORT MemoryTraceSample Capture();

		u64 AllocatorBytes = 0; /**< Live engine heap storage, including pool and arena backing blocks. */
		TOptional<u64> ResidentBytes; /**< Physical memory used by the process, including any shared GPU allocations counted by the OS. */
		TOptional<u64> GpuMemoryBytes; /**< Primary GPU memory if reported by the backend. */
	};

	/** An event in the process timeline. Intervals carry their start time, even when delivered in a later batch. */
	struct TraceEvent
	{
		TraceEvent() = default;

		template<class Sample>
		TraceEvent(u64 timestamp, u64 threadId, u64 frame, Sample&& sample)
			: Timestamp(timestamp), ThreadId(threadId), Frame(frame), Data(std::forward<Sample>(sample)) { }

		u64 Timestamp = 0; /**< Monotonic nanoseconds, in the same time domain as GetTraceTimestamp(). */
		u64 ThreadId = 0; /**< Originating thread, including for deferred GPU results. */
		u64 Frame = 0; /**< Application frame at recording time. Zero during startup or for unframed events. */
		std::variant<CpuTraceSample, GpuTraceSample, MemoryTraceSample, LogEntry> Data;
	};

	/** Receives the same ordered batches as every other registered consumer. */
	class ITraceConsumer
	{
	public:
		virtual ~ITraceConsumer() = default;

		/**
		 * Receives events in timestamp order within this batch, on the collection thread. The view expires on return.
		 * Avoid blocking and do not change consumer registration from this callback.
		 */
		virtual void Consume(TArrayView<const TraceEvent> events) = 0;
	};

	/** Collects CPU, GPU, memory and log events while at least one consumer is registered. */
	class Trace : public Module<Trace>
	{
	public:
		B3D_EXPORT Trace();
		B3D_EXPORT ~Trace() override;

		/** Starts delivery of subsequent batches. Register and remove consumers on the main thread. */
		B3D_EXPORT void AddConsumer(const TShared<ITraceConsumer>& consumer);

		/** Stops delivery and waits for any ongoing callback to return. */
		B3D_EXPORT void RemoveConsumer(const TShared<ITraceConsumer>& consumer);

		/** Waits for events already published to reach all current consumers. Do not call from a consumer. */
		B3D_EXPORT void Flush();

		/** Returns whether samples are currently being collected. Thread safe. */
		bool IsRecording() const { return mRecording.load(std::memory_order_relaxed); }

		/** @name Internal
		 *  @{
		 */

		/** Publishes a completed event from any thread. */
		B3D_EXPORT void Record(TraceEvent event);

		/** Sets the frame used by producers that start work on the application thread. */
		void SetFrame(u64 frame) { mFrame.store(frame, std::memory_order_relaxed); }

		/** Returns the most recently started application frame. */
		u64 GetFrame() const { return mFrame.load(std::memory_order_relaxed); }

		/** @} */

	private:
		std::atomic<bool> mRecording{false};
		std::atomic<u64> mFrame{0};
		HEvent mLogConnection;
		HEvent mFatalConnection;
		std::atomic<u64> mCollectorThread{0};
		TThreadEventQueue<TraceEvent, ProfilerAllocatorTag> mEvents;
		Vector<TShared<ITraceConsumer>> mConsumers;
		Mutex mMutex;
		ConditionVariable mWake;
		TUnique<Thread> mWorker;
		bool mStopping = false;
		u64 mFlushRequested = 0;
		u64 mFlushCompleted = 0;
	};

	/** Returns the process trace collector. */
	B3D_EXPORT Trace& GetTrace();
} // namespace b3d
#endif // B3D_PROFILING_ENABLED
