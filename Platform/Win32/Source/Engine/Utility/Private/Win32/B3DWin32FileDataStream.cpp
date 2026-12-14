//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Private/Win32/B3DWin32FileDataStream.h"

#include "FileSystem/B3DDataStream.h"
#include "Debug/B3DDebug.h"
#include "String/B3DUnicode.h"
#include "Utility/B3DBitwise.h"
#include "Utility/B3DNonCopyable.h"
#include <windows.h>

using namespace b3d;

namespace
{
	// Maximum number of bytes to transfer in a single ReadFile/WriteFile call (DWORD-sized count).
	constexpr u64 kMaxTransferPerCall = 0xFFFF0000ull;
}

/** Maps each physical transfer to the part of the requested range it covers. */
struct Win32FileDataStream::ReadRequest : INonCopyable
{
	ReadRequest(u64 offset, size_t byteCount, void* destination, size_t sectorSize, size_t bufferAlignment)
		: BaseOffset(offset), TotalByteCount(byteCount), Buffer(static_cast<u8*>(destination)), SectorSize(sectorSize), BufferAlignment(bufferAlignment)
	{
		if(Buffer == nullptr && TotalByteCount != 0)
		{
			if(SectorSize == 1)
			{
				Allocation = B3DAllocate(TotalByteCount);
				Buffer = static_cast<u8*>(Allocation);
			}
			else
			{
				// An owned result can include the surrounding sectors. Only the requested slice is exposed.
				const size_t prefix = BaseOffset & (SectorSize - 1);
				const size_t allocationSize = Bitwise::AlignUp(prefix + TotalByteCount, SectorSize);

				Allocation = B3DAllocateAligned(allocationSize, BufferAlignment);
				if(Allocation)
					Buffer = static_cast<u8*>(Allocation) + prefix;
			}
		}
	}

	~ReadRequest()
	{
		if(Scratch)
			B3DFreeAligned(Scratch);

		if(Allocation)
		{
			if(SectorSize == 1)
				B3DFree(Allocation);
			else
				B3DFreeAligned(Allocation);
		}
	}

	/** Selects the destination and file range for the next ReadFile call. */
	bool PrepareChunk()
	{
		if(!Buffer)
			return false;

		const u64 offset = BaseOffset + BytesRead;
		const size_t remaining = TotalByteCount - BytesRead;
		u8* destination = Buffer + BytesRead;

		Prefix = offset & (SectorSize - 1);
		ChunkOffset = offset - Prefix;

		// Buffered reads, no need to align to sector size
		if(SectorSize == 1)
		{
			ChunkBuffer = destination;
			ChunkSize = (DWORD)std::min<size_t>(remaining, kMaxTransferPerCall);
		}
		// Unbuffered reads into our internal allocation buffer, which is always at least SectorSize-aligned
		else if(Allocation)
		{
			ChunkBuffer = destination - Prefix;
			ChunkSize = (DWORD)std::min<size_t>(Bitwise::AlignUp(Prefix + remaining, SectorSize), kMaxTransferPerCall);
		}
		// Unbuffered reads into an external allocation buffer that is aligned
		else if(Prefix == 0 && ((uintptr_t)destination & (BufferAlignment - 1)) == 0 && remaining >= SectorSize)
		{
			// Read whole sectors directly. A partial final sector must never overwrite the end of the destination.
			ChunkBuffer = destination;
			ChunkSize = (DWORD)(std::min<size_t>(remaining, kMaxTransferPerCall) & ~(SectorSize - 1));
		}
		// Unbuffered reads into a misaligned external buffer needs a scratch buffer to hold the aligned sectors
		else
		{
			// Reuse a bounded buffer even when the entire destination is misaligned.
			constexpr size_t kMaxScratchSize = 4 * 1024 * 1024;
			ChunkSize = (DWORD)std::min(Bitwise::AlignUp(Prefix + remaining, SectorSize), kMaxScratchSize);
			if(!Scratch)
				Scratch = static_cast<u8*>(B3DAllocateAligned(ChunkSize, BufferAlignment));

			ChunkBuffer = Scratch;
		}

		return ChunkBuffer != nullptr;
	}

	/** Counts only bytes within the requested range. Returns true if another chunk is needed. */
	bool CompleteChunk(size_t bytesTransferred)
	{
		if(bytesTransferred <= Prefix)
			return false;

		const size_t byteCount = std::min(bytesTransferred - Prefix, TotalByteCount - BytesRead);
		if(ChunkBuffer == Scratch)
			memcpy(Buffer + BytesRead, Scratch + Prefix, byteCount);

		BytesRead += byteCount;
		return BytesRead < TotalByteCount;
	}

