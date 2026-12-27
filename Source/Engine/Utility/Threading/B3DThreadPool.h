//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DUtilityPrerequisites.h"
#include "Utility/B3DModule.h"

namespace b3d
{
	/** @addtogroup Threading
	 *  @{
	 */

	/**
	 * Handle to a single job submitted to ThreadPool::Run(). Copies refer to the same job. They remain valid after
	 * the worker takes another job or the pool shuts down. Dropping the handle does not cancel the job.
	 */
	class PooledThread
	{
	public:
		/** Creates an empty handle that is already complete. */
		PooledThread() = default;

		/** Returns true if the job has finished or the handle is empty. Thread safe. */
		B3D_EXPORT bool IsComplete() const;

		/**
		 * Blocks the calling OS thread until this job finishes. Multiple threads may wait for the same job.
		 * From a scheduler task, use RunBlockingCallAsYieldable() to run a blocking call while the fiber yields.
		 */
		B3D_EXPORT void BlockUntilComplete() const;

	private:
		friend class ThreadPool;
		struct State;

		PooledThread(const TShared<State>& state, u64 jobId)
			: mState(state), mJobId(jobId)
		{ }

		TShared<State> mState;
		u64 mJobId = 0;
	};

	/** Runs jobs on reusable OS threads. A new worker is created when all existing workers are busy. */
	class ThreadPool : public Module<ThreadPool>
	{
	public:
		B3D_EXPORT ~ThreadPool() override;

		/**
		 * Runs @p workerMethod on a pooled thread identified by @p name. The returned handle waits for this job only.
		 * The worker can run another job as soon as this one finishes, even if the handle is still in use.
		 *
		 * @note Thread safe. The callable must be nonempty.
		 */
		B3D_EXPORT PooledThread Run(const String& name, std::function<void()> workerMethod);

		/**
		 * Waits for all jobs, including those submitted during shutdown, and joins their workers.
		 * Do not call from a job running in this pool.
		 */
		B3D_EXPORT void StopAll();

		/** Releases excess idle workers. */
		B3D_EXPORT void ClearUnused();

		/** Returns the number of workers with unfinished jobs. */
		B3D_EXPORT u32 GetActiveCount() const;

		/** Returns the total number of workers, including idle ones. */
		B3D_EXPORT u32 GetAllocatedCount() const;

	protected:
		using ThreadCallback = void (*)(const String&);

		B3D_EXPORT ThreadPool(u32 threadCapacity, u32 idleTimeout, ThreadCallback onThreadStarted, ThreadCallback onThreadEnded);

	private:
		struct Worker;

		u32 mDefaultCapacity;
		u32 mIdleTimeout;
		ThreadCallback mOnThreadStarted;
		ThreadCallback mOnThreadEnded;

		mutable Mutex mMutex;
		Vector<TUnique<Worker>> mWorkers;
		u32 mJobsSinceCleanup = 0;
	};

	/** Default thread pool policy with no startup or shutdown work. */
	class ThreadNoPolicy
	{
	public:
		static void OnThreadStarted(const String& name) {}
		static void OnThreadEnded(const String& name) {}
	};

	/**
	 * Thread pool that calls the static methods ThreadPolicy::OnThreadStarted and ThreadPolicy::OnThreadEnded
	 * once per worker, on that worker's thread.
	 */
	template <class ThreadPolicy = ThreadNoPolicy>
	class TThreadPool : public ThreadPool
	{
	public:
		/**
		 * @param threadCapacity	Number of idle threads to keep available for reuse.
		 * @param idleTimeout		Idle time in seconds after which a worker is eligible for cleanup.
		 */
		TThreadPool(u32 threadCapacity, u32 idleTimeout = 60)
			: ThreadPool(threadCapacity, idleTimeout, ThreadPolicy::OnThreadStarted, ThreadPolicy::OnThreadEnded)
		{ }
	};

	/** @} */
} // namespace b3d
