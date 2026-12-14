//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Private/Linux/B3DLinuxFileDataStream.h"

#include "Debug/B3DDebug.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <cstring>

using namespace b3d;

namespace
{
	/** Maximum number of in-flight chunks for the entire process. */
	constexpr u32 kRingQueueDepth = 256;

	/** Maximum size for direct reads and ring submissions. The reaper chains larger requests across CQEs. */
	constexpr u32 kReadChunkBytes = 16 * 1024 * 1024;

	/** Sentinel user_data for the eventfd-poll SQE so the reaper can distinguish wake-ups from actual chunk completions. */
	constexpr u64 kEventFdSentinel = 1ull;

	/**
	 * io_uring_wait_cqe failure log throttle: log at counts 1, 10, 100; after this many consecutive failures the
	 * reaper gives up and exits to avoid wedging the process in an infinite log-spew loop.
	 */
	constexpr u32 kWaitFailureGiveUp = 1000;
}

// ************************************************************************************************************************
// LinuxFileIOManager
// ************************************************************************************************************************

void LinuxFileIOManager::OnStartUp()
{
	// Bring up the ring. Any failure here leaves IsRunning() == false
	const int ringErr = ::io_uring_queue_init(kRingQueueDepth, &mRing, 0);
	if(ringErr < 0)
	{
		B3D_LOG(Warning, LogFileSystem, "Failed to initialize the shared io_uring instance (error {0}). Linux async file reads will fall back to synchronous I/O.", String(strerror(-ringErr)));
		return;
	}

	mEventFd = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	if(mEventFd < 0)
	{
		B3D_LOG(Warning, LogFileSystem, "Failed to create the shared io_uring eventfd (error {0}). Linux async file reads will fall back to synchronous I/O.", String(strerror(errno)));
		::io_uring_queue_exit(&mRing);
		return;
	}

	// Arm the eventfd poll before spawning the reaper so the very first RequestRead() can wake it. The sentinel
	// user_data lets the reaper distinguish wake-ups from chunk completions; the reaper re-arms the poll after each
	// wake.
	struct io_uring_sqe* sqe = ::io_uring_get_sqe(&mRing);
	if(sqe == nullptr)
	{
		B3D_LOG(Warning, LogFileSystem, "Failed to obtain initial SQE for the shared io_uring. Linux async file reads will fall back to synchronous I/O.");
		::close(mEventFd);
		mEventFd = -1;
		::io_uring_queue_exit(&mRing);
		return;
	}

	::io_uring_prep_poll_add(sqe, mEventFd, POLLIN);
	::io_uring_sqe_set_data(sqe, (void*)kEventFdSentinel);

	// liburing returns negative errno directly; do not consult the global errno.
	const int submitRet = ::io_uring_submit(&mRing);
	if(submitRet < 0)
	{
		B3D_LOG(Warning, LogFileSystem, "Failed to submit initial eventfd poll for the shared io_uring (error {0}). Linux async file reads will fall back to synchronous I/O.", String(strerror(-submitRet)));
		::close(mEventFd);
		mEventFd = -1;
		::io_uring_queue_exit(&mRing);
		return;
	}

	mReaper = Thread([this] { ReaperThreadMain(); });
	mRunning.store(true, std::memory_order_release);
}

void LinuxFileIOManager::OnShutDown()
{
	if(!mRunning.load(std::memory_order_acquire))
		return; // OnStartUp() failed; nothing to tear down.

	// Stop accepting new submissions and wake the reaper. The reaper drains any pending queue (failing each request),
	// waits for in-flight CQEs to come back from the kernel, then exits its loop. mRunning flips to false here so any
	// late RequestRead() callers fail their op inline rather than wedging on the joined reaper thread.
	mStopping.store(true, std::memory_order_release);
	mRunning.store(false, std::memory_order_release);

	const uint64_t one = 1;
	if(::write(mEventFd, &one, sizeof(one)) != (ssize_t)sizeof(one))
	{
		if(errno != EAGAIN)
			B3D_LOG(Warning, LogFileSystem, "Failed to signal shutdown to the shared io_uring reaper (error {0}).", String(strerror(errno)));
	}

	mReaper.WaitUntilComplete();

	::io_uring_queue_exit(&mRing);
	::close(mEventFd);
	mEventFd = -1;
}