	/** Transfers ownership of the allocation, if any, to the result stream. */
	TShared<MemoryDataStream> TakeResult()
	{
		if(!Allocation)
			return B3DMakeShared<MemoryDataStream>(Buffer, BytesRead);

		void* allocation = std::exchange(Allocation, nullptr);
		if(SectorSize == 1)
			return B3DMakeShared<MemoryDataStream>(Buffer, BytesRead, true);
		else
			return B3DMakeShared<MemoryDataStream>(Buffer, BytesRead, [allocation](void*) { B3DFreeAligned(allocation); });
	}

	u64 BaseOffset;
	size_t TotalByteCount;
	size_t BytesRead = 0;
	u8* Buffer;
	size_t SectorSize;
	size_t BufferAlignment;
	void* Allocation = nullptr;
	u8* Scratch = nullptr;

	u64 ChunkOffset = 0;
	u8* ChunkBuffer = nullptr;
	DWORD ChunkSize = 0;
	size_t Prefix = 0;
};

struct Win32FileDataStream::AsyncChunkReadRequest : ReadRequest
{
	AsyncChunkReadRequest(Win32FileDataStream* stream, u64 offset, size_t byteCount, void* destination)
		: ReadRequest(offset, byteCount, destination, stream->mSectorSize, stream->mBufferAlignment), Stream(stream)
	{ }

	OVERLAPPED Overlapped;
	Win32FileDataStream* Stream;
	HANDLE Event = nullptr; /**< Manual-reset completion event; also stored in Overlapped.hEvent. */
	HANDLE WaitHandle = nullptr; /**< Threadpool wait registration for the current chunk. */
	TAsyncOp<TShared<MemoryDataStream>> Op;
};

// ************************************************************************************************************************
// Win32FileDataStream
// ************************************************************************************************************************

Win32FileDataStream::Win32FileDataStream(const Path& path, FileAccessFlags access)
	: mPath(path), mAccess(access)
{ }

Win32FileDataStream::~Win32FileDataStream()
{
	Close();
}

