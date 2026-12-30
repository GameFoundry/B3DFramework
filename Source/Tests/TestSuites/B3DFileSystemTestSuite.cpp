//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DFileSystemTestSuite.h"

#include "Debug/B3DDebug.h"
#include "FileSystem/B3DFileSystem.h"
#include "FileSystem/B3DDataStream.h"
#include "Serialization/B3DSerializedObject.h"
#include "Utility/B3DUUID.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <fstream>
#include <thread>

using namespace b3d;

void CreateFile(Path path, String content)
{
	std::ofstream fs;
	fs.open(path.ToPlatformString().c_str());
	fs << content;
	fs.close();
}

void CreateEmptyFile(Path path)
{
	CreateFile(path, "");
}

// Binary-safe variant of CreateFile that doesn't normalise newlines, used by tests that need exact byte-pattern
// reproducibility (e.g. the async-read tests that verify each byte after a read-back).
void CreateBinaryFile(Path path, const u8* data, size_t size)
{
	std::ofstream fs;
	fs.open(path.ToPlatformString().c_str(), std::ios::binary | std::ios::trunc);
	if(size > 0)
		fs.write(reinterpret_cast<const char*>(data), (std::streamsize)size);
	fs.close();
}

String ReadFile(Path path)
{
	String content;
	std::ifstream fs;
	fs.open(path.ToPlatformString().c_str());
	fs >> content;
	fs.close();
	return content;
}

void FileSystemTestSuite::StartUp()
{
	mTestDirectory = FileSystem::GetTemporaryFolderPath() + ("FileSystemTestDirectory-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(mTestDirectory);
	B3D_TEST_ASSERT_MSG(FileSystem::Exists(mTestDirectory), "FileSystemTestSuite::StartUp(): test directory creation failed");
}

void FileSystemTestSuite::ShutDown()
{
	FileSystem::Remove(mTestDirectory, true);
	if(FileSystem::Exists(mTestDirectory))
	{
		B3D_LOG(Error, LogUnitTest, "FileSystemTestSuite failed to delete '{0}', you should remove it manually.", mTestDirectory);
	}
}

FileSystemTestSuite::FileSystemTestSuite()
	: TestSuite("FileSystemTestSuite")
{
	B3D_ADD_TEST(FileSystemTestSuite::TestSharedLifetime);
	B3D_ADD_TEST(FileSystemTestSuite::TestFileSharing);
	B3D_ADD_TEST(FileSystemTestSuite::TestFileSharingBlocksRemoveAndMove);
	B3D_ADD_TEST(FileSystemTestSuite::TestFileSharingUnderHandlePressure);
	B3D_ADD_TEST(FileSystemTestSuite::TestConcurrentFileSharing);
	B3D_ADD_TEST(FileSystemTestSuite::TestReadPathsAgree);
	B3D_ADD_TEST(FileSystemTestSuite::TestFileSharingModes);
	B3D_ADD_TEST(FileSystemTestSuite::TestUnbufferedReads);
	B3D_ADD_TEST(FileSystemTestSuite::TestUnbufferedFileSharing);
	B3D_ADD_TEST(FileSystemTestSuite::TestReadAfterDescriptorEviction);
	B3D_ADD_TEST(FileSystemTestSuite::TestPathCaseInsensitivity);
	B3D_ADD_TEST(FileSystemTestSuite::TestExistsYesFile);
	B3D_ADD_TEST(FileSystemTestSuite::TestExistsYesDir);
	B3D_ADD_TEST(FileSystemTestSuite::TestExistsNo);
	B3D_ADD_TEST(FileSystemTestSuite::TestGetFileSizeZero);
	B3D_ADD_TEST(FileSystemTestSuite::TestGetFileSizeNotZero);
	B3D_ADD_TEST(FileSystemTestSuite::TestIsFileYes);
	B3D_ADD_TEST(FileSystemTestSuite::TestIsFileNo);
	B3D_ADD_TEST(FileSystemTestSuite::TestIsDirectoryYes);
	B3D_ADD_TEST(FileSystemTestSuite::TestIsDirectoryNo);
	B3D_ADD_TEST(FileSystemTestSuite::TestRemoveFile);
	B3D_ADD_TEST(FileSystemTestSuite::TestRemoveDirectory);
	B3D_ADD_TEST(FileSystemTestSuite::TestMove);
	B3D_ADD_TEST(FileSystemTestSuite::TestMoveOverwriteExisting);
	B3D_ADD_TEST(FileSystemTestSuite::TestMoveNoOverwriteExisting);
	B3D_ADD_TEST(FileSystemTestSuite::TestMoveOverwriteExistingFolder);
	B3D_ADD_TEST(FileSystemTestSuite::TestMoveFailureKeepsDestination);
	B3D_ADD_TEST(FileSystemTestSuite::TestMoveToSamePath);
	B3D_ADD_TEST(FileSystemTestSuite::TestCopy);
	B3D_ADD_TEST(FileSystemTestSuite::TestCopyRecursive);
	B3D_ADD_TEST(FileSystemTestSuite::TestCopyOverwriteExisting);
	B3D_ADD_TEST(FileSystemTestSuite::TestCopyNoOverwriteExisting);
	B3D_ADD_TEST(FileSystemTestSuite::TestGetChildren);
	B3D_ADD_TEST(FileSystemTestSuite::TestGetLastModifiedTime);
	B3D_ADD_TEST(FileSystemTestSuite::TestGetTempDirectoryPath);
	B3D_ADD_TEST(FileSystemTestSuite::TestStreamWriteReadRoundtrip);
	B3D_ADD_TEST(FileSystemTestSuite::TestMemoryStreamCustomDeleter);
	B3D_ADD_TEST(FileSystemTestSuite::TestMemoryStreamDeleterFixedCapacity);
	B3D_ADD_TEST(FileSystemTestSuite::TestMemoryStreamSizedConstructor);
	B3D_ADD_TEST(FileSystemTestSuite::TestMemoryStreamCopy);
	B3D_ADD_TEST(FileSystemTestSuite::TestMemoryStreamSeekPastCapacity);
	B3D_ADD_TEST(FileSystemTestSuite::TestFileStreamClone);
	B3D_ADD_TEST(FileSystemTestSuite::TestSerializedDataBlockFileStream);
	B3D_ADD_TEST(FileSystemTestSuite::TestOpenFileMissing);
	B3D_ADD_TEST(FileSystemTestSuite::TestOpenFileAsyncRead);
	B3D_ADD_TEST(FileSystemTestSuite::TestOpenFileAsyncUserMemory);
	B3D_ADD_TEST(FileSystemTestSuite::TestOpenFileAsyncEof);
	B3D_ADD_TEST(FileSystemTestSuite::TestAsyncConcurrentReads);
	B3D_ADD_TEST(FileSystemTestSuite::TestAsyncCloseWhileInFlight);
	B3D_ADD_TEST(FileSystemTestSuite::TestAsyncLargeFileChunkChaining);
	B3D_ADD_TEST(FileSystemTestSuite::TestAsyncFallbackWhenNotAsyncOpened);
	B3D_ADD_TEST(FileSystemTestSuite::TestAsyncEmptyFile);
	B3D_ADD_TEST(FileSystemTestSuite::TestAsyncReadsFromSeveralThreads);
}

void FileSystemTestSuite::TestSharedLifetime()
{
	const Path temporaryFolder = FileSystem::GetTemporaryFolderPath();
	FileSystem::StartUp();
	FileSystem::StartUp();
	FileSystem::ShutDown();
	FileSystem::ShutDown();
	B3D_TEST_ASSERT(FileSystem::GetTemporaryFolderPath() == temporaryFolder);

	const Path path = mTestDirectory + "shared-lifetime";
	const String content = "Filesystem services survive nested ownership.";
	CreateFile(path, content);

	const TShared<DataStream> stream = FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Async);
	B3D_TEST_ASSERT(stream != nullptr);
	if(stream == nullptr)
		return;

	TAsyncOp<TShared<MemoryDataStream>> read = stream->ReadAsync(0, content.size());
	read.BlockUntilComplete();
	const TShared<MemoryDataStream> data = read.GetReturnValue();
	B3D_TEST_ASSERT(data != nullptr);
	if(data != nullptr)
		B3D_TEST_ASSERT(String((const char*)data->Data(), data->Size()) == content);
}

