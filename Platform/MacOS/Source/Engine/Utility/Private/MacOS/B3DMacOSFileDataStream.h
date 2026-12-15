//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DUtilityPrerequisites.h"
#include "Private/Unix/B3DUnixFileDataStream.h"
#include "Threading/B3DThreading.h"

// libdispatch is a C API; treat dispatch objects as plain C pointers managed manually with dispatch_retain/release.
// This must be defined before <dispatch/dispatch.h> is included anywhere in the TU. In a .cpp TU __has_feature(objc_arc)
// is always false, so OS_OBJECT_USE_OBJC would default to 0 here anyway - the explicit define makes the assumption load-
// bearing rather than incidental. The #error below prevents this header from being included from an ARC-enabled Obj-C++
// TU, where the macro would conflict with ARC's lifetime management of dispatch objects.
#define OS_OBJECT_USE_OBJC 0
#include <dispatch/dispatch.h>
#if OS_OBJECT_USE_OBJC
#	error "B3DMacOSFileDataStream.h must not be included from ARC-enabled Obj-C(++) translation units."
#endif

namespace b3d
{
	/** @addtogroup Filesystem
	 *  @{
	 */

	/**
	 * macOS file stream. Unbuffered streams disable caching with F_NOCACHE and use pread for arbitrary byte ranges.
	 * ReadAsync queues these reads on a Grand Central Dispatch worker so they can fill caller memory directly.
	 *
	 * Buffered streams use a DISPATCH_IO_RANDOM channel when Async is requested. Without a channel they inherit
	 * the default synchronous ReadAsync implementation. Close drains outstanding reads on both paths.
	 */
	class MacOSFileDataStream final : public UnixFileDataStream
	{
	public:
		MacOSFileDataStream(const Path& filePath, FileAccessFlags access = FileAccessFlag::Read);
		~MacOSFileDataStream() override;

		/** Opens the file and configures uncached reads or a buffered dispatch_io channel as requested. */
		bool Open() override;
		TAsyncOp<TShared<MemoryDataStream>> ReadAsync(u64 offset, size_t byteCount, TOptional<DataRange> userSuppliedMemory = TOptional<DataRange>()) override;
		TShared<DataStream> Clone(bool copyData = true) const override;
		bool Close() override;

	private:
		bool LockDescriptor(int fileDescriptor) const override;

		/** State for a single in-flight asynchronous read. Lives on the heap from issue through finalization. */
		struct AsyncReadRequest;

		/** Builds the result, completes the operation, releases the request and decrements the outstanding read count. */
		void FinalizeAsyncRead(AsyncReadRequest* request, bool succeeded);

		dispatch_io_t mChannel = nullptr; /**< Used only for buffered asynchronous reads. */
		Mutex mAsyncMutex;
		ConditionVariable mAllReadsComplete;
		u32 mOutstandingReads = 0;
		bool mClosed = false;
	};

	/** @} */
} // namespace b3d