bool Win32FileDataStream::Open()
{
	// Open() must be called on a stream that isn't already open; re-opening would overwrite (and leak) the live handle.
	if(!B3D_ENSURE(mHandle == nullptr))
		return false;

	const bool wantRead = mAccess.IsSet(FileAccessFlag::Read);
	const bool wantWrite = mAccess.IsSet(FileAccessFlag::Write);
	const bool unbuffered = mAccess.IsSet(FileAccessFlag::Unbuffered);
	if(unbuffered && (!wantRead || wantWrite || mAccess.IsSet(FileAccessFlag::Shared)))
	{
		B3D_LOG(Error, LogFileSystem, "Unbuffered file access requires Read without Write or Shared for file '{0}'.", mPath);
		return false;
	}

	mIsOverlapped = unbuffered || mAccess.IsSet(FileAccessFlag::Async);

	DWORD access = 0;
	if(wantRead)
		access |= GENERIC_READ;

	if(wantWrite)
		access |= GENERIC_WRITE;

	// Write-only mirrors CreateAndOpenFile: create the file (truncating any existing one). Otherwise open an existing file.
	const DWORD disposition = (wantWrite && !wantRead) ? CREATE_ALWAYS : OPEN_EXISTING;

	// Async and unbuffered streams use overlapped IO so ReadAsync() can issue native asynchronous reads. The same
	// overlapped handle also serves synchronous Read()/Write() (which issue an overlapped operation and wait for it).
	DWORD flags = FILE_ATTRIBUTE_NORMAL;
	if(mIsOverlapped)
		flags |= FILE_FLAG_OVERLAPPED;

	if(unbuffered)
		flags |= FILE_FLAG_NO_BUFFERING;

	// Strict sharing: read-only handles permit other readers (FILE_SHARE_READ); any write-capable handle is exclusive
	// (dwShareMode = 0). Shared permits sharing.
	DWORD shareMode;
	if(mAccess.IsSet(FileAccessFlag::Shared))
		shareMode = FILE_SHARE_READ | FILE_SHARE_WRITE;
	else
		shareMode = wantWrite ? 0 : FILE_SHARE_READ;
	const WString widePath = UTF8::ToWide(mPath.ToString());
	HANDLE handle = CreateFileW(widePath.c_str(), access, shareMode, nullptr, disposition, flags, nullptr);
	if(handle == INVALID_HANDLE_VALUE)
	{
		B3D_LOG(Error, LogFileSystem, "Failed to open file '{0}' (error {1}).", mPath, (u32)GetLastError());
		return false;
	}

	if(unbuffered)
	{
		FILE_STORAGE_INFO storage;
		if(!GetFileInformationByHandleEx(handle, FileStorageInfo, &storage, sizeof(storage)))
		{
			B3D_LOG(Error, LogFileSystem, "Failed to query sector sizes for file '{0}' (error {1}).", mPath, (u32)GetLastError());
			CloseHandle(handle);
			return false;
		}

		// Transfer offsets and sizes use logical sectors. The destination may require stricter physical alignment.
		mSectorSize = storage.LogicalBytesPerSector;
		mBufferAlignment = std::max<size_t>(mSectorSize, std::max(storage.PhysicalBytesPerSectorForAtomicity, storage.PhysicalBytesPerSectorForPerformance));
		if(mSectorSize <= 1 || !Bitwise::IsPow2(mSectorSize) || !Bitwise::IsPow2(mBufferAlignment) || kMaxTransferPerCall % mBufferAlignment != 0)
		{
			B3D_LOG(Error, LogFileSystem, "Unsupported unbuffered read alignment for file '{0}' (sector size {1}, buffer alignment {2}).", mPath, mSectorSize, mBufferAlignment);
			CloseHandle(handle);
			return false;
		}
	}

	LARGE_INTEGER size{};
	if(!GetFileSizeEx(handle, &size) && unbuffered)
	{
		B3D_LOG(Error, LogFileSystem, "Failed to query the size of file '{0}' (error {1}).", mPath, (u32)GetLastError());
		CloseHandle(handle);
		return false;
	}

	mSize = (size_t)size.QuadPart;
	mHandle = handle;
	mClosed = false;

	if(mIsOverlapped)
	{
		// Manual-reset event used by the synchronous Read()/Write() path to wait on overlapped completions. Async reads
		// use their own per-operation events, so this can't be confused with them.
		mSyncEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		if(mSyncEvent == nullptr)
		{
			B3D_LOG(Error, LogFileSystem, "Failed to create a synchronization event for file '{0}' (error {1}).", mPath, (u32)GetLastError());
			CloseHandle(handle);
			mHandle = nullptr;
			return false;
		}
	}

	mCursor = 0;
	mEof = false;

	return true;
}

size_t Win32FileDataStream::Read(void* outData, size_t byteCount) const
{
	if(!B3D_ENSURE(mHandle != nullptr) || byteCount == 0 || !B3D_ENSURE(outData != nullptr))
		return 0;

	size_t readSize = byteCount;
	if(mSectorSize > 1)
		readSize = mCursor < mSize ? std::min(byteCount, mSize - (size_t)mCursor) : 0;

	ReadRequest request(mCursor, readSize, outData, mSectorSize, mBufferAlignment);
	while(request.BytesRead < request.TotalByteCount)
	{
		if(!request.PrepareChunk())
		{
			B3D_LOG(Error, LogFileSystem, "Failed to allocate a read buffer for file '{0}'.", mPath);
			break;
		}

		// An unbuffered read can start within a sector, so the transfer offset may precede the logical cursor.
		OVERLAPPED position{};
		if(mIsOverlapped)
		{
			position.Offset = (DWORD)request.ChunkOffset;
			position.OffsetHigh = (DWORD)(request.ChunkOffset >> 32);
			position.hEvent = (HANDLE)mSyncEvent;

			// Async reads use their own events, so the per-stream wait remains unambiguous.
			ResetEvent((HANDLE)mSyncEvent);
		}

		DWORD bytesRead = 0;
		if(!ReadFile((HANDLE)mHandle, request.ChunkBuffer, request.ChunkSize, &bytesRead, mIsOverlapped ? &position : nullptr))
		{
			DWORD error = GetLastError();
			if(error == ERROR_IO_PENDING)
				error = GetOverlappedResult((HANDLE)mHandle, &position, &bytesRead, TRUE) ? ERROR_SUCCESS : GetLastError();

			if(error == ERROR_HANDLE_EOF)
				break;

			if(error != ERROR_SUCCESS)
			{
				B3D_LOG(Error, LogFileSystem, "Error while reading from file '{0}' (error {1}).", mPath, (u32)error);
				break;
			}
		}

		if(!request.CompleteChunk(bytesRead))
			break;
	}

	mCursor += request.BytesRead;
	if(request.BytesRead < byteCount)
		mEof = true;

	return request.BytesRead;
}