void FileSystemTestSuite::TestFileSharing()
{
	const Path path = mTestDirectory + "file-sharing";
	CreateFile(path, "unchanged");
	const FileAccessFlags readWrite = FileAccessFlag::Read | FileAccessFlag::Write;
	LoggingScope logScope(*this);
	logScope.IgnoreWarning("Failed to open file");
	logScope.IgnoreError("Failed to open file");
	logScope.IgnoreError("Failed to acquire");

	TShared<DataStream> firstReader = FileSystem::OpenFile(path);
	TShared<DataStream> secondReader = FileSystem::OpenFile(path);
	B3D_TEST_ASSERT(firstReader != nullptr && secondReader != nullptr);
	B3D_TEST_ASSERT(FileSystem::OpenFile(path, readWrite) == nullptr);
	firstReader = nullptr;
	B3D_TEST_ASSERT(FileSystem::OpenFile(path, readWrite) == nullptr);
	B3D_TEST_ASSERT(FileSystem::CreateAndOpenFile(path) == nullptr);
	secondReader = nullptr;
	B3D_TEST_ASSERT(ReadFile(path) == "unchanged");

	TShared<DataStream> writer = FileSystem::OpenFile(path, readWrite);
	B3D_TEST_ASSERT(writer != nullptr);
	if(writer == nullptr)
		return;
	B3D_TEST_ASSERT(FileSystem::OpenFile(path) == nullptr);
	B3D_TEST_ASSERT(FileSystem::OpenFile(path, readWrite) == nullptr);
	B3D_TEST_ASSERT(!FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Shared));
	B3D_TEST_ASSERT(!FileSystem::OpenFile(path, readWrite | FileAccessFlag::Shared));
	B3D_TEST_ASSERT(writer->Close());
	B3D_TEST_ASSERT(writer->Close());
	B3D_TEST_ASSERT(FileSystem::OpenFile(path) != nullptr);

	// Shared readers and writers can coexist, but each must still exclude an ordinary writer.
	TShared<DataStream> sharedReader = FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Shared);
	B3D_TEST_ASSERT(!FileSystem::OpenFile(path, readWrite));
	writer = FileSystem::OpenFile(path, readWrite | FileAccessFlag::Shared);
	TShared<DataStream> sharedWriter = FileSystem::OpenFile(path, readWrite | FileAccessFlag::Shared);
	B3D_TEST_ASSERT(writer != nullptr && sharedReader != nullptr && sharedWriter != nullptr);
	writer = nullptr;
	sharedReader = nullptr;
	B3D_TEST_ASSERT(!FileSystem::OpenFile(path, readWrite));
	sharedWriter = nullptr;
	B3D_TEST_ASSERT(FileSystem::OpenFile(path, readWrite) != nullptr);
	B3D_TEST_ASSERT(ReadFile(path) == "unchanged");

	// A write-only open truncates the file once all readers and writers have released it.
	B3D_TEST_ASSERT(FileSystem::CreateAndOpenFile(path) != nullptr);
	B3D_TEST_ASSERT(FileSystem::GetFileSize(path) == 0);

	const Path missingPath = mTestDirectory + "sharing-failed-open";
	B3D_TEST_ASSERT(FileSystem::OpenFile(missingPath) == nullptr);
	B3D_TEST_ASSERT(FileSystem::CreateAndOpenFile(missingPath) != nullptr);
}

void FileSystemTestSuite::TestFileSharingBlocksRemoveAndMove()
{
	const Path path = mTestDirectory + "sharing-in-use";
	const Path movedPath = mTestDirectory + "sharing-moved";
	const Path replacementPath = mTestDirectory + "sharing-replacement";
	const String content = "unchanged";
	CreateFile(path, content);
	CreateFile(replacementPath, "replacement");

	const auto fnTestFileIsProtected = [&](const TShared<DataStream>& stream)
	{
		B3D_TEST_ASSERT(stream != nullptr);

		LoggingScope logScope(*this);
		logScope.IgnoreError("in use");
		logScope.IgnoreError("Sharing violation");

		B3D_TEST_ASSERT(!FileSystem::Remove(path));
		B3D_TEST_ASSERT(!FileSystem::Move(path, movedPath));
		B3D_TEST_ASSERT(!FileSystem::Move(replacementPath, path));
	};

	fnTestFileIsProtected(FileSystem::OpenFile(path));
	fnTestFileIsProtected(FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Write));
	fnTestFileIsProtected(FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Shared));
	fnTestFileIsProtected(FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Write | FileAccessFlag::Shared));
	fnTestFileIsProtected(FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Unbuffered));

	B3D_TEST_ASSERT(!FileSystem::Exists(movedPath));
	B3D_TEST_ASSERT(FileSystem::Exists(replacementPath));

	{
		const TShared<DataStream> reader = FileSystem::OpenFile(path);
		B3D_TEST_ASSERT(reader != nullptr && reader->GetAsString() == content);
	}

	B3D_TEST_ASSERT(FileSystem::Move(path, movedPath));
	B3D_TEST_ASSERT(FileSystem::Move(replacementPath, movedPath));
	B3D_TEST_ASSERT(FileSystem::Remove(movedPath));
	B3D_TEST_ASSERT(!FileSystem::Exists(movedPath));
}

void FileSystemTestSuite::TestFileSharingUnderHandlePressure()
{
	const Path path = mTestDirectory + "sharing-protected";
	const Path otherPath = mTestDirectory + "sharing-other";
	const String content = "A live reader remains protected.";
	CreateFile(path, content);
	CreateFile(otherPath, "other");
	TShared<DataStream> reader = FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Async);
	B3D_TEST_ASSERT(reader != nullptr);
	if(reader == nullptr)
		return;

	Vector<TShared<DataStream>> otherReaders;
	otherReaders.reserve(300);
	for(u32 readerIndex = 0; readerIndex < 300; ++readerIndex)
	{
		TShared<DataStream> otherReader = FileSystem::OpenFile(otherPath);
		B3D_TEST_ASSERT(otherReader != nullptr);
		if(otherReader == nullptr)
			return;
		otherReaders.push_back(std::move(otherReader));
	}

	{
		LoggingScope logScope(*this);
		logScope.ExpectWarning("Failed to open file");
		logScope.IgnoreError("Failed to open file");
		logScope.IgnoreError("Failed to acquire");
		B3D_TEST_ASSERT(FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Write) == nullptr);
	}

	TAsyncOp<TShared<MemoryDataStream>> read = reader->ReadAsync(0, content.size());
	read.BlockUntilComplete();
	const TShared<MemoryDataStream> data = read.GetReturnValue();
	B3D_TEST_ASSERT(data != nullptr);
	if(data != nullptr)
		B3D_TEST_ASSERT(String((const char*)data->Data(), data->Size()) == content);
	reader = nullptr;
	B3D_TEST_ASSERT(FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Write) != nullptr);
}

void FileSystemTestSuite::TestConcurrentFileSharing()
{
	const Path path = mTestDirectory + "sharing-concurrent";
	CreateFile(path, "unchanged");
	LoggingScope logScope(*this);
	logScope.IgnoreWarning("Failed to open file");
	logScope.IgnoreError("Failed to open file");
	logScope.IgnoreError("Failed to acquire");

	for(u32 iteration = 0; iteration < 16; ++iteration)
	{
		std::atomic<bool> start(false);
		TShared<DataStream> writers[2];
		auto fnOpen = [&path, &start, &writers](u32 index)
		{
			while(!start.load())
				std::this_thread::yield();
			writers[index] = FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Write);
		};
		std::thread first(fnOpen, 0);
		std::thread second(fnOpen, 1);
		start.store(true);
		first.join();
		second.join();
		B3D_TEST_ASSERT((writers[0] != nullptr) != (writers[1] != nullptr));
	}
}

void FileSystemTestSuite::TestReadPathsAgree()
{
	// Uses the largest file next to the executable rather than one in the test directory, because a platform may read such
	// files through a different path than it uses for its temporary folder.
	Vector<Path> files;
	Vector<Path> folders;
	FileSystem::GetChildren(FileSystem::GetExecutableFolderPath(), files, folders);

	Path largestFilePath;
	u64 largestFileSize = 0;
	for(const Path& filePath : files)
	{
		const u64 fileSize = FileSystem::GetFileSize(filePath);
		if(fileSize != (u64)-1 && fileSize > largestFileSize)
		{
			largestFilePath = filePath;
			largestFileSize = fileSize;
		}
	}

	B3D_TEST_ASSERT(largestFileSize > 0);
	if(largestFileSize == 0)
		return;

	TShared<DataStream> stream = FileSystem::OpenFile(largestFilePath, FileAccessFlag::Read | FileAccessFlag::Async);
	B3D_TEST_ASSERT(stream != nullptr);
	if(stream == nullptr)
		return;

	constexpr u64 kMaxByteCount = 64 * 1024 * 1024;
	const size_t byteCount = (size_t)std::min(largestFileSize, kMaxByteCount);

	// Synchronous read of the whole range
	Vector<u8> expectedBytes(byteCount);
	B3D_TEST_ASSERT(stream->Read(expectedBytes.data(), byteCount) == byteCount);

	// Large reads from the application mount can use a different I/O path than reads from temporary storage.
	{
		auto unbuffered = FileSystem::OpenFile(largestFilePath, FileAccessFlag::Read | FileAccessFlag::Unbuffered);
		B3D_TEST_ASSERT(unbuffered != nullptr);
		if(unbuffered)
		{
			const size_t length = std::min<size_t>(byteCount, 1024 * 1024);
			auto op = unbuffered->ReadAsync(0, length);
			op.BlockUntilComplete();
			const auto data = op.GetReturnValue();
			B3D_TEST_ASSERT(data && data->Size() == length && std::memcmp(data->Data(), expectedBytes.data(), length) == 0);
		}
	}

	// Asynchronous read of the whole range
	{
		TAsyncOp<TShared<MemoryDataStream>> op = stream->ReadAsync(0, byteCount);
		op.BlockUntilComplete();

		TShared<MemoryDataStream> data = op.GetReturnValue();
		B3D_TEST_ASSERT(data != nullptr && data->Size() == byteCount);
		if(data != nullptr && data->Size() == byteCount)
			B3D_TEST_ASSERT(std::memcmp(data->Data(), expectedBytes.data(), byteCount) == 0);
	}

	// Asynchronous reads in chunks, one at a time
	{
		constexpr size_t kChunkByteCount = 32 * 1024;

		Vector<u8> chunkedBytes(byteCount);
		for(size_t offset = 0; offset < byteCount; offset += kChunkByteCount)
		{
			const size_t readByteCount = std::min(kChunkByteCount, byteCount - offset);

			TAsyncOp<TShared<MemoryDataStream>> op = stream->ReadAsync(offset, readByteCount, DataRange(chunkedBytes.data() + offset, readByteCount));
			op.BlockUntilComplete();

			TShared<MemoryDataStream> data = op.GetReturnValue();
			B3D_TEST_ASSERT(data != nullptr && data->Size() == readByteCount);
			if(data == nullptr || data->Size() != readByteCount)
				return;
		}

		B3D_TEST_ASSERT(chunkedBytes == expectedBytes);
	}

	// Concurrent asynchronous reads, into user memory
	{
		constexpr size_t kConcurrentReadCount = 16;
		const size_t concurrentByteCount = byteCount / kConcurrentReadCount;

		Vector<u8> concurrentBytes(byteCount);
		Vector<TAsyncOp<TShared<MemoryDataStream>>> ops;
		ops.reserve(kConcurrentReadCount + 1);
		for(size_t readIndex = 0; readIndex < kConcurrentReadCount; ++readIndex)
		{
			const size_t offset = readIndex * concurrentByteCount;
			ops.push_back(stream->ReadAsync(offset, concurrentByteCount, DataRange(concurrentBytes.data() + offset, concurrentByteCount)));
		}

		const size_t lastOffset = kConcurrentReadCount * concurrentByteCount;
		ops.push_back(stream->ReadAsync(lastOffset, byteCount - lastOffset, DataRange(concurrentBytes.data() + lastOffset, byteCount - lastOffset)));

		for(TAsyncOp<TShared<MemoryDataStream>>& op : ops)
		{
			op.BlockUntilComplete();
			B3D_TEST_ASSERT(op.GetReturnValue() != nullptr);
		}

		B3D_TEST_ASSERT(concurrentBytes == expectedBytes);
	}
}

