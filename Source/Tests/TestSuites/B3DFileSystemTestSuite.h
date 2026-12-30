//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "Testing/B3DTestSuite.h"

namespace b3d
{
	class FileSystemTestSuite : public TestSuite
	{
	public:
		FileSystemTestSuite();
		void StartUp() override;
		void ShutDown() override;

	private:
		/** Verifies nested filesystem ownership leaves storage and asynchronous reads available. */
		void TestSharedLifetime();
		/** Verifies reader/writer sharing, release on close, and rollback after a failed open. */
		void TestFileSharing();
		/** Verifies a file cannot be removed, moved or replaced while a stream has it open. */
		void TestFileSharingBlocksRemoveAndMove();
		/** Verifies a live stream remains protected and readable after many other files have been opened. */
		void TestFileSharingUnderHandlePressure();
		/** Verifies simultaneous exclusive opens cannot both succeed. */
		void TestConcurrentFileSharing();
		/** Verifies synchronous, asynchronous, chunked and concurrent reads of a large file all return the same bytes. */
		void TestReadPathsAgree();
		/** Checks both opening orders for every pair of reader and writer sharing modes. */
		void TestFileSharingModes();
		/** Checks aligned and unaligned reads, cursor state and buffer bounds with and without the Async flag. */
		void TestUnbufferedReads();
		/** Checks strict sharing, invalid flag combinations and cloned unbuffered streams. */
		void TestUnbufferedFileSharing();
		/** Verifies readers of many distinct files still read the right content after opening more files than descriptors allow. */
		void TestReadAfterDescriptorEviction();
		/** Verifies paths that differ only in case are equal and have the same hash, unless compared as case sensitive. */
		void TestPathCaseInsensitivity();

		void TestExistsYesFile();
		void TestExistsYesDir();
		void TestExistsNo();
		void TestGetFileSizeZero();
		void TestGetFileSizeNotZero();
		void TestIsFileYes();
		void TestIsFileNo();
		void TestIsDirectoryYes();
		void TestIsDirectoryNo();
		void TestRemoveFile();
		void TestRemoveDirectory();
		void TestMove();
		void TestMoveOverwriteExisting();
		void TestMoveNoOverwriteExisting();
		/** Verifies a folder can replace another folder, including its contents. */
		void TestMoveOverwriteExistingFolder();
		/** Verifies a move that can't succeed keeps the file at the destination. */
		void TestMoveFailureKeepsDestination();
		/** Verifies moving a file to its own path keeps the file, also when only the letter case changes. */
		void TestMoveToSamePath();
		void TestCopy();
		void TestCopyRecursive();
		void TestCopyOverwriteExisting();
		void TestCopyNoOverwriteExisting();
		void TestGetChildren();
		void TestGetLastModifiedTime();
		void TestGetTempDirectoryPath();
		void TestStreamWriteReadRoundtrip();
		void TestMemoryStreamCustomDeleter();
		void TestMemoryStreamDeleterFixedCapacity();
		void TestMemoryStreamSizedConstructor();
		void TestMemoryStreamCopy();
		void TestMemoryStreamSeekPastCapacity();
		void TestFileStreamClone();
		void TestSerializedDataBlockFileStream();
		void TestOpenFileMissing();
		void TestOpenFileAsyncRead();
		void TestOpenFileAsyncUserMemory();
		void TestOpenFileAsyncEof();
		void TestAsyncConcurrentReads();
		void TestAsyncCloseWhileInFlight();
		void TestAsyncLargeFileChunkChaining();
		void TestAsyncFallbackWhenNotAsyncOpened();
		void TestAsyncEmptyFile();
		void TestAsyncReadsFromSeveralThreads();

		Path mTestDirectory;
	};
} // namespace b3d