TAsyncOp<TShared<MemoryDataStream>> Win32FileDataStream::ReadAsync(u64 offset, size_t byteCount, TOptional<DataRange> userSuppliedMemory)
{
	// Non-overlapped handles can't issue native asynchronous reads, so use the synchronous default implementation.
	if(!mIsOverlapped)
		return DataStream::ReadAsync(offset, byteCount, userSuppliedMemory);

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
		const size_t stride = std::max<size_t>(1, userSuppliedMemory->ExplicitStrideInBytes);
		const size_t requiredElements = 1 + (totalByteCount - 1) / stride;
		if(!userSuppliedMemory->Data || userSuppliedMemory->ElementCount < requiredElements)
		{
			op.CompleteOperation(nullptr);
			return op;
		}

		destination = userSuppliedMemory->Data;
	}

	{
		Lock lock(mMutex);
		if(mClosed || mHandle == nullptr)
		{
			op.CompleteOperation(nullptr);
			return op;
		}

		mOutstandingReads++;
	}

	AsyncChunkReadRequest* request = B3DNew<AsyncChunkReadRequest>(this, offset, totalByteCount, destination);
	request->Op = op;
	request->Event = CreateEventW(nullptr, TRUE, FALSE, nullptr); // Manual-reset, initially nonsignaled.

	if(request->Event == nullptr)
	{
		B3D_LOG(Error, LogFileSystem, "Failed to create an event for an asynchronous read (error {0}).", (u32)GetLastError());
		FinalizeAsyncRead(request, false);
		return op;
	}

	IssueAsyncChunkRead(request);
	return op;
}

bool Win32FileDataStream::IssueAsyncChunkRead(AsyncChunkReadRequest* request)
{
	if(!request->PrepareChunk())
	{
		B3D_LOG(Error, LogFileSystem, "Failed to allocate a read buffer for file '{0}'.", mPath);
		FinalizeAsyncRead(request, false);
		return false;
	}

	ZeroMemory(&request->Overlapped, sizeof(OVERLAPPED));
	request->Overlapped.Offset = (DWORD)request->ChunkOffset;
	request->Overlapped.OffsetHigh = (DWORD)(request->ChunkOffset >> 32);
	request->Overlapped.hEvent = request->Event;
	ResetEvent(request->Event);

	// Register the wait on the completion event before issuing the read so the completion can't be missed.
	// The wait fires once (WT_EXECUTEONLYONCE) when the event is signaled, and is re-registered for each chunk.
	if(!RegisterWaitForSingleObject(&request->WaitHandle, request->Event, &OnAsyncChunkReadComplete, request, INFINITE, WT_EXECUTEONLYONCE))
	{
		B3D_LOG(Warning, LogFileSystem, "Failed to register an IO wait for an asynchronous read (error {0}).", (u32)GetLastError());

		request->WaitHandle = nullptr;
		FinalizeAsyncRead(request, false);

		return false;
	}

	const BOOL ok = ReadFile((HANDLE)mHandle, request->ChunkBuffer, request->ChunkSize, nullptr, &request->Overlapped);
	if(!ok)
	{
		const DWORD error = GetLastError();
		if(error != ERROR_IO_PENDING)
		{
			// The read failed synchronously; the event won't be signaled, so the registered wait would never fire.
			// Unregister it (blocking - we're not in the callback) and finalize. ERROR_HANDLE_EOF shouldn't happen
			// (reads are clamped) but is treated as a clean end of data.
			UnregisterWaitEx(request->WaitHandle, INVALID_HANDLE_VALUE);
			request->WaitHandle = nullptr;

			if(error == ERROR_HANDLE_EOF)
			{
				FinalizeAsyncRead(request, true);
			}
			else
			{
				B3D_LOG(Warning, LogFileSystem, "Asynchronous read failed (error {0}).", (u32)error);
				FinalizeAsyncRead(request, false);
			}

			return false;
		}
	}

	// On both ERROR_IO_PENDING and synchronous success the event is signaled on completion, so the registered wait fires.
	return true;
}