void FileSystemTestSuite::TestFileSharingModes()
{
	const Path path = mTestDirectory + "file-sharing-modes";
	CreateFile(path, "unchanged");
	LoggingScope logScope(*this);
	logScope.IgnoreWarning("Failed to open file");
	logScope.IgnoreError("Failed to open file");
	logScope.IgnoreError("Failed to acquire");

	// Use read/write handles for writers so successful opens leave the test file intact.
	const FileAccessFlags read = FileAccessFlag::Read;
	const FileAccessFlags write = read | FileAccessFlag::Write;
	struct Mode
	{
		const char* Name;
		FileAccessFlags Access;
		bool Compatible[5];
	};

	// Each row lists the second opens allowed while that mode is held, in the same order as the rows.
	const Mode modes[] = {
		{ "reader",            read,                              { true,  true,  true,  false, false } },
		{ "unbuffered reader", read | FileAccessFlag::Unbuffered, { true,  true,  true,  false, false } },
		{ "shared reader",     read | FileAccessFlag::Shared,     { true,  true,  true,  false, true  } },
		{ "exclusive writer",  write,                             { false, false, false, false, false } },
		{ "shared writer",     write | FileAccessFlag::Shared,    { false, false, true,  false, true  } }
	};

	for(const Mode& first : modes)
	{
		const auto stream = FileSystem::OpenFile(path, first.Access);
		B3D_TEST_ASSERT_MSG(stream != nullptr, first.Name);
		if(!stream)
			continue;

		for(size_t i = 0; i < std::size(modes); ++i)
		{
			const auto second = FileSystem::OpenFile(path, modes[i].Access);
			B3D_TEST_ASSERT_MSG((second != nullptr) == first.Compatible[i], String(first.Name) + " then " + modes[i].Name);
		}

		// A refused write-only open must fail before truncating the file.
		B3D_TEST_ASSERT(!FileSystem::CreateAndOpenFile(path));
		if(!first.Access.IsSet(FileAccessFlag::Shared))
			B3D_TEST_ASSERT(!FileSystem::CreateAndOpenFile(path, FileAccessFlag::Write | FileAccessFlag::Shared));
	}

	B3D_TEST_ASSERT(ReadFile(path) == "unchanged");
}

void FileSystemTestSuite::TestUnbufferedReads()
{
	const Path path = mTestDirectory + "unbuffered-reads";
	// Cross both the scratch buffer boundary and Linux's 16 MiB submission limit.
	constexpr size_t fileSize = 17 * 1024 * 1024 + 73;
	MemoryDataStream contents(fileSize);
	for(size_t byteIndex = 0; byteIndex < fileSize; byteIndex++)
		contents.Data()[byteIndex] = (u8)(byteIndex * 37 + byteIndex / 251);

	CreateBinaryFile(path, contents.Data(), fileSize);

	const FileAccessFlags read = FileAccessFlag::Read | FileAccessFlag::Unbuffered;
	static constexpr size_t alignment = 4096;
	u8* allocation = static_cast<u8*>(B3DAllocateAligned(fileSize + 2 * alignment, alignment));
	for(FileAccessFlags access : { read, read | FileAccessFlag::Async })
	{
		TShared<DataStream> stream = FileSystem::OpenFile(path, access);
		B3D_TEST_ASSERT(stream != nullptr);
		if(!stream)
			continue;

		B3D_TEST_ASSERT(stream->Size() == fileSize);
		B3D_TEST_ASSERT(stream->Seek(7) == 7);
		B3D_TEST_ASSERT(stream->Skip(4) == 4);
		B3D_TEST_ASSERT(stream->Read(allocation, 5) == 5);
		B3D_TEST_ASSERT(memcmp(allocation, contents.Data() + 11, 5) == 0);
		B3D_TEST_ASSERT(stream->Read(allocation, 9) == 9);
		B3D_TEST_ASSERT(memcmp(allocation, contents.Data() + 16, 9) == 0);

		const auto fnCheckRange = [this, &stream, &contents, allocation](size_t offset, size_t byteCount, size_t misalignment)
		{
			u8* destination = allocation + alignment + misalignment;
			const size_t expected = std::min(byteCount, contents.Size() - offset);
			constexpr u8 sentinel = 0xCD;

			memset(destination - 1, sentinel, byteCount + 2);
			B3D_TEST_ASSERT(stream->Seek(offset) == offset);
			B3D_TEST_ASSERT(stream->Read(destination, byteCount) == expected);
			B3D_TEST_ASSERT(stream->Tell() == offset + expected);
			B3D_TEST_ASSERT(stream->Eof() == (expected < byteCount));
			B3D_TEST_ASSERT(memcmp(destination, contents.Data() + offset, expected) == 0);
			B3D_TEST_ASSERT(destination[-1] == sentinel && destination[expected] == sentinel);

			memset(destination - 1, sentinel, byteCount + 2);
			auto suppliedRead = stream->ReadAsync(offset, byteCount, DataRange(destination, byteCount));
			auto ownedRead = stream->ReadAsync(offset, byteCount);

			suppliedRead.BlockUntilComplete();
			ownedRead.BlockUntilComplete();
			const auto supplied = suppliedRead.GetReturnValue();
			const auto owned = ownedRead.GetReturnValue();

			B3D_TEST_ASSERT(supplied && supplied->Data() == destination && supplied->Size() == expected);
			B3D_TEST_ASSERT(memcmp(destination, contents.Data() + offset, expected) == 0);
			B3D_TEST_ASSERT(destination[-1] == sentinel && destination[expected] == sentinel);
			B3D_TEST_ASSERT(owned && owned->Size() == expected && memcmp(owned->Data(), contents.Data() + offset, expected) == 0);
			if(offset == 4096)
				B3D_TEST_ASSERT(owned && (uintptr_t)owned->Data() % 512 == 0);

			B3D_TEST_ASSERT(stream->Tell() == offset + expected);
			B3D_TEST_ASSERT(stream->Eof() == (expected < byteCount));
		};

		fnCheckRange(4096, 8192, 0);
		fnCheckRange(0, fileSize - 73, 0);
		fnCheckRange(4096, 8193, 0);
		fnCheckRange(4095, 2, 0);
		fnCheckRange(512, 512, 1);
		fnCheckRange(13, fileSize - 13, 3);
		fnCheckRange(fileSize - 17, 100, 1);

		B3D_TEST_ASSERT(stream->Read(allocation, 1) == 0);
		B3D_TEST_ASSERT(stream->Seek(fileSize + 1) == fileSize + 1);
		B3D_TEST_ASSERT(stream->Read(allocation, 1) == 0 && stream->Eof());
		auto pastEnd = stream->ReadAsync(fileSize + 1, 100);
		auto empty = stream->ReadAsync(13, 0);
		B3D_TEST_ASSERT(pastEnd.HasCompleted() && pastEnd.GetReturnValue() && pastEnd.GetReturnValue()->Size() == 0);
		B3D_TEST_ASSERT(empty.HasCompleted() && empty.GetReturnValue() && empty.GetReturnValue()->Size() == 0);

		auto tooSmall = stream->ReadAsync(0, 1024, DataRange(allocation, 1023));
		B3D_TEST_ASSERT(tooSmall.HasCompleted() && !tooSmall.GetReturnValue());

		// A synchronous read must advance its own cursor independently of the positioned read in flight.
		stream->Seek(7);
		auto pending = stream->ReadAsync(0, fileSize, DataRange(allocation + 1, fileSize));
		u8 sample[9];
		B3D_TEST_ASSERT(stream->Read(sample, sizeof(sample)) == sizeof(sample));
		B3D_TEST_ASSERT(stream->Tell() == 7 + sizeof(sample));
		B3D_TEST_ASSERT(memcmp(sample, contents.Data() + 7, sizeof(sample)) == 0);

		// Close may cancel between chunks. The destination must be safe to reuse as soon as Close returns.
		stream->Close();
		B3D_TEST_ASSERT(pending.HasCompleted());
		const auto result = pending.GetReturnValue();
		B3D_TEST_ASSERT(!result || (result->Size() == fileSize && memcmp(allocation + 1, contents.Data(), fileSize) == 0));
	}

	B3DFreeAligned(allocation);
}