LinuxFileIOManager::AsyncReadOperation::AsyncReadOperation(const ReadSource& source, u64 offset, size_t byteCount, void* destination, const TAsyncOp<TShared<MemoryDataStream>>& operation)
	: FileReadRequest(offset, byteCount, destination, source.SectorSize, source.BufferAlignment),
	  Stream(source.Stream), FileDescriptor(source.FileDescriptor), Op(operation)
{ }

void LinuxFileIOManager::RequestRead(const ReadSource& source, u64 offset, size_t byteCount, void* destination, const TAsyncOp<TShared<MemoryDataStream>>& op)
{
	AsyncReadOperation* operation;
	{
		Lock lock(mOperationMutex);
		operation = mOperationPool.Allocate(source, offset, byteCount, destination, op);
	}

	// Check for shutdown under the same lock as the reaper's exit check. The stream may have checked IsRunning()
	// before shutdown began, so a late request must complete inline to let Close() drain.
	{
		Lock lock(mSubmitMutex);
		if(mStopping.load(std::memory_order_acquire))
		{
			lock.unlock();
			FinalizeOperation(operation, false);
			return;
		}

		mPending.push_back(operation);
	}

	const uint64_t one = 1;
	if(::write(mEventFd, &one, sizeof(one)) != (ssize_t)sizeof(one))
	{
		// EAGAIN means the eventfd counter is saturated, which still wakes the reaper - prior writes haven't been
		// drained yet. Any other error here is unexpected; the request stays queued and will be picked up on the next
		// wake.
		if(errno != EAGAIN)
			B3D_LOG(Warning, LogFileSystem, "Failed to signal eventfd for an asynchronous read (error {0}).", String(strerror(errno)));
	}
}

