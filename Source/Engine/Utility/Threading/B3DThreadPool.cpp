//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Threading/B3DThreadPool.h"

#include "B3DThread.h"
#include "Debug/B3DDebug.h"

#if B3D_PLATFORM_WIN32
#	include "windows.h"

#	if B3D_COMPILER_MSVC
// disable: nonstandard extension used: 'X' uses SEH and 'Y' has destructor
// We don't care about this as any exception is meant to crash the program.
#		pragma warning(disable : 4509)
#	endif // B3D_COMPILER_MSVC

#endif // B3D_PLATFORM_WIN32

using namespace b3d;

#if B3D_PLATFORM_WIN32
static void RunWorkerMethod(const std::function<void()>& function)
{
	__try
	{
		function();
	}
	__except(GetCrashHandler().ReportCrash(GetExceptionInformation()))
	{
		PlatformUtility::Terminate(true);
	}
}
#endif

// Handles keep the completion counter alive independently of the OS thread.
struct PooledThread::State
{
	Mutex JobMutex;
	ConditionVariable Finished;
	u64 CompletedJobId = 0;
};

bool PooledThread::IsComplete() const
{
	if(!mState)
		return true;

	Lock lock(mState->JobMutex);
	return mState->CompletedJobId >= mJobId;
}

void PooledThread::BlockUntilComplete() const
{
	if(!mState)
		return;

	Lock lock(mState->JobMutex);

	while(mState->CompletedJobId < mJobId)
		mState->Finished.wait(lock);
}

/** Executes one job at a time. A stop request also drains a job that has been assigned but has yet to start. */
struct ThreadPool::Worker
{
	Worker(const String& name, ThreadCallback onThreadStarted, ThreadCallback onThreadEnded)
		: Completion(B3DMakeShared<PooledThread::State>())
	{
		WorkerThread = Thread([this, name, onThreadStarted, onThreadEnded]
		{
			onThreadStarted(name);

			while(true)
			{
				{
					std::function<void()> fnWork;
					{
						Lock lock(Completion->JobMutex);

						while(!Stopping && AssignedJobId == Completion->CompletedJobId)
							Ready.wait(lock);

						// If above loop exited due to a stop request, exit, unless there's a new job assigned, in which case finish it
						if(AssignedJobId == Completion->CompletedJobId)
							break;

						fnWork = std::move(Work);
					}

					AutoreleasePoolScope autoreleasePool;
#if B3D_PLATFORM_WIN32
					RunWorkerMethod(fnWork);
#else
					fnWork();
#endif
				}

				// Release the callable and its captures before publishing completion to every waiter.
				Lock lock(Completion->JobMutex);

				IdleSince = std::time(nullptr);
				Completion->CompletedJobId = AssignedJobId;
				Completion->Finished.notify_all();
			}

			onThreadEnded(Name);
		});
	}

	~Worker()
	{
		{
			Lock lock(Completion->JobMutex);
			Stopping = true;
		}

		Ready.notify_one();
		WorkerThread.WaitUntilComplete();
	}

	/** The pool lock prevents another caller from assigning work between the idle check and dispatch. */
	bool IsIdle() const
	{
		Lock lock(Completion->JobMutex);
		return AssignedJobId == Completion->CompletedJobId;
	}

	TShared<PooledThread::State> Completion;
	ConditionVariable Ready;
	u64 AssignedJobId = 0;
	bool Stopping = false;
	time_t IdleSince = 0;
	String Name;
	std::function<void()> Work;
	Thread WorkerThread;
};

ThreadPool::ThreadPool(u32 threadCapacity, u32 idleTimeout, ThreadCallback onThreadStarted, ThreadCallback onThreadEnded)
	: mDefaultCapacity(threadCapacity), mIdleTimeout(idleTimeout), mOnThreadStarted(onThreadStarted), mOnThreadEnded(onThreadEnded)
{ }

ThreadPool::~ThreadPool()
{
	StopAll();
}

PooledThread ThreadPool::Run(const String& name, std::function<void()> workerMethod)
{
	B3D_ASSERT(workerMethod);

	constexpr u32 kCleanupInterval = 32;
	Lock lock(mMutex);

	if(++mJobsSinceCleanup == kCleanupInterval)
	{
		lock.unlock();
		ClearUnused();
		lock.lock();
	}

	const auto iterWorker = std::find_if(mWorkers.begin(), mWorkers.end(), [](const TUnique<Worker>& worker) { return worker->IsIdle(); });
	Worker& worker = iterWorker != mWorkers.end() ? **iterWorker : *mWorkers.emplace_back(B3DMakeUnique<Worker>(name, mOnThreadStarted, mOnThreadEnded));

	{
		Lock jobLock(worker.Completion->JobMutex);

		worker.Name = name;
		worker.Work = std::move(workerMethod);
		++worker.AssignedJobId;
	}

	worker.Ready.notify_one();

	return PooledThread(worker.Completion, worker.AssignedJobId);
}

void ThreadPool::StopAll()
{
	Vector<TUnique<Worker>> workers;
	while(true)
	{
		{
			Lock lock(mMutex);
			if(mWorkers.empty())
				return;

			workers.swap(mWorkers);
		}

		// Join outside the lock. A running job can call Run(), so check for new workers after each join pass.
		workers.clear();
	}
}

void ThreadPool::ClearUnused()
{
	TInlineArray<TUnique<Worker>, 4> retired;
	Lock lock(mMutex);
	mJobsSinceCleanup = 0;

	if(mWorkers.size() <= mDefaultCapacity)
		return;

	u32 idleCount = 0;
	const time_t now = std::time(nullptr);

	for(TUnique<Worker>& worker : mWorkers)
	{
		Lock jobLock(worker->Completion->JobMutex);
		if(worker->AssignedJobId != worker->Completion->CompletedJobId)
			continue;

		if(idleCount < mDefaultCapacity && now - worker->IdleSince < mIdleTimeout)
			++idleCount;
		else
			retired.Add(std::move(worker));
	}

	mWorkers.erase(std::remove(mWorkers.begin(), mWorkers.end(), nullptr), mWorkers.end());
}

u32 ThreadPool::GetActiveCount() const
{
	Lock lock(mMutex);
	return (u32)std::count_if(mWorkers.begin(), mWorkers.end(), [](const TUnique<Worker>& worker) { return !worker->IsIdle(); });
}

u32 ThreadPool::GetAllocatedCount() const
{
	Lock lock(mMutex);
	return (u32)mWorkers.size();
}