void FileSystemTestSuite::TestUnbufferedFileSharing()
{
	const Path path = mTestDirectory + "unbuffered-sharing";
	const FileAccessFlags read = FileAccessFlag::Read | FileAccessFlag::Unbuffered;
	const FileAccessFlags readWrite = FileAccessFlag::Read | FileAccessFlag::Write;
	const String content = "unchanged";
	CreateFile(path, content);

	LoggingScope logScope(*this);
	logScope.IgnoreWarning("Failed to open file");
	logScope.IgnoreError("Failed to open file");
	logScope.IgnoreError("Unbuffered file access");
	logScope.IgnoreError("Failed to acquire");

	B3D_TEST_ASSERT(!FileSystem::OpenFile(path, FileAccessFlag::Unbuffered));
	B3D_TEST_ASSERT(!FileSystem::CreateAndOpenFile(path, FileAccessFlag::Write | FileAccessFlag::Unbuffered));
	B3D_TEST_ASSERT(!FileSystem::OpenFile(path, read | FileAccessFlag::Write));
	B3D_TEST_ASSERT(!FileSystem::OpenFile(path, read | FileAccessFlag::Shared));
	B3D_TEST_ASSERT(ReadFile(path) == content);

	auto stream = FileSystem::OpenFile(path, read | FileAccessFlag::Async);
	B3D_TEST_ASSERT(stream != nullptr);
	if(!stream)
		return;

	auto clone = stream->Clone();
	B3D_TEST_ASSERT(FileSystem::OpenFile(path) != nullptr);
	B3D_TEST_ASSERT(!FileSystem::OpenFile(path, readWrite | FileAccessFlag::Shared));
	B3D_TEST_ASSERT(!FileSystem::CreateAndOpenFile(path));
	B3D_TEST_ASSERT(!FileSystem::CreateAndOpenFile(path, FileAccessFlag::Write | FileAccessFlag::Shared));

	stream->Close();
	B3D_TEST_ASSERT(!FileSystem::OpenFile(path, readWrite));
	B3D_TEST_ASSERT(clone && clone->GetAsString() == content);
	if(clone)
	{
		auto readFromClone = clone->ReadAsync(1, content.size());
		readFromClone.BlockUntilComplete();
		const auto data = readFromClone.GetReturnValue();
		B3D_TEST_ASSERT(data && data->Size() == content.size() - 1 && memcmp(data->Data(), content.data() + 1, data->Size()) == 0);
	}
	clone = nullptr;
	B3D_TEST_ASSERT(FileSystem::OpenFile(path, readWrite) != nullptr);

	auto sharedWriter = FileSystem::OpenFile(path, readWrite | FileAccessFlag::Shared);
	B3D_TEST_ASSERT(sharedWriter != nullptr);
	B3D_TEST_ASSERT(!FileSystem::OpenFile(path, read));
}

void FileSystemTestSuite::TestReadAfterDescriptorEviction()
{
	// More readers than a process is guaranteed to hold descriptors for, on distinct files, so that a platform which closes
	// idle descriptors has to reopen the right file for each reader.
	constexpr u32 kReaderCount = 300;

	const String contentPrefix = "descriptor-eviction-";

	for(u32 readerIndex = 0; readerIndex < kReaderCount; ++readerIndex)
	{
		const Path path = mTestDirectory + ("eviction-" + ToString(readerIndex));
		CreateFile(path, contentPrefix + ToString(readerIndex));
	}

	// Force descriptor eviction independently for buffered and unbuffered readers.
	const FileAccessFlags read = FileAccessFlag::Read;
	for(FileAccessFlags access : { read, read | FileAccessFlag::Unbuffered })
	{
		Vector<TShared<DataStream>> readers;
		readers.reserve(kReaderCount);
		for(u32 readerIndex = 0; readerIndex < kReaderCount; ++readerIndex)
		{
			const Path path = mTestDirectory + ("eviction-" + ToString(readerIndex));
			TShared<DataStream> reader = FileSystem::OpenFile(path, access);
			B3D_TEST_ASSERT(reader != nullptr);
			if(reader == nullptr)
				return;

			readers.push_back(std::move(reader));
		}

		for(u32 readerIndex = 0; readerIndex < kReaderCount; ++readerIndex)
		{
			const String expectedContent = contentPrefix + ToString(readerIndex);
			String content(expectedContent.size(), '\0');
			B3D_TEST_ASSERT(readers[readerIndex]->Read(content.data(), content.size()) == content.size());
			B3D_TEST_ASSERT(content == expectedContent);
		}
	}
}

void FileSystemTestSuite::TestPathCaseInsensitivity()
{
	const std::hash<Path> hash;

	const Path path("Data/Textures/Image.PNG");
	const Path differentCase("dATA/textures/iMAGE.png");
	B3D_TEST_ASSERT(path == differentCase)
	B3D_TEST_ASSERT(hash(path) == hash(differentCase))
	B3D_TEST_ASSERT(!path.Equals(differentCase, true))
	B3D_TEST_ASSERT(path.Equals(path, true))
	B3D_TEST_ASSERT(path != Path("Data/Textures/Image.PNH"))
	B3D_TEST_ASSERT(path != Path("Data/Textures/[mage.PNG"))

	// The names contain C and S with a caron, in upper and lower case
	const Path nonAscii("Data/\xC4\x8C" "AROBNA/\xC5\xA0uma.png");
	const Path nonAsciiDifferentCase("data/\xC4\x8D" "arobna/\xC5\xA1UMA.PNG");
	B3D_TEST_ASSERT(nonAscii == nonAscii)
	B3D_TEST_ASSERT(nonAscii != Path("Data/Carobna/Suma.png"))
#if B3D_PLATFORM_WIN32
	B3D_TEST_ASSERT(nonAscii == nonAsciiDifferentCase)
#endif
	B3D_TEST_ASSERT(nonAscii != nonAsciiDifferentCase || hash(nonAscii) == hash(nonAsciiDifferentCase))
}

void FileSystemTestSuite::TestExistsYesFile()
{
	Path path = mTestDirectory + "plop";
	CreateEmptyFile(path);
	B3D_TEST_ASSERT(FileSystem::Exists(path));
	FileSystem::Remove(path);
}

void FileSystemTestSuite::TestExistsYesDir()
{
	Path path = mTestDirectory + "plop/";
	FileSystem::CreateFolder(path);
	B3D_TEST_ASSERT(FileSystem::Exists(path));
	FileSystem::Remove(path);
}

void FileSystemTestSuite::TestExistsNo()
{
	B3D_TEST_ASSERT(!FileSystem::Exists(Path("this-file-does-not-exist")));
}

void FileSystemTestSuite::TestGetFileSizeZero()
{
	Path path = mTestDirectory + "file-size-test-1";
	CreateEmptyFile(path);
	B3D_TEST_ASSERT(FileSystem::GetFileSize(path) == 0);
	FileSystem::Remove(path);
}

void FileSystemTestSuite::TestGetFileSizeNotZero()
{
	Path path = mTestDirectory + "file-size-test-2";
	CreateFile(path, "0123456789");
	B3D_TEST_ASSERT(FileSystem::GetFileSize(path) == 10);
	FileSystem::Remove(path);
}

void FileSystemTestSuite::TestIsFileYes()
{
	Path path = mTestDirectory + "some-file-1";
	CreateEmptyFile(path);
	B3D_TEST_ASSERT(FileSystem::IsFile(path));
}

void FileSystemTestSuite::TestIsFileNo()
{
	Path path = mTestDirectory + "some-directory-1/";
	FileSystem::CreateFolder(path);
	B3D_TEST_ASSERT(!FileSystem::IsFile(path));
}

void FileSystemTestSuite::TestIsDirectoryYes()
{
	Path path = mTestDirectory + "some-directory-2/";
	FileSystem::CreateFolder(path);
	B3D_TEST_ASSERT(FileSystem::IsFolder(path));
}

void FileSystemTestSuite::TestIsDirectoryNo()
{
	Path path = mTestDirectory + "some-file-2";
	CreateEmptyFile(path);
	B3D_TEST_ASSERT(!FileSystem::IsFolder(path));
}

void FileSystemTestSuite::TestRemoveFile()
{
	Path path = mTestDirectory + "file-to-remove";
	CreateEmptyFile(path);
	B3D_TEST_ASSERT(FileSystem::Exists(path));
	B3D_TEST_ASSERT(FileSystem::Remove(path));
	B3D_TEST_ASSERT(!FileSystem::Exists(path));
}

void FileSystemTestSuite::TestRemoveDirectory()
{
	Path path = mTestDirectory + "directory-to-remove/";
	FileSystem::CreateFolder(path);
	B3D_TEST_ASSERT(FileSystem::Exists(path));
	FileSystem::Remove(path, true);
	B3D_TEST_ASSERT(!FileSystem::Exists(path));
}

void FileSystemTestSuite::TestMove()
{
	Path source = mTestDirectory + "move-source-1";
	Path destination = mTestDirectory + "move-destination-1";
	CreateFile(source, "move-data-source-1");
	B3D_TEST_ASSERT(FileSystem::Exists(source));
	B3D_TEST_ASSERT(!FileSystem::Exists(destination));
	FileSystem::Move(source, destination);
	B3D_TEST_ASSERT(!FileSystem::Exists(source));
	B3D_TEST_ASSERT(FileSystem::Exists(destination));
	B3D_TEST_ASSERT(ReadFile(destination) == "move-data-source-1");
}

void FileSystemTestSuite::TestMoveOverwriteExisting()
{
	Path source = mTestDirectory + "move-source-2";
	Path destination = mTestDirectory + "move-destination-2";
	CreateFile(source, "move-data-source-2");
	CreateFile(destination, "move-data-destination-2");
	B3D_TEST_ASSERT(FileSystem::Exists(source));
	B3D_TEST_ASSERT(FileSystem::Exists(destination));
	FileSystem::Move(source, destination, true);
	B3D_TEST_ASSERT(!FileSystem::Exists(source));
	B3D_TEST_ASSERT(FileSystem::Exists(destination));
	B3D_TEST_ASSERT(ReadFile(destination) == "move-data-source-2");
}