void LinuxFileIOManager::ReaperThreadMain()
{
	Thread::SetName("io_uring reaper");

	// Reaper-local in-flight counter. Tracks SQEs the reaper has posted that have not yet had their final CQE arrive
	// (counting chunk-chained submissions for a single request as one in-flight slot, since the CQE for chunk N posts
	// the SQE for chunk N+1 from this same thread). Only the reaper touches this; no atomic needed.
	u32 inFlightCount = 0;

	while(true)
	{
		// Exit when shutdown is in progress, the pending queue is drained, and every SQE we ever posted has had its
		// CQE reaped. Without all three the ring still has work to do and tearing it down would orphan kernel writes.
		{
			Lock lock(mSubmitMutex);
			if(mStopping.load(std::memory_order_acquire) && mPending.empty() && inFlightCount == 0)
				break;
		}

		struct io_uring_cqe* cqe = nullptr;
		const int waitErr = ::io_uring_wait_cqe(&mRing, &cqe);
		if(waitErr < 0)
		{
			if(waitErr == -EINTR)
			{
				// Signal-interrupted; not a real failure. Don't trip the throttle counter.
				continue;
			}

			// Throttled logging: 1, 10, 100. After kWaitFailureGiveUp consecutive failures the ring is wedged;
			// flip mStopping ourselves so the exit condition catches and we tear down rather than spinning in here.
			mWaitFailureCount++;
			if(mWaitFailureCount == 1 || mWaitFailureCount == 10 || mWaitFailureCount == 100)
				B3D_LOG(Warning, LogFileSystem, "io_uring_wait_cqe failed for the shared ring (error {0}, occurrence {1}).", String(strerror(-waitErr)), mWaitFailureCount);

			if(mWaitFailureCount >= kWaitFailureGiveUp)
			{
				B3D_LOG(Error, LogFileSystem, "io_uring_wait_cqe failed {0} consecutive times; giving up on the shared ring.", mWaitFailureCount);
				mStopping.store(true, std::memory_order_release);
				mRunning.store(false, std::memory_order_release);
			}
			continue;
		}

		mWaitFailureCount = 0;

		void* userData = ::io_uring_cqe_get_data(cqe);
		const int32_t res = cqe->res;

		if((u64)userData == kEventFdSentinel)
		{
			// Drain the eventfd counter so subsequent writes can re-arm the poll. Multiple writes coalesce into one
			// counter value, so one read is always sufficient.
			uint64_t counter = 0;
			const ssize_t drainRet = ::read(mEventFd, &counter, sizeof(counter));
			if(drainRet < 0 && errno != EAGAIN)
				B3D_LOG(Warning, LogFileSystem, "Failed to drain the shared io_uring eventfd (error {0}).", String(strerror(errno)));

			// Swap the pending vector with our reaper-local buffer under the lock, then iterate unlocked - SubmitChunk
			// and io_uring_submit can be slow and there's no reason to hold the caller-facing mutex while they run.
			// Both vectors retain capacity across wakes, so after the first growth this swap+drain pair allocates
			// nothing.
			B3D_ASSERT(mReadyOperations.empty()); // Previous iteration ended with clear(); must be empty before swap.
			{
				Lock lock(mSubmitMutex);
				mReadyOperations.swap(mPending);
			}

			const bool stopping = mStopping.load(std::memory_order_acquire);
			for(AsyncReadOperation* operation : mReadyOperations)
			{
				if(stopping)
				{
					// Manager going away: fail the operation inline so the stream's outstanding counter rebalances.
					FinalizeOperation(operation, false);
				}
				else if(SubmitChunk(operation))
				{
					inFlightCount++;
				}
				// SubmitChunk already finalized on failure; nothing more to do.
			}
			mReadyOperations.clear(); // Preserves capacity for the next wake.

			// Re-arm the eventfd poll so subsequent RequestRead() calls can wake us. Even during shutdown we re-arm:
			// the exit condition handles termination cleanly once everything drains, and the SQE is freed by
			// io_uring_queue_exit() in OnShutDown().
			struct io_uring_sqe* pollSqe = ::io_uring_get_sqe(&mRing);
			if(pollSqe == nullptr)
			{
				::io_uring_submit(&mRing);
				pollSqe = ::io_uring_get_sqe(&mRing);
			}

			if(pollSqe != nullptr)
			{
				::io_uring_prep_poll_add(pollSqe, mEventFd, POLLIN);
				::io_uring_sqe_set_data(pollSqe, (void*)kEventFdSentinel);
				const int rearmRet = ::io_uring_submit(&mRing);
				if(rearmRet < 0)
					B3D_LOG(Error, LogFileSystem, "Failed to submit eventfd poll re-arm on the shared ring (error {0}). Subsequent RequestRead() wake-ups may be delayed until an in-flight read completes.", String(strerror(-rearmRet)));
			}
			else
			{
				B3D_LOG(Error, LogFileSystem, "Failed to obtain SQE for eventfd poll re-arm on the shared ring. Subsequent RequestRead() wake-ups may be delayed until an in-flight read completes.");
			}
		}
		else
		{
			AsyncReadOperation* operation = static_cast<AsyncReadOperation*>(userData);

			if(res < 0)
			{
				// Negative result is a kernel error. The bytes already accumulated from prior chunks are discarded
				// to match the Win32 behaviour where any in-flight failure aborts the whole operation.
				B3D_LOG(Warning, LogFileSystem, "Asynchronous read failed (error {0}).", String(strerror(-res)));
				FinalizeOperation(operation, false);
				inFlightCount--;
			}
			else if(operation->CompleteChunk((size_t)res))
			{
				// Chain the next chunk. SubmitChunk reuses the same in-flight slot (the SQE we just had a CQE
				// for is being replaced); on submit failure it finalizes the operation and we drop the slot.
				if(!SubmitChunk(operation))
					inFlightCount--;
			}
			else
			{
				// A short read at EOF finishes with whatever we have.
				FinalizeOperation(operation, true);
				inFlightCount--;
			}
		}

		::io_uring_cqe_seen(&mRing, cqe);
	}
}

