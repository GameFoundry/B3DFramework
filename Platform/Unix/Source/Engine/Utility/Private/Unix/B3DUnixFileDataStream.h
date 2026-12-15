//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DUtilityPrerequisites.h"
#include "FileSystem/B3DDataStream.h"

namespace b3d
{
	/** @addtogroup Filesystem
	 *  @{
	 */

	/**
	 * Data stream backed by native POSIX file APIs (open/pread/pwrite). Used as the synchronous base class for the
	 * platform-specific Linux and macOS file streams.
	 *
	 * The base inherits the synchronous ReadAsync() implementation from DataStream. Linux and macOS override it
	 * to use io_uring and Grand Central Dispatch respectively when Async or Unbuffered is set.
	 */
	class UnixFileDataStream : public DataStream
	{
	public:
		/**
		 * Constructs a file stream.
		 *
		 * @param	filePath	Path of the file to open.
		 * @param	access		Combination of FileAccessFlag values determining how the file is accessed.
		 */
		UnixFileDataStream(const Path& filePath, FileAccessFlags access = FileAccessFlag::Read);
		~UnixFileDataStream() override;

		/** Opens the file stream. Must be called before any actions on the stream. Returns false if not successful. */
		virtual bool Open();
		bool IsFile() const override { return true; }
		bool IsReadable() const override { return mAccess.IsSet(FileAccessFlag::Read); }
		bool IsWriteable() const override { return mAccess.IsSet(FileAccessFlag::Write); }
		size_t Read(void* data, size_t byteCount) const override;
		size_t Write(const void* data, size_t byteCount) override;
		size_t Skip(size_t count) override;
		size_t Seek(size_t pos) override;
		size_t Tell() const override;
		bool Eof() const override;
		TShared<DataStream> Clone(bool copyData = true) const override;
		bool Flush() override;
		bool Close() override;
		const Path& GetPath() const override { return mPath; }

	protected:
		/**
		 * Opens and locks the file before truncating a write-only stream. The platform sets the file size after opening.
		 *
		 * @param	optionalFlags	Additional open() flags. If the file system doesn't support them, the file opens without them.
		 */
		bool OpenDescriptor(int optionalFlags = 0);

		/** Enforces the stream's sharing mode before truncation. The default takes a whole-file lock. */
		virtual bool LockDescriptor(int fileDescriptor) const;

		/** Takes an open file description lock covering the range reserved by this sharing mode. */
		bool LockSharingRange(int fileDescriptor) const;

		/** Reads at an explicit offset without changing the cursor or EOF state. A short read at EOF succeeds. */
		bool ReadAt(u64 offset, void* outData, size_t byteCount, size_t& bytesRead) const;

		Path mPath;
		FileAccessFlags mAccess; /**< How the file was opened (read/write/async). */
		int mFd = -1; /**< POSIX file descriptor; -1 when the stream is closed. */
		mutable u64 mCursor = 0; /**< Current read/write byte offset from the start of the file. */
		mutable bool mEof = false; /**< Set once a read couldn't satisfy the full request (end of file reached). */
	};

	/** @} */
} // namespace b3d