void FileSystemTestSuite::TestMoveNoOverwriteExisting()
{
	Path source = mTestDirectory + "move-source-3";
	Path destination = mTestDirectory + "move-destination-3";
	CreateFile(source, "move-data-source-3");
	CreateFile(destination, "move-data-destination-3");
	B3D_TEST_ASSERT(FileSystem::Exists(source));
	B3D_TEST_ASSERT(FileSystem::Exists(destination));

	LoggingScope logScope(*this);
	logScope.ExpectWarning("Move operation failed");
	FileSystem::Move(source, destination, false);

	B3D_TEST_ASSERT(FileSystem::Exists(source));
	B3D_TEST_ASSERT(FileSystem::Exists(destination));
	B3D_TEST_ASSERT(ReadFile(destination) == "move-data-destination-3");
}

void FileSystemTestSuite::TestMoveOverwriteExistingFolder()
{
	const Path parent = mTestDirectory + "move-folders/";
	const Path source = parent + "source/";
	const Path destination = parent + "destination/";
	FileSystem::CreateFolder(parent);
	FileSystem::CreateFolder(source);
	FileSystem::CreateFolder(destination);
	CreateFile(source + "new-file", "new");
	CreateFile(destination + "old-file", "old");

	B3D_TEST_ASSERT(FileSystem::Move(source, destination));
	B3D_TEST_ASSERT(!FileSystem::Exists(source));
	B3D_TEST_ASSERT(ReadFile(destination + "new-file") == "new");
	B3D_TEST_ASSERT(!FileSystem::Exists(destination + "old-file"));

	// The replaced folder isn't left behind under another name
	Vector<Path> files;
	Vector<Path> folders;
	FileSystem::GetChildren(parent, files, folders);
	B3D_TEST_ASSERT(files.empty() && folders.size() == 1);
}

void FileSystemTestSuite::TestMoveFailureKeepsDestination()
{
	const Path parent = mTestDirectory + "move-failure/";
	const Path source = parent + "source";
	const Path destination = parent + "destination";
	FileSystem::CreateFolder(parent);
	CreateFile(destination, "destination");

	LoggingScope logScope(*this);
	logScope.IgnoreError("no file or folder at the old path");
	logScope.IgnoreError("in use");
	logScope.IgnoreError("Sharing violation");

	B3D_TEST_ASSERT(!FileSystem::Move(source, destination));
	B3D_TEST_ASSERT(ReadFile(destination) == "destination");

	CreateFile(source, "source");
	{
		const TShared<DataStream> openSource = FileSystem::OpenFile(source);
		B3D_TEST_ASSERT(openSource != nullptr);
		B3D_TEST_ASSERT(!FileSystem::Move(source, destination));
	}

	B3D_TEST_ASSERT(ReadFile(source) == "source");
	B3D_TEST_ASSERT(ReadFile(destination) == "destination");

	// The source is inside of the folder it would replace
	const Path outerFolder = parent + "outer/";
	const Path innerFile = outerFolder + "inner";
	FileSystem::CreateFolder(outerFolder);
	CreateFile(innerFile, "inner");
	logScope.IgnoreError("is inside of");
	B3D_TEST_ASSERT(!FileSystem::Move(innerFile, outerFolder));
	B3D_TEST_ASSERT(ReadFile(innerFile) == "inner");

	Vector<Path> files;
	Vector<Path> folders;
	FileSystem::GetChildren(parent, files, folders);
	B3D_TEST_ASSERT(files.size() == 2 && folders.size() == 1);
}

void FileSystemTestSuite::TestMoveToSamePath()
{
	const Path path = mTestDirectory + "move-same-path";
	CreateFile(path, "content");

	B3D_TEST_ASSERT(FileSystem::Move(path, path));
	B3D_TEST_ASSERT(ReadFile(path) == "content");

	// The same file on file systems that ignore letter case
	const Path renamedPath = mTestDirectory + "Move-Same-Path";
	B3D_TEST_ASSERT(FileSystem::Move(path, renamedPath));
	B3D_TEST_ASSERT(ReadFile(renamedPath) == "content");
}

void FileSystemTestSuite::TestCopy()
{
	Path source = mTestDirectory + "copy-source-1";
	Path destination = mTestDirectory + "copy-destination-1";
	CreateFile(source, "copy-data-source-1");
	B3D_TEST_ASSERT(FileSystem::Exists(source));
	B3D_TEST_ASSERT(!FileSystem::Exists(destination));
	FileSystem::Copy(source, destination);
	B3D_TEST_ASSERT(FileSystem::Exists(source));
	B3D_TEST_ASSERT(FileSystem::Exists(destination));
	B3D_TEST_ASSERT(ReadFile(source) == "copy-data-source-1");
	B3D_TEST_ASSERT(ReadFile(destination) == "copy-data-source-1");
}

void FileSystemTestSuite::TestCopyRecursive()
{
	// Build a small nested tree under the test directory, copy the whole thing, and verify every file landed at the
	// expected destination path with the expected contents. Exercises FileSystem::Copy's directory-recursion path.
	Path source = mTestDirectory + "copy-recursive-source/";
	Path destination = mTestDirectory + "copy-recursive-destination/";

	FileSystem::CreateFolder(source);
	FileSystem::CreateFolder(source + "sub/");
	FileSystem::CreateFolder(source + "sub/deeper/");
	CreateFile(source + "a.txt", "alpha");
	CreateFile(source + "b.txt", "bravo");
	CreateFile(source + "sub/c.txt", "charlie");
	CreateFile(source + "sub/deeper/d.txt", "delta");

	B3D_TEST_ASSERT(FileSystem::Exists(source));
	B3D_TEST_ASSERT(!FileSystem::Exists(destination));

	const bool ok = FileSystem::Copy(source, destination);
	B3D_TEST_ASSERT(ok);

	// Source must still be present (Copy, not Move) and every child file must exist at the mirrored destination path
	// with the correct content.
	B3D_TEST_ASSERT(FileSystem::Exists(source));
	B3D_TEST_ASSERT(FileSystem::IsFolder(destination));
	B3D_TEST_ASSERT(FileSystem::IsFolder(destination + "sub/"));
	B3D_TEST_ASSERT(FileSystem::IsFolder(destination + "sub/deeper/"));
	B3D_TEST_ASSERT(ReadFile(destination + "a.txt") == "alpha");
	B3D_TEST_ASSERT(ReadFile(destination + "b.txt") == "bravo");
	B3D_TEST_ASSERT(ReadFile(destination + "sub/c.txt") == "charlie");
	B3D_TEST_ASSERT(ReadFile(destination + "sub/deeper/d.txt") == "delta");
}

void FileSystemTestSuite::TestCopyOverwriteExisting()
{
	Path source = mTestDirectory + "copy-source-2";
	Path destination = mTestDirectory + "copy-destination-2";
	CreateFile(source, "copy-data-source-2");
	CreateFile(destination, "copy-data-destination-2");
	B3D_TEST_ASSERT(FileSystem::Exists(source));
	B3D_TEST_ASSERT(FileSystem::Exists(destination));
	FileSystem::Copy(source, destination, true);
	B3D_TEST_ASSERT(FileSystem::Exists(source));
	B3D_TEST_ASSERT(FileSystem::Exists(destination));
	B3D_TEST_ASSERT(ReadFile(source) == "copy-data-source-2");
	B3D_TEST_ASSERT(ReadFile(destination) == "copy-data-source-2");
}

void FileSystemTestSuite::TestCopyNoOverwriteExisting()
{
	Path source = mTestDirectory + "copy-source-3";
	Path destination = mTestDirectory + "copy-destination-3";
	CreateFile(source, "copy-data-source-3");
	CreateFile(destination, "copy-data-destination-3");
	B3D_TEST_ASSERT(FileSystem::Exists(source));
	B3D_TEST_ASSERT(FileSystem::Exists(destination));

	LoggingScope logScope(*this);
	logScope.ExpectWarning("Copy operation failed");
	FileSystem::Copy(source, destination, false);

	B3D_TEST_ASSERT(FileSystem::Exists(source));
	B3D_TEST_ASSERT(FileSystem::Exists(destination));
	B3D_TEST_ASSERT(ReadFile(source) == "copy-data-source-3");
	B3D_TEST_ASSERT(ReadFile(destination) == "copy-data-destination-3");
}

#define B3D_CONTAINS(v, e) (std::find(v.begin(), v.end(), e) != v.end())

void FileSystemTestSuite::TestGetChildren()
{
	Path path = mTestDirectory + "get-children-test/";
	FileSystem::CreateFolder(path);
	FileSystem::CreateFolder(path + "foo/");
	FileSystem::CreateFolder(path + "bar/");
	FileSystem::CreateFolder(path + "baz/");
	CreateEmptyFile(path + "ga");
	CreateEmptyFile(path + "bu");
	CreateEmptyFile(path + "zo");
	CreateEmptyFile(path + "meu");
	Vector<Path> files, directories;
	FileSystem::GetChildren(path, files, directories);
	B3D_TEST_ASSERT(files.size() == 4);
	B3D_TEST_ASSERT(B3D_CONTAINS(files, path + "ga"));
	B3D_TEST_ASSERT(B3D_CONTAINS(files, path + "bu"));
	B3D_TEST_ASSERT(B3D_CONTAINS(files, path + "zo"));
	B3D_TEST_ASSERT(B3D_CONTAINS(files, path + "meu"));
	B3D_TEST_ASSERT(directories.size() == 3);
	B3D_TEST_ASSERT(B3D_CONTAINS(directories, path + "foo"));
	B3D_TEST_ASSERT(B3D_CONTAINS(directories, path + "bar"));
	B3D_TEST_ASSERT(B3D_CONTAINS(directories, path + "baz"));
}

void FileSystemTestSuite::TestGetLastModifiedTime()
{
	std::time_t beforeTime;
	time(&beforeTime);

	Path path = mTestDirectory + "blah1234";
	CreateFile(path, "blah");
	std::time_t mtime = FileSystem::GetLastModifiedTime(path);
	B3D_TEST_ASSERT(mtime >= beforeTime);
	B3D_TEST_ASSERT(mtime <= beforeTime + 10);
}