bool LinuxFileIOManager::SubmitChunk(AsyncReadOperation* operation)
{
	if(!operation->PrepareChunk(kReadChunkBytes))
	{
		B3D_LOG(Error, LogFileSystem, "Failed to allocate a buffer for an asynchronous read.");
		FinalizeOperation(operation, false);
		return false;
	}

	// Only the reaper touches the SQ, so a null SQE here means the queue genuinely filled up. Flush what we have and
	// retry; rare enough that the extra syscall is negligible.
	struct io_uring_sqe* sqe = ::io_uring_get_sqe(&mRing);
	if(sqe == nullptr)
	{
		const int flushRet = ::io_uring_submit(&mRing);
		if(flushRet < 0)
		{
			B3D_LOG(Warning, LogFileSystem, "io_uring_submit failed while flushing for the shared ring (error {0}).", String(strerror(-flushRet)));
			FinalizeOperation(operation, false);
			return false;
		}

		sqe = ::io_uring_get_sqe(&mRing);
		if(sqe == nullptr)
		{
			B3D_LOG(Warning, LogFileSystem, "io_uring submission queue exhausted on the shared ring.");
			FinalizeOperation(operation, false);
			return false;
		}
	}

	::io_uring_prep_read(sqe, operation->FileDescriptor, operation->GetChunkBuffer(), operation->GetChunkSize(), operation->GetChunkOffset());
	::io_uring_sqe_set_data(sqe, operation);

	// liburing returns negative errno directly on failure - don't consult the global errno.
	const int submitRet = ::io_uring_submit(&mRing);
	if(submitRet < 0)
	{
		B3D_LOG(Warning, LogFileSystem, "io_uring_submit failed on the shared ring (error {0}).", String(strerror(-submitRet)));
		FinalizeOperation(operation, false);
		return false;
	}

	return true;
}

void LinuxFileIOManager::FinalizeOperation(AsyncReadOperation* operation, bool succeeded)
{
	TShared<MemoryDataStream> result;
	if(succeeded)
		result = operation->TakeResult();

	operation->Op.CompleteOperation(result);

	// Tell the owning stream the read finalized before the operation is recycled - the stream uses this signal to
	// decrement its per-stream outstanding count and wake any Close()-side drain.
	operation->Stream.OnAsyncReadComplete();

	// Releasing destructs the operation, dropping its AsyncOp and any remaining buffers.
	Lock lock(mOperationMutex);
	mOperationPool.Release(operation);
}

// ************************************************************************************************************************
// LinuxFileDataStream
// ************************************************************************************************************************

LinuxFileDataStream::LinuxFileDataStream(const Path& path, FileAccessFlags access)
	: UnixFileDataStream(path, access)
{ }

LinuxFileDataStream::~LinuxFileDataStream()
{
	LinuxFileDataStream::Close();
}

bool LinuxFileDataStream::LockDescriptor(int fileDescriptor) const
{
	if(!UnixFileDataStream::LockDescriptor(fileDescriptor))
		return false;

	// A reader without Shared must also exclude shared writers. Lock the entire range for these readers
	// (zero length includes future growth) and a distinct byte per shared writer so writers can coexist.
	// These advisory locks can extend past EOF without changing the file and last until the descriptor closes.
	const bool writer = IsWriteable();
	const bool shared = mAccess.IsSet(FileAccessFlag::Shared);
	if((!writer && !shared) || (writer && shared))
	{
		struct flock range{};
		range.l_whence = SEEK_SET;
		range.l_type = writer ? F_WRLCK : F_RDLCK;
		if(writer)
		{
			range.l_start = ((off_t)::getpid() << 32) | fileDescriptor;
			range.l_len = 1;
		}

		if(::fcntl(fileDescriptor, F_OFD_SETLK, &range) != 0)
		{
			B3D_LOG(Error, LogFileSystem, "Failed to acquire file lock for '{0}' (error {1}).", mPath, String(strerror(errno)));
			return false;
		}
	}

	return true;
}

