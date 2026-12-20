//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Private/MacOS/B3DMacOSFileDataStream.h"

#include "FileSystem/B3DDataStream.h"
#include "Private/FileSystem/B3DFileReadRequest.h"
#include "Debug/B3DDebug.h"

#include <cstring>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

using namespace b3d;

struct MacOSFileDataStream::AsyncReadRequest
{
	void* Buffer = nullptr;
	bool OwnsBuffer = false;
	size_t BytesRead = 0; /**< Bytes returned by pread or accumulated across dispatch_io callbacks. */
	TAsyncOp<TShared<MemoryDataStream>> Op;
};

MacOSFileDataStream::MacOSFileDataStream(const Path& path, FileAccessFlags access)
	: UnixFileDataStream(path, access)
{ }

MacOSFileDataStream::~MacOSFileDataStream()
{
	MacOSFileDataStream::Close();
}

bool MacOSFileDataStream::LockDescriptor(int fileDescriptor) const
{
	// On Darwin, flock and byte-range locks conflict with each other. A whole-file lock on a Shared
	// stream would block shared writers, so only reserve that stream's byte in the file.
	if(mAccess.IsSet(FileAccessFlag::Shared))
		return LockSharingRange(fileDescriptor);

	return UnixFileDataStream::LockDescriptor(fileDescriptor);
}

bool MacOSFileDataStream::Open()
{
	if(!UnixFileDataStream::Open())
		return false;

	mClosed = false;
	if(mAccess.IsSet(FileAccessFlag::Unbuffered))
	{
		// F_NOCACHE applies to every read on this descriptor. Darwin handles unaligned ranges and buffers.
		if(::fcntl(mFd, F_NOCACHE, 1) != 0)
		{
			B3D_LOG(Error, LogFileSystem, "Failed to disable caching for file '{0}' (error {1}).", mPath, String(strerror(errno)));
			Close();
			return false;
		}

		return true;
	}

	if(!mAccess.IsSet(FileAccessFlag::Async))
		return true;

	mChannel = dispatch_io_create(DISPATCH_IO_RANDOM, mFd, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^(int /*error*/){});
	if(mChannel == nullptr)
		B3D_LOG(Warning, LogFileSystem, "Failed to create a dispatch_io channel for asynchronous reads of file '{0}'. Falling back to synchronous reads.", mPath);

	return true;
}