void FileSystemTestSuite::TestGetTempDirectoryPath()
{
	Path path = FileSystem::GetTemporaryFolderPath();
	/* No judging. */
	B3D_TEST_ASSERT(!path.ToString().empty());
}

void FileSystemTestSuite::TestStreamWriteReadRoundtrip()
{
	Path path = mTestDirectory + "stream-roundtrip";
	const String content = "Hello, platform data stream!";

	{
		TShared<DataStream> out = FileSystem::CreateAndOpenFile(path);
		B3D_TEST_ASSERT(out != nullptr);
		const size_t written = out->Write(content.data(), content.size());
		B3D_TEST_ASSERT(written == content.size());
		out->Close();
	}

	{
		TShared<DataStream> in = FileSystem::OpenFile(path);
		B3D_TEST_ASSERT(in != nullptr);
		B3D_TEST_ASSERT(in->Size() == content.size());

		String buffer;
		buffer.resize(content.size());
		const size_t read = in->Read(&buffer[0], content.size());
		B3D_TEST_ASSERT(read == content.size());
		B3D_TEST_ASSERT(buffer == content);

		in->Seek(7);
		B3D_TEST_ASSERT(in->Tell() == 7);

		const size_t skipped = in->Skip(3);
		B3D_TEST_ASSERT(skipped == 3);
		B3D_TEST_ASSERT(in->Tell() == 10);

		String rest;
		rest.resize(content.size() - 10);
		in->Read(&rest[0], rest.size());
		B3D_TEST_ASSERT(rest == content.substr(10));

		in->Seek(content.size());
		u8 dummy = 0;
		const size_t readPastEnd = in->Read(&dummy, 1);
		B3D_TEST_ASSERT(readPastEnd == 0);
		B3D_TEST_ASSERT(in->Eof());

		in->Close();
	}

	FileSystem::Remove(path);
}

void FileSystemTestSuite::TestMemoryStreamCustomDeleter()
{
	// The deleter must fire exactly once per owned buffer: on Close()/destruction of the owning stream, following the
	// ownership through moves, and never for copies (which get their own default-allocated buffer)
	u32 deleteCount = 0;
	const auto countingDeleter = [&deleteCount](void* memory) { deleteCount++; B3DFree(memory); };

	// Close() invokes the deleter; the destructor afterwards must not invoke it again
	{
		MemoryDataStream stream(B3DAllocate(16), 16, countingDeleter);
		stream.Close();
		B3D_TEST_ASSERT(deleteCount == 1);
	}
	B3D_TEST_ASSERT(deleteCount == 1);

	// Destructor alone invokes the deleter
	deleteCount = 0;
	{
		MemoryDataStream stream(B3DAllocate(16), 16, countingDeleter);
	}
	B3D_TEST_ASSERT(deleteCount == 1);

	// Move transfers the deleter: it fires once when the move target dies, not when the moved-from stream dies
	deleteCount = 0;
	{
		MemoryDataStream target;
		{
			MemoryDataStream source(B3DAllocate(16), 16, countingDeleter);
			target = std::move(source);
		}
		B3D_TEST_ASSERT(deleteCount == 0);
	}
	B3D_TEST_ASSERT(deleteCount == 1);

	// A copy gets its own default-allocated buffer and must not inherit the deleter
	deleteCount = 0;
	{
		MemoryDataStream copy;
		{
			MemoryDataStream source(B3DAllocate(16), 16, countingDeleter);
			source.Write("0123456789ABCDEF", 16);
			source.Seek(0);
			copy = source;
		}
		B3D_TEST_ASSERT(deleteCount == 1);

		char buffer[17] = {};
		B3D_TEST_ASSERT(copy.Read(buffer, 16) == 16);
		B3D_TEST_ASSERT(String(buffer) == "0123456789ABCDEF");
	}
	B3D_TEST_ASSERT(deleteCount == 1);

	// DisownMemory() discards the deleter along with ownership
	deleteCount = 0;
	void* disowned = nullptr;
	{
		MemoryDataStream stream(B3DAllocate(16), 16, countingDeleter);
		disowned = stream.DisownMemory();
	}
	B3D_TEST_ASSERT(deleteCount == 0);
	B3DFree(disowned);
}

void FileSystemTestSuite::TestMemoryStreamDeleterFixedCapacity()
{
	// A deleter-owned buffer can't be reallocated by the stream, so writes past the end must clamp (like a non-owning
	// stream) rather than grow the buffer
	u32 deleteCount = 0;
	{
		MemoryDataStream stream(B3DAllocate(8), 8, [&deleteCount](void* memory) { deleteCount++; B3DFree(memory); });

		const size_t written = stream.Write("0123456789ABCDEF", 16);
		B3D_TEST_ASSERT(written == 8);
		B3D_TEST_ASSERT(stream.Size() == 8);
		B3D_TEST_ASSERT(stream.Tell() == 8);

		// Further writes at the end produce nothing
		B3D_TEST_ASSERT(stream.Write("x", 1) == 0);

		stream.Seek(0);
		char buffer[9] = {};
		B3D_TEST_ASSERT(stream.Read(buffer, 8) == 8);
		B3D_TEST_ASSERT(String(buffer) == "01234567");
	}
	B3D_TEST_ASSERT(deleteCount == 1);
}

void FileSystemTestSuite::TestMemoryStreamSizedConstructor()
{
	static constexpr size_t kByteCount = 16;

	MemoryDataStream stream(kByteCount);
	B3D_TEST_ASSERT(stream.Size() == kByteCount);
	B3D_TEST_ASSERT(stream.Tell() == 0);
	B3D_TEST_ASSERT(!stream.Eof());

	memcpy(stream.Data(), "0123456789ABCDEF", kByteCount);

	// A non-owning clone wraps the reported size, so it must see the bytes filled through Data()
	{
		const TShared<DataStream> referencingClone = stream.Clone(false);

		String clonedContent;
		clonedContent.resize(kByteCount);
		B3D_TEST_ASSERT(referencingClone->Read(&clonedContent[0], kByteCount) == kByteCount);
		B3D_TEST_ASSERT(clonedContent == "0123456789ABCDEF");
	}

	// Growing the buffer must keep the bytes filled through Data()
	stream.Seek(kByteCount);
	B3D_TEST_ASSERT(stream.Write("GH", 2) == 2);
	B3D_TEST_ASSERT(stream.Size() == kByteCount + 2);
	B3D_TEST_ASSERT(String((const char*)stream.Data(), stream.Size()) == "0123456789ABCDEFGH");

	MemoryDataStream emptyStream((size_t)0);
	B3D_TEST_ASSERT(emptyStream.Size() == 0);
	B3D_TEST_ASSERT(emptyStream.Eof());
}

void FileSystemTestSuite::TestMemoryStreamCopy()
{
	const String content = "memory-stream-copy";

	MemoryDataStream source(content.size());
	memcpy(source.Data(), content.data(), content.size());

	MemoryDataStream copyAssigned;
	copyAssigned = source;
	B3D_TEST_ASSERT(copyAssigned.Data() != source.Data());
	B3D_TEST_ASSERT(String((const char*)copyAssigned.Data(), copyAssigned.Size()) == content);

	MemoryDataStream fullCopy(source);
	B3D_TEST_ASSERT(fullCopy.Data() != source.Data());
	B3D_TEST_ASSERT(String((const char*)fullCopy.Data(), fullCopy.Size()) == content);
	B3D_TEST_ASSERT(source.Eof());

	// Copying from a partially-read source carries over only the remaining bytes, and reports that shorter size
	static constexpr size_t kConsumedByteCount = 7;
	source.Seek(kConsumedByteCount);

	MemoryDataStream partialCopy(source);
	B3D_TEST_ASSERT(String((const char*)partialCopy.Data(), partialCopy.Size()) == content.substr(kConsumedByteCount));

	const TShared<DataStream> sharedSource = source.Clone(false);
	sharedSource->Seek(kConsumedByteCount);

	MemoryDataStream partialSharedCopy(sharedSource);
	B3D_TEST_ASSERT(String((const char*)partialSharedCopy.Data(), partialSharedCopy.Size()) == content.substr(kConsumedByteCount));

	// Unlike a copy, a clone covers all of the data, whatever the source's read position, and leaves that position alone
	source.Seek(kConsumedByteCount);

	const TShared<DataStream> clone = source.Clone();
	B3D_TEST_ASSERT(clone->Tell() == 0);
	B3D_TEST_ASSERT(clone->Size() == content.size());
	B3D_TEST_ASSERT(source.Tell() == kConsumedByteCount);

	String clonedContent;
	clonedContent.resize(content.size());
	B3D_TEST_ASSERT(clone->Read(&clonedContent[0], content.size()) == content.size());
	B3D_TEST_ASSERT(clonedContent == content);
	B3D_TEST_ASSERT(source.Tell() == kConsumedByteCount);
}

void FileSystemTestSuite::TestMemoryStreamSeekPastCapacity()
{
	MemoryDataStream stream((size_t)10);
	memcpy(stream.Data(), "0123456789", 10);

	// The target is an absolute position, regardless of where the cursor is or how much room the buffer has
	B3D_TEST_ASSERT(stream.Seek(25) == 25);
	B3D_TEST_ASSERT(stream.Tell() == 25);
	B3D_TEST_ASSERT(stream.Size() == 25);
	B3D_TEST_ASSERT(memcmp(stream.Data(), "0123456789", 10) == 0);

	B3D_TEST_ASSERT(stream.Seek(8) == 8);
	B3D_TEST_ASSERT(stream.Seek(100) == 100);
	B3D_TEST_ASSERT(stream.Tell() == 100);
	B3D_TEST_ASSERT(stream.Size() == 100);
	B3D_TEST_ASSERT(memcmp(stream.Data(), "0123456789", 10) == 0);

	// A buffer that can't be reallocated clamps to its end
	char fixedBuffer[8];
	MemoryDataStream fixedStream(fixedBuffer, sizeof(fixedBuffer));
	B3D_TEST_ASSERT(fixedStream.Seek(100) == sizeof(fixedBuffer));
	B3D_TEST_ASSERT(fixedStream.Size() == sizeof(fixedBuffer));
}