bool LinuxFileDataStream::Open()
{
	const bool unbuffered = mAccess.IsSet(FileAccessFlag::Unbuffered);
	if(unbuffered && (!IsReadable() || IsWriteable() || mAccess.IsSet(FileAccessFlag::Shared)))
	{
		B3D_LOG(Error, LogFileSystem, "Unbuffered file access requires Read without Write or Shared for file '{0}'.", mPath);
		return false;
	}

	if(!OpenDescriptor(unbuffered ? O_DIRECT : 0))
		return false;

	mClosed = false;

	// Query size and both direct I/O alignments together when the kernel supports it.
	bool haveAlignment = false;
#if defined(STATX_DIOALIGN)
	if(unbuffered)
	{
		unsigned int mask = STATX_SIZE | STATX_DIOALIGN;
#if defined(STATX_DIO_READ_ALIGN)
		mask |= STATX_DIO_READ_ALIGN;
#endif
		struct statx information{};
		if(::statx(mFd, "", AT_EMPTY_PATH, mask, &information) == 0 && (information.stx_mask & STATX_SIZE) && (information.stx_mask & STATX_DIOALIGN))
		{
			// A reported zero means the file doesn't support direct I/O.
			mSize = (size_t)information.stx_size;
			mSectorSize = information.stx_dio_offset_align;
			mBufferAlignment = information.stx_dio_mem_align;
#if defined(STATX_DIO_READ_ALIGN)
			if((information.stx_mask & STATX_DIO_READ_ALIGN) && information.stx_dio_read_offset_align != 0)
				mSectorSize = information.stx_dio_read_offset_align;
#endif
			haveAlignment = true;
		}
	}
#endif

	if(!haveAlignment)
	{
		struct stat information{};
		if(::fstat(mFd, &information) != 0)
		{
			B3D_LOG(Error, LogFileSystem, "Failed to query file '{0}' (error {1}).", mPath, String(strerror(errno)));
			Close();
			return false;
		}

		mSize = (size_t)information.st_size;

		// Older kernels and some filesystems don't report alignment. Keep O_DIRECT and use a conservative
		// alignment of at least one filesystem block and at least 4 KiB.
		if(unbuffered)
			mSectorSize = mBufferAlignment = std::max<size_t>(4096, information.st_blksize);
	}

	if(!mSectorSize || !mBufferAlignment || !Bitwise::IsPow2(mSectorSize) || !Bitwise::IsPow2(mBufferAlignment) || mSectorSize > FileReadRequest::kMaxScratchSize || kReadChunkBytes % mBufferAlignment != 0)
	{
		B3D_LOG(Error, LogFileSystem, "Unsupported unbuffered read alignment for file '{0}' (sector size {1}, buffer alignment {2}).", mPath, mSectorSize, mBufferAlignment);
		Close();
		return false;
	}

	if(!unbuffered && !mAccess.IsSet(FileAccessFlag::Async))
		return true;

	mAsyncReady = Module<LinuxFileIOManager>::IsStarted() && LinuxFileIOManager::Instance().IsRunning();
	if(!mAsyncReady)
		B3D_LOG(Warning, LogFileSystem, "Async backend not available for file '{0}'. Falling back to synchronous reads.", mPath);

	return true;
}

size_t LinuxFileDataStream::Read(void* outData, size_t byteCount) const
{
	if(!mAccess.IsSet(FileAccessFlag::Unbuffered))
		return UnixFileDataStream::Read(outData, byteCount);

	if(!B3D_ENSURE(mFd >= 0) || byteCount == 0 || !B3D_ENSURE(outData != nullptr))
		return 0;

	const size_t readSize = mCursor < mSize ? std::min(byteCount, mSize - (size_t)mCursor) : 0;
	FileReadRequest request(mCursor, readSize, outData, mSectorSize, mBufferAlignment);
	ReadDirect(request);

	mCursor += request.GetBytesRead();
	if(request.GetBytesRead() < byteCount)
		mEof = true;

	return request.GetBytesRead();
}