TAsyncOp<TShared<MemoryDataStream>> MacOSFileDataStream::ReadAsync(u64 offset, size_t byteCount, TOptional<DataRange> userSuppliedMemory)
{
	// Only buffered async reads need a dispatch_io channel.
	const bool unbuffered = mAccess.IsSet(FileAccessFlag::Unbuffered);
	if(!unbuffered && !mChannel)
		return UnixFileDataStream::ReadAsync(offset, byteCount, userSuppliedMemory);

	TAsyncOp<TShared<MemoryDataStream>> op;
	const size_t length = offset < mSize ? std::min(byteCount, mSize - (size_t)offset) : 0;
	if(length == 0)
	{
		op.CompleteOperation(B3DMakeShared<MemoryDataStream>());
		return op;
	}

	if(userSuppliedMemory.has_value() && !FileReadRequest::CanReadInto(*userSuppliedMemory, length))
	{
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

	AsyncReadRequest* request = B3DNew<AsyncReadRequest>();
	request->Op = op;

	if(userSuppliedMemory.has_value())
		request->Buffer = userSuppliedMemory->Data;
	else
	{
		// Prefer a page-aligned destination for uncached transfers when we control the allocation.
		request->Buffer = unbuffered ? B3DAllocateAligned(length, (size_t)::getpagesize()) : B3DAllocate(length);
		request->OwnsBuffer = true;

		if(request->Buffer == nullptr)
		{
			B3D_LOG(Error, LogFileSystem, "Failed to allocate {0} bytes for an asynchronous read.", (u64)length);
			FinalizeAsyncRead(request, false);
			return op;
		}
	}

	dispatch_queue_t queue = dispatch_get_global_queue(QOS_CLASS_UTILITY, 0);
	if(unbuffered)
	{
		// dispatch_io supplies its own buffers. Queue a positioned read so the kernel fills the final destination
		// directly, even when the caller supplied an unaligned buffer or omitted Async.
		dispatch_async(queue, ^
		{
			const bool succeeded = TryReadAt(offset, request->Buffer, length, request->BytesRead);
			FinalizeAsyncRead(request, succeeded);
		});
		return op;
	}

	dispatch_io_read(mChannel, (off_t)offset, length, queue, ^(bool done, dispatch_data_t data, int error)
	{
		if(data != nullptr && dispatch_data_get_size(data) > 0)
		{
			dispatch_data_apply(data, ^bool(dispatch_data_t /*region*/, size_t /*regionOffset*/, const void* buffer, size_t size)
			{
				std::memcpy((u8*)request->Buffer + request->BytesRead, buffer, size);
				request->BytesRead += size;
				return true;
			});
		}

		if(done)
		{
			// ECANCELED arrives here when Close() issued dispatch_io_close(..., DISPATCH_IO_STOP) on an in-flight read
			// (e.g. an unconsumed speculative read-ahead); it's the standard cancellation path and finalizes as a
			// silent failure (mirrors Win32 ERROR_OPERATION_ABORTED).
			const bool succeeded = (error == 0);
			if(!succeeded && error != ECANCELED)
				B3D_LOG(Warning, LogFileSystem, "Asynchronous read failed (error {0}).", String(strerror(error)));

			FinalizeAsyncRead(request, succeeded);
		}
	});

	return op;
}

void MacOSFileDataStream::FinalizeAsyncRead(AsyncReadRequest* request, bool succeeded)
{
	TShared<MemoryDataStream> result;
	const bool aligned = request->OwnsBuffer && mAccess.IsSet(FileAccessFlag::Unbuffered);
	if(succeeded)
	{
		if(aligned)
			result = B3DMakeShared<MemoryDataStream>(request->Buffer, request->BytesRead, [](void* data) { B3DFreeAligned(data); });
		else
			result = B3DMakeShared<MemoryDataStream>(request->Buffer, request->BytesRead, request->OwnsBuffer);
	}
	else if(request->OwnsBuffer && request->Buffer != nullptr)
	{
		if(aligned)
			B3DFreeAligned(request->Buffer);
		else
			B3DFree(request->Buffer);
	}

	request->Op.CompleteOperation(result);
	B3DDelete(request);

	Lock lock(mAsyncMutex);
	B3D_ASSERT(mOutstandingReads > 0);
	mOutstandingReads--;

	if(mOutstandingReads == 0)
		mAllReadsComplete.notify_all();
}

TShared<DataStream> MacOSFileDataStream::Clone(bool /*copyData*/) const
{
	TShared<MacOSFileDataStream> clone = B3DMakeShared<MacOSFileDataStream>(mPath, mAccess);

	// A writable clone stays closed, as opening it would truncate the file this stream is still writing
	if(!mAccess.IsSet(FileAccessFlag::Write))
		clone->Open();

	return clone;
}

bool MacOSFileDataStream::Close()
{
	{
		Lock lock(mAsyncMutex);
		if(mClosed)
			return UnixFileDataStream::Close();

		mClosed = true;
	}

	// Cancel channel reads and let queued pread calls finish before closing the descriptor.
	if(mChannel)
		dispatch_io_close(mChannel, DISPATCH_IO_STOP);

	{
		Lock lock(mAsyncMutex);
		mAllReadsComplete.wait(lock, [this]() { return mOutstandingReads == 0; });
	}

	if(mChannel)
	{
		dispatch_release(mChannel);
		mChannel = nullptr;
	}

	return UnixFileDataStream::Close();
}