void __stdcall Win32FileDataStream::OnAsyncChunkReadComplete(void* parameter, unsigned char /*timedOut*/)
{
	AsyncChunkReadRequest* request = static_cast<AsyncChunkReadRequest*>(parameter);

	// One-shot wait: unregister it (non-blocking - we're inside its own callback, so a blocking unregister would
	// deadlock) so the registration is released and the next chunk can register a fresh wait.
	UnregisterWaitEx(request->WaitHandle, nullptr);
	request->WaitHandle = nullptr;

	// The outstanding-read counter keeps the handle alive until all async reads finish, so it's valid here even if
	// Close() cancelled this read (in which case GetOverlappedResult reports ERROR_OPERATION_ABORTED).
	DWORD bytesTransferred = 0;
	DWORD errorCode = ERROR_SUCCESS;
	if(!GetOverlappedResult((HANDLE)request->Stream->mHandle, &request->Overlapped, &bytesTransferred, FALSE))
		errorCode = GetLastError();

	request->Stream->FinalizeAsyncChunkRead(request, errorCode, (size_t)bytesTransferred);
}

void Win32FileDataStream::FinalizeAsyncChunkRead(AsyncChunkReadRequest* request, unsigned long errorCode, size_t bytesTransferred)
{
	// Reads are clamped to the file size, so ERROR_HANDLE_EOF isn't expected, but treat it (and a zero-byte transfer)
	// as a clean end of data. Any other error - including ERROR_OPERATION_ABORTED from Close() cancelling in-flight
	// reads - finishes the operation as a failure, discarding whatever was read so far.
	if(errorCode != ERROR_SUCCESS && errorCode != ERROR_HANDLE_EOF)
	{
		FinalizeAsyncRead(request, false);
		return;
	}

	if(errorCode != ERROR_HANDLE_EOF && request->CompleteChunk(bytesTransferred))
	{
		bool closing;
		{
			Lock lock(mMutex);
			closing = mClosed;
		}

		if(!closing)
		{
			IssueAsyncChunkRead(request); // Chains the next chunk
			return;
		}

		// Close() was requested between chunks: stop chaining and finish as a failure (matching an in-flight chunk that
		// gets cancelled via CancelIoEx).
		FinalizeAsyncRead(request, false);
		return;
	}

	FinalizeAsyncRead(request, true);
}

void Win32FileDataStream::FinalizeAsyncRead(AsyncChunkReadRequest* request, bool succeeded)
{
	TShared<MemoryDataStream> result;
	if(succeeded)
		result = request->TakeResult();

	if(request->Event != nullptr)
		CloseHandle(request->Event);

	request->Op.CompleteOperation(result);
	B3DDelete(request);

	Lock lock(mMutex);
	B3D_ASSERT(mOutstandingReads > 0);
	mOutstandingReads--;

	if(mOutstandingReads == 0)
		mAllReadsComplete.notify_all();
}

size_t Win32FileDataStream::Write(const void* data, size_t byteCount)
{
	if(!B3D_ENSURE(mHandle != nullptr))
		return 0;

	if(!B3D_ENSURE(IsWriteable()))
		return 0;

	const u8* in = static_cast<const u8*>(data);
	size_t totalBytesWritten = 0;
	while(totalBytesWritten < byteCount)
	{
		const u64 remaining = byteCount - totalBytesWritten;
		const DWORD bytesToWrite = remaining > kMaxTransferPerCall ? (DWORD)kMaxTransferPerCall : (DWORD)remaining;

		DWORD bytesWritten = 0;
		if(mIsOverlapped)
		{
			const u64 fileOffset = mCursor + totalBytesWritten;

			OVERLAPPED ov{};
			ov.Offset = (DWORD)(fileOffset & 0xFFFFFFFFull);
			ov.OffsetHigh = (DWORD)(fileOffset >> 32);
			ov.hEvent = (HANDLE)mSyncEvent;
			ResetEvent((HANDLE)mSyncEvent);

			if(!WriteFile((HANDLE)mHandle, in + totalBytesWritten, bytesToWrite, &bytesWritten, &ov))
			{
				const DWORD error = GetLastError();
				if(error == ERROR_IO_PENDING)
				{
					if(!GetOverlappedResult((HANDLE)mHandle, &ov, &bytesWritten, TRUE))
					{
						B3D_LOG(Error, LogFileSystem, "Error while writing to file '{0}' (error {1}).", mPath, (u32)GetLastError());
						break;
					}
				}
				else
				{
					B3D_LOG(Error, LogFileSystem, "Error while writing to file '{0}' (error {1}).", mPath, (u32)error);
					break;
				}
			}
		}
		else
		{
			if(!WriteFile((HANDLE)mHandle, in + totalBytesWritten, bytesToWrite, &bytesWritten, nullptr))
			{
				B3D_LOG(Error, LogFileSystem, "Error while writing to file '{0}' (error {1}).", mPath, (u32)GetLastError());
				break;
			}
		}

		totalBytesWritten += bytesWritten;
	}

	mCursor += totalBytesWritten;
	if(mCursor > mSize)
		mSize = (size_t)mCursor;

	return totalBytesWritten;
}