void FileSystemTestSuite::TestFileStreamClone()
{
	const Path path = mTestDirectory + "stream-clone";
	const String content = "file-stream-clone";
	CreateFile(path, content);

	// A clone of a read-only stream is readable straight away, with a cursor independent from the original
	{
		const TShared<DataStream> source = FileSystem::OpenFile(path);
		B3D_TEST_ASSERT(source != nullptr);
		source->Skip(5);

		const TShared<DataStream> clone = source->Clone();
		B3D_TEST_ASSERT(clone->Tell() == 0);
		B3D_TEST_ASSERT(clone->Size() == content.size());

		String clonedContent;
		clonedContent.resize(content.size());
		B3D_TEST_ASSERT(clone->Read(&clonedContent[0], content.size()) == content.size());
		B3D_TEST_ASSERT(clonedContent == content);
		B3D_TEST_ASSERT(source->Tell() == 5);
	}

	// Cloning a writable stream must not truncate the file being written
	{
		const TShared<DataStream> writer = FileSystem::CreateAndOpenFile(path);
		B3D_TEST_ASSERT(writer != nullptr);
		writer->Write(content.data(), content.size());

		const TShared<DataStream> clone = writer->Clone();
		writer->Write(content.data(), content.size());
		writer->Close();
	}

	{
		const TShared<DataStream> reader = FileSystem::OpenFile(path);
		B3D_TEST_ASSERT(reader != nullptr);
		B3D_TEST_ASSERT(reader->Size() == content.size() * 2);
	}

	FileSystem::Remove(path);
}

void FileSystemTestSuite::TestSerializedDataBlockFileStream()
{
	static constexpr u32 kOffset = 4;
	static constexpr u32 kSize = 8;

	const Path path = mTestDirectory + "data-block-stream";
	const String content = "0123456789ABCDEF";
	CreateFile(path, content);

	{
		const TShared<SerializedDataBlock> fileBlock = B3DMakeShared<SerializedDataBlock>();
		fileBlock->Stream = FileSystem::OpenFile(path);
		fileBlock->Offset = kOffset;
		fileBlock->Size = kSize;

		const TShared<MemoryDataStream> memoryStream = B3DMakeShared<MemoryDataStream>(content.size());
		memcpy(memoryStream->Data(), content.data(), content.size());

		const TShared<SerializedDataBlock> memoryBlock = B3DMakeShared<SerializedDataBlock>();
		memoryBlock->Stream = memoryStream;
		memoryBlock->Offset = kOffset;
		memoryBlock->Size = kSize;

		B3D_TEST_ASSERT(fileBlock->Equals(memoryBlock));
		B3D_TEST_ASSERT(memoryBlock->Equals(fileBlock));
		B3D_TEST_ASSERT(fileBlock->CalculateHash() == memoryBlock->CalculateHash());

		LoggingScope logs(*this);
		logs.ExpectWarning("Cloning a file stream");

		const TShared<SerializedDataBlock> clone = std::static_pointer_cast<SerializedDataBlock>(fileBlock->Clone(true));
		const TShared<MemoryDataStream> cloneStream = std::static_pointer_cast<MemoryDataStream>(clone->Stream);
		B3D_TEST_ASSERT(String((const char*)cloneStream->Data(), cloneStream->Size()) == content.substr(kOffset, kSize));

		memoryStream->Data()[kOffset] ^= 0xFF;
		B3D_TEST_ASSERT(!fileBlock->Equals(memoryBlock));
	}

	FileSystem::Remove(path);
}

void FileSystemTestSuite::TestOpenFileMissing()
{
	Path path = mTestDirectory + "this-file-really-does-not-exist";

	LoggingScope logScope(*this);
	logScope.ExpectWarning("Failed to open file");

	TShared<DataStream> stream = FileSystem::OpenFile(path);
	B3D_TEST_ASSERT(stream == nullptr);
}

void FileSystemTestSuite::TestOpenFileAsyncRead()
{
	Path path = mTestDirectory + "async-read";
	const String content = "0123456789ABCDEFabcdef";
	CreateFile(path, content);

	TShared<DataStream> stream = FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Async);
	B3D_TEST_ASSERT(stream != nullptr);
	B3D_TEST_ASSERT(stream->Size() == content.size());

	TAsyncOp<TShared<MemoryDataStream>> op = stream->ReadAsync(0, content.size());
	op.BlockUntilComplete();

	TShared<MemoryDataStream> data = op.GetReturnValue();
	B3D_TEST_ASSERT(data != nullptr);
	B3D_TEST_ASSERT(data->Size() == content.size());
	B3D_TEST_ASSERT(String((const char*)data->Data(), data->Size()) == content);

	// Read a slice from a non-zero offset.
	TAsyncOp<TShared<MemoryDataStream>> sliceOp = stream->ReadAsync(10, 6);
	sliceOp.BlockUntilComplete();

	TShared<MemoryDataStream> slice = sliceOp.GetReturnValue();
	B3D_TEST_ASSERT(slice != nullptr);
	B3D_TEST_ASSERT(slice->Size() == 6);
	B3D_TEST_ASSERT(String((const char*)slice->Data(), slice->Size()) == content.substr(10, 6));

	stream->Close();
	FileSystem::Remove(path);
}

void FileSystemTestSuite::TestOpenFileAsyncUserMemory()
{
	Path path = mTestDirectory + "async-usermem";
	const String content = "user-supplied-memory-test";
	CreateFile(path, content);

	TShared<DataStream> stream = FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Async);
	B3D_TEST_ASSERT(stream != nullptr);

	Vector<u8> buffer(content.size(), 0);
	DataRange range(buffer.data(), buffer.size());

	TAsyncOp<TShared<MemoryDataStream>> op = stream->ReadAsync(0, content.size(), range);
	op.BlockUntilComplete();

	TShared<MemoryDataStream> data = op.GetReturnValue();
	B3D_TEST_ASSERT(data != nullptr);
	B3D_TEST_ASSERT(data->Size() == content.size());

	// The returned stream should wrap the caller-supplied memory, which should now hold the file contents.
	B3D_TEST_ASSERT(data->Data() == buffer.data());
	B3D_TEST_ASSERT(String((const char*)buffer.data(), content.size()) == content);

	stream->Close();
	FileSystem::Remove(path);
}

void FileSystemTestSuite::TestOpenFileAsyncEof()
{
	Path path = mTestDirectory + "async-eof";
	const String content = "short";
	CreateFile(path, content);

	TShared<DataStream> stream = FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Async);
	B3D_TEST_ASSERT(stream != nullptr);

	// Request more bytes than remain past the offset; should return only the available bytes.
	TAsyncOp<TShared<MemoryDataStream>> partialOp = stream->ReadAsync(3, 100);
	partialOp.BlockUntilComplete();

	TShared<MemoryDataStream> partial = partialOp.GetReturnValue();
	B3D_TEST_ASSERT(partial != nullptr);
	B3D_TEST_ASSERT(partial->Size() == content.size() - 3);
	B3D_TEST_ASSERT(String((const char*)partial->Data(), partial->Size()) == content.substr(3));

	// Read entirely past the end of file; should return an empty stream.
	TAsyncOp<TShared<MemoryDataStream>> eofOp = stream->ReadAsync(100, 10);
	eofOp.BlockUntilComplete();

	TShared<MemoryDataStream> eof = eofOp.GetReturnValue();
	B3D_TEST_ASSERT(eof != nullptr);
	B3D_TEST_ASSERT(eof->Size() == 0);

	stream->Close();
	FileSystem::Remove(path);
}

void FileSystemTestSuite::TestAsyncConcurrentReads()
{
	// Issue many ReadAsync calls back-to-back without blocking between them, then collect each result and verify the
	// slice content. On Linux this stresses the shared LinuxFileIOManager's MPSC submit path; on Win32 and macOS it
	// exercises the per-stream outstanding-read counter and concurrent completion-callback bookkeeping.
	Path path = mTestDirectory + "async-concurrent";

	constexpr size_t fileSize = 256 * 1024;
	Vector<u8> fileBytes(fileSize);
	for(size_t i = 0; i < fileSize; i++)
		fileBytes[i] = (u8)((i * 31u + 7u) & 0xff); // Cheap deterministic pattern.
	CreateBinaryFile(path, fileBytes.data(), fileBytes.size());

	TShared<DataStream> stream = FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Async);
	B3D_TEST_ASSERT(stream != nullptr);

	constexpr int numReads = 16;
	constexpr size_t sliceSize = fileSize / numReads;

	Vector<TAsyncOp<TShared<MemoryDataStream>>> ops;
	ops.reserve(numReads);
	for(int i = 0; i < numReads; i++)
		ops.push_back(stream->ReadAsync(i * sliceSize, sliceSize));

	for(int i = 0; i < numReads; i++)
	{
		ops[i].BlockUntilComplete();
		TShared<MemoryDataStream> data = ops[i].GetReturnValue();
		B3D_TEST_ASSERT(data != nullptr);
		B3D_TEST_ASSERT(data->Size() == sliceSize);

		const u8* bytes = (const u8*)data->Data();
		for(size_t j = 0; j < sliceSize; j++)
			B3D_TEST_ASSERT(bytes[j] == fileBytes[i * sliceSize + j]);
	}

	stream->Close();
	FileSystem::Remove(path);
}