bool LinuxFileDataStream::ReadDirect(FileReadRequest& request) const
{
	while(request.GetBytesRead() < request.GetTotalByteCount())
	{
		if(!request.PrepareChunk(kReadChunkBytes))
		{
			B3D_LOG(Error, LogFileSystem, "Failed to allocate a read buffer for file '{0}'.", mPath);
			return false;
		}

		const ssize_t bytesRead = ::pread(mFd, request.GetChunkBuffer(), request.GetChunkSize(), (off_t)request.GetChunkOffset());
		if(bytesRead < 0)
		{
			if(errno == EINTR)
				continue;

			B3D_LOG(Error, LogFileSystem, "Error while reading from file '{0}' (error {1}).", mPath, String(strerror(errno)));
			return false;
		}

		if(!request.CompleteChunk((size_t)bytesRead))
			break;
	}

	return true;
}

TAsyncOp<TShared<MemoryDataStream>> LinuxFileDataStream::ReadAsync(u64 offset, size_t byteCount, TOptional<DataRange> userSuppliedMemory)
{
	// Buffered streams without an async backend use the synchronous default implementation.
	if(!mAsyncReady && !mAccess.IsSet(FileAccessFlag::Unbuffered))
		return UnixFileDataStream::ReadAsync(offset, byteCount, userSuppliedMemory);

	TAsyncOp<TShared<MemoryDataStream>> op;
	const size_t totalByteCount = offset < mSize ? std::min(byteCount, mSize - (size_t)offset) : 0;
	if(totalByteCount == 0)
	{
		op.CompleteOperation(B3DMakeShared<MemoryDataStream>());
		return op;
	}

	void* destination = nullptr;
	if(userSuppliedMemory.has_value())
	{
		if(!FileReadRequest::CanReadInto(*userSuppliedMemory, totalByteCount))
		{
			op.CompleteOperation(nullptr);
			return op;
		}

		destination = userSuppliedMemory->Data;
	}

	// io_uring may be disabled by the host. Keep the read positioned and unbuffered in that case.
	if(!mAsyncReady)
	{
		FileReadRequest request(offset, totalByteCount, destination, mSectorSize, mBufferAlignment);
		if(mFd >= 0 && ReadDirect(request))
			op.CompleteOperation(request.TakeResult());
		else
			op.CompleteOperation(nullptr);

		return op;
	}

	{
		Lock lock(mAsyncMutex);
		if(mClosed || mFd < 0)
		{
			op.CompleteOperation(nullptr);
			return op;
		}

		mOutstandingReads++;
	}

	const LinuxFileIOManager::ReadSource source(*this, mFd, mSectorSize, mBufferAlignment);
	LinuxFileIOManager::Instance().RequestRead(source, offset, totalByteCount, destination, op);
	return op;
}

void LinuxFileDataStream::OnAsyncReadComplete()
{
	// Called from the LinuxFileIOManager reaper after a request the stream submitted has finalized. Decrements the
	// per-stream outstanding count and wakes the Close()-side drain.
	Lock lock(mAsyncMutex);
	B3D_ASSERT(mOutstandingReads > 0);
	mOutstandingReads--;

	if(mOutstandingReads == 0)
		mAllReadsComplete.notify_all();
}

TShared<DataStream> LinuxFileDataStream::Clone(bool /*copyData*/) const
{
	TShared<LinuxFileDataStream> clone = B3DMakeShared<LinuxFileDataStream>(mPath, mAccess);

	// A writable clone stays closed, as opening it would truncate the file this stream is still writing
	if(!mAccess.IsSet(FileAccessFlag::Write))
		clone->Open();

	return clone;
}

bool LinuxFileDataStream::Close()
{
	{
		Lock lock(mAsyncMutex);
		if(mClosed)
			return UnixFileDataStream::Close();

		mClosed = true;
	}

	if(mAsyncReady)
	{
		// Block until every in-flight read finalizes via OnAsyncReadComplete(). In-flight kernel reads complete
		// naturally; cancelling them with IORING_OP_ASYNC_CANCEL is possible but adds complexity for what is
		// typically a millisecond-scale wait. Outstanding operations keep the descriptor alive across all their chunks.
		Lock lock(mAsyncMutex);
		mAllReadsComplete.wait(lock, [this] { return mOutstandingReads == 0; });
		mAsyncReady = false;
	}

	return UnixFileDataStream::Close();
}