size_t Win32FileDataStream::Skip(size_t count)
{
	if(!B3D_ENSURE(mHandle != nullptr))
		return 0;

	if(mIsOverlapped)
	{
		// Positioned reads track the logical cursor in software.
		mCursor += count;
		mEof = false;
		return count;
	}

	LARGE_INTEGER distance;
	distance.QuadPart = (LONGLONG)count;

	LARGE_INTEGER newPointer{};
	if(!SetFilePointerEx((HANDLE)mHandle, distance, &newPointer, FILE_CURRENT))
	{
		B3D_LOG(Error, LogFileSystem, "Error while seeking in file '{0}' (error {1}).", mPath, (u32)GetLastError());
		return 0;
	}

	const u64 previous = mCursor;
	mCursor = (u64)newPointer.QuadPart;
	mEof = false;

	return (size_t)(mCursor - previous);
}

size_t Win32FileDataStream::Seek(size_t pos)
{
	if(!B3D_ENSURE(mHandle != nullptr))
		return (size_t)mCursor;

	if(mIsOverlapped)
	{
		// Positioned reads track the logical cursor in software.
		mCursor = (u64)pos;
		mEof = false;
		return (size_t)mCursor;
	}

	LARGE_INTEGER distance;
	distance.QuadPart = (LONGLONG)pos;

	LARGE_INTEGER newPointer{};
	if(!SetFilePointerEx((HANDLE)mHandle, distance, &newPointer, FILE_BEGIN))
	{
		B3D_LOG(Error, LogFileSystem, "Error while seeking in file '{0}' (error {1}).", mPath, (u32)GetLastError());
		return (size_t)mCursor;
	}

	mCursor = (u64)newPointer.QuadPart;
	mEof = false;

	return (size_t)mCursor;
}

size_t Win32FileDataStream::Tell() const
{
	return (size_t)mCursor;
}

bool Win32FileDataStream::Eof() const
{
	return mEof;
}

TShared<DataStream> Win32FileDataStream::Clone(bool copyData) const
{
	TShared<Win32FileDataStream> clone = B3DMakeShared<Win32FileDataStream>(mPath, mAccess);

	// A writable clone stays closed, as opening it would truncate the file this stream is still writing
	if(!mAccess.IsSet(FileAccessFlag::Write))
		clone->Open();

	return clone;
}

bool Win32FileDataStream::Flush()
{
	if(!B3D_ENSURE(mHandle != nullptr))
		return false;

	if(mAccess.IsSet(FileAccessFlag::Write))
		return FlushFileBuffers((HANDLE)mHandle) != 0;

	return true;
}

bool Win32FileDataStream::Close()
{
	{
		Lock lock(mMutex);
		if(mClosed)
			return true;

		mClosed = true;
	}

	// Cancel any in-flight asynchronous reads so their completion events fire promptly (with ERROR_OPERATION_ABORTED),
	// then wait for them to drain before releasing the handle.
	if(mHandle != nullptr && mIsOverlapped)
		CancelIoEx((HANDLE)mHandle, nullptr);

	{
		Lock lock(mMutex);
		mAllReadsComplete.wait(lock, [this]() { return mOutstandingReads == 0; });
	}

	bool flushResult = true;
	if(mHandle != nullptr)
	{
		if(mAccess.IsSet(FileAccessFlag::Write))
			flushResult = FlushFileBuffers((HANDLE)mHandle) != 0;

		CloseHandle((HANDLE)mHandle);
		mHandle = nullptr;
	}

	if(mSyncEvent != nullptr)
	{
		CloseHandle((HANDLE)mSyncEvent);
		mSyncEvent = nullptr;
	}

	// Reset cursor/EOF state so a subsequent Open() on the same stream object doesn't start in EOF from the previous lifetime.
	mCursor = 0;
	mEof = false;

	return flushResult;
}