void FileSystemTestSuite::TestAsyncCloseWhileInFlight()
{
	// Issue a handful of reads then immediately call Close() *before* blocking on any of them. Each op must finalize
	// (either with correct data or null if cancelled); the test fails only if Close hangs, an op never completes, or
	// completed data is corrupt. The reads are sized to give the kernel a fair chance of having work outstanding at
	// the moment Close runs, but the test stays meaningful even when every read happens to complete first.
	Path path = mTestDirectory + "async-close-in-flight";

	constexpr size_t fileSize = 1 * 1024 * 1024;
	Vector<u8> fileBytes(fileSize);
	for(size_t i = 0; i < fileSize; i++)
		fileBytes[i] = (u8)(i & 0xff);
	CreateBinaryFile(path, fileBytes.data(), fileBytes.size());

	TShared<DataStream> stream = FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Async);
	B3D_TEST_ASSERT(stream != nullptr);

	constexpr int numReads = 8;
	constexpr size_t readSize = fileSize / numReads;

	Vector<TAsyncOp<TShared<MemoryDataStream>>> ops;
	ops.reserve(numReads);
	for(int i = 0; i < numReads; i++)
		ops.push_back(stream->ReadAsync(i * readSize, readSize));

	// Close immediately, without blocking on any op. The contract is that Close drains every in-flight read; after
	// it returns, each op must have either finalized with correct data or finalized with a null result (cancelled).
	stream->Close();

	for(int i = 0; i < numReads; i++)
	{
		ops[i].BlockUntilComplete();
		TShared<MemoryDataStream> data = ops[i].GetReturnValue();
		if(data != nullptr)
		{
			B3D_TEST_ASSERT(data->Size() == readSize);
			const u8* bytes = (const u8*)data->Data();
			for(size_t j = 0; j < readSize; j++)
				B3D_TEST_ASSERT(bytes[j] == fileBytes[i * readSize + j]);
		}
		// Otherwise the read was cancelled by Close - also acceptable.
	}

	FileSystem::Remove(path);
}

void FileSystemTestSuite::TestAsyncLargeFileChunkChaining()
{
	// Read a file larger than the Linux backend's 16 MiB per-chunk cap in a single ReadAsync call. The manager has to
	// chain at least two chunks for the request to complete. On Win32 and macOS the read is a single transfer (Win32
	// caps at 4 GiB, macOS GCD splits opaquely) but the test still validates that large reads return the right bytes.
	Path path = mTestDirectory + "async-large-chunk-chain";

	constexpr size_t fileSize = 24 * 1024 * 1024; // 24 MiB; exceeds the 16 MiB per-chunk cap on Linux.
	Vector<u8> fileBytes(fileSize);
	for(size_t i = 0; i < fileSize; i++)
		fileBytes[i] = (u8)((i * 131u + 11u) & 0xff);
	CreateBinaryFile(path, fileBytes.data(), fileBytes.size());

	TShared<DataStream> stream = FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Async);
	B3D_TEST_ASSERT(stream != nullptr);
	B3D_TEST_ASSERT(stream->Size() == fileSize);

	TAsyncOp<TShared<MemoryDataStream>> op = stream->ReadAsync(0, fileSize);
	op.BlockUntilComplete();

	TShared<MemoryDataStream> data = op.GetReturnValue();
	B3D_TEST_ASSERT(data != nullptr);
	B3D_TEST_ASSERT(data->Size() == fileSize);

	// Compare a handful of byte windows rather than the whole file to keep the test cheap when it does pass; if the
	// chain is broken the boundaries are exactly where the failure would show up.
	const u8* bytes = (const u8*)data->Data();
	const size_t spotCheckOffsets[] = {0, 1, fileSize / 2 - 1, fileSize / 2, fileSize / 2 + 1, 16 * 1024 * 1024 - 1, 16 * 1024 * 1024, 16 * 1024 * 1024 + 1, fileSize - 2, fileSize - 1};
	for(size_t off : spotCheckOffsets)
		B3D_TEST_ASSERT(bytes[off] == fileBytes[off]);

	stream->Close();
	FileSystem::Remove(path);
}

void FileSystemTestSuite::TestAsyncFallbackWhenNotAsyncOpened()
{
	// Streams opened *without* FileAccessFlag::Async must still service ReadAsync calls by reading synchronously. The
	// returned op completes inline with the correct data.
	Path path = mTestDirectory + "async-fallback";
	const String content = "fallback-path-via-sync-default";
	CreateFile(path, content);

	// No Async flag.
	TShared<DataStream> stream = FileSystem::OpenFile(path, FileAccessFlag::Read);
	B3D_TEST_ASSERT(stream != nullptr);

	TAsyncOp<TShared<MemoryDataStream>> op = stream->ReadAsync(0, content.size());
	op.BlockUntilComplete();

	TShared<MemoryDataStream> data = op.GetReturnValue();
	B3D_TEST_ASSERT(data != nullptr);
	B3D_TEST_ASSERT(data->Size() == content.size());
	B3D_TEST_ASSERT(String((const char*)data->Data(), data->Size()) == content);

	stream->Close();
	FileSystem::Remove(path);
}

void FileSystemTestSuite::TestAsyncEmptyFile()
{
	// ReadAsync on a zero-byte file must finalize cleanly with an empty MemoryDataStream rather than wedging or
	// allocating the requested-size buffer just to return zero bytes. Validates the at-EOF clamp-before-allocate path.
	Path path = mTestDirectory + "async-empty";
	CreateEmptyFile(path);

	TShared<DataStream> stream = FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Async);
	B3D_TEST_ASSERT(stream != nullptr);
	B3D_TEST_ASSERT(stream->Size() == 0);

	TAsyncOp<TShared<MemoryDataStream>> op = stream->ReadAsync(0, 100);
	op.BlockUntilComplete();

	TShared<MemoryDataStream> data = op.GetReturnValue();
	B3D_TEST_ASSERT(data != nullptr);
	B3D_TEST_ASSERT(data->Size() == 0);

	stream->Close();
	FileSystem::Remove(path);
}

void FileSystemTestSuite::TestAsyncReadsFromSeveralThreads()
{
	// Several threads read different regions through one shared stream, while another thread moves its cursor with Seek()
	// and Read(). Every read must return its own region, for each way a file can be opened for reading and for a memory
	// stream.
	const Path path = mTestDirectory + "async-several-threads";
	constexpr size_t kFileSize = 4 * 1024 * 1024 + 517;
	Vector<u8> fileBytes(kFileSize);
	for(size_t byteIndex = 0; byteIndex < kFileSize; byteIndex++)
		fileBytes[byteIndex] = (u8)(byteIndex * 37 + byteIndex / 251);

	CreateBinaryFile(path, fileBytes.data(), kFileSize);

	constexpr u32 kReaderThreadCount = 8;
	constexpr u32 kReadsPerThread = 64;
	constexpr size_t kMaxReadByteCount = 64 * 1024;

	const FileAccessFlags read = FileAccessFlag::Read;
	const FileAccessFlags fileAccesses[] = { read, read | FileAccessFlag::Async, read | FileAccessFlag::Unbuffered, read | FileAccessFlag::Async | FileAccessFlag::Unbuffered };
	for(size_t streamIndex = 0; streamIndex <= std::size(fileAccesses); streamIndex++)
	{
		// The last stream holds the file's bytes in memory
		TShared<DataStream> stream;
		if(streamIndex < std::size(fileAccesses))
			stream = FileSystem::OpenFile(path, fileAccesses[streamIndex]);
		else
			stream = B3DMakeShared<MemoryDataStream>(fileBytes.data(), kFileSize);

		B3D_TEST_ASSERT(stream != nullptr);
		if(!stream)
			continue;

		// Test assertions aren't thread safe, so the threads only count their failures
		std::atomic<u32> failedReadCount(0);
		std::atomic<u32> cursorReadCount(0);
		std::atomic<bool> areReadersDone(false);

		std::thread cursorThread([&]()
		{
			u8 bytes[61];
			size_t offset = 3;
			while(!areReadersDone.load())
			{
				if(stream->Seek(offset) != offset || stream->Read(bytes, sizeof(bytes)) != sizeof(bytes) || stream->Tell() != offset + sizeof(bytes) ||
				   memcmp(bytes, fileBytes.data() + offset, sizeof(bytes)) != 0)
				{
					failedReadCount++;
				}

				cursorReadCount++;
				offset = (offset + 4099) % (kFileSize - sizeof(bytes));
			}
		});

		Vector<std::thread> readerThreads;
		for(u32 threadIndex = 0; threadIndex < kReaderThreadCount; threadIndex++)
		{
			readerThreads.emplace_back([&, threadIndex]()
			{
				Vector<u8> destination(kMaxReadByteCount);
				for(u32 readIndex = 0; readIndex < kReadsPerThread; readIndex++)
				{
					// Regions differ between threads and reads, and most start and end within a sector
					const size_t offset = ((size_t)(threadIndex * kReadsPerThread + readIndex) * 65537) % kFileSize;
					const size_t byteCount = std::min<size_t>(1 + (readIndex * 7919) % kMaxReadByteCount, kFileSize - offset);

					TAsyncOp<TShared<MemoryDataStream>> op;
					if(readIndex % 2 == 0)
						op = stream->ReadAsync(offset, byteCount);
					else
						op = stream->ReadAsync(offset, byteCount, DataRange(destination.data(), byteCount));

					op.BlockUntilComplete();
					const TShared<MemoryDataStream> data = op.GetReturnValue();
					if(!data || data->Size() != byteCount || memcmp(data->Data(), fileBytes.data() + offset, byteCount) != 0)
						failedReadCount++;
				}
			});
		}

		for(std::thread& readerThread : readerThreads)
			readerThread.join();

		areReadersDone.store(true);
		cursorThread.join();

		B3D_TEST_ASSERT(failedReadCount.load() == 0);
		B3D_TEST_ASSERT(cursorReadCount.load() > 0);
		stream->Close();
	}

	FileSystem::Remove(path);
}
