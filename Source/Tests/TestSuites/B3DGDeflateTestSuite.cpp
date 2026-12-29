//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "TestSuites/B3DGDeflateTestSuite.h"

#include "B3DApplication.h"
#include "FileSystem/B3DDataStream.h"
#include "FileSystem/B3DFileSystem.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuDeviceCapabilities.h"
#include "Resources/B3DGpuGDeflateEncoder.h"
#include "Threading/B3DThread.h"
#include "Utility/B3DCommandLine.h"
#include "Utility/B3DTimer.h"
#include "Utility/B3DUnitTestGDeflateDecoder.h"
#include "Utility/B3DUnitTestGDeflateEncoder.h"

using namespace b3d;

namespace
{
	constexpr u32 kTileSize = UnitTestGDeflateDecoder::kTileSize;

	bool HasGpu()
	{
		const TShared<GpuDevice> device = GetApplication().GetPrimaryGpuDevice();
		return device != nullptr && device->GetCapabilities().BackendName != "Null";
	}

	/** Creates test data that is the same on every platform. */
	class DataGenerator
	{
	public:
		DataGenerator() = default;

		u8 GetRandomByte()
		{
			mState = mState * 1664525u + 1013904223u;
			return (u8)(mState >> 24);
		}

		Vector<u8> CreateRandomData(u32 byteCount)
		{
			Vector<u8> data(byteCount);
			for(u8& value : data)
				value = GetRandomByte();

			return data;
		}

		/** Creates random words from a short list, with a random number after some of them. */
		Vector<u8> CreateText(u32 byteCount)
		{
			static constexpr const char* kWords[16] = { "the ", "texture ", "of ", "a ", "mesh ", "is ", "stored ", "in ", "tiles ", "and ", "streams ", "that ", "GPUs ", "load, ", "quickly. ", "\n" };

			Vector<u8> data;
			while(data.size() < byteCount)
			{
				const u8 value = GetRandomByte();
				for(const char* character = kWords[value & 15]; *character != 0; ++character)
					data.push_back((u8)*character);

				if((value & 0xF0) == 0)
				{
					data.push_back((u8)('0' + GetRandomByte() % 10));
					data.push_back((u8)('0' + GetRandomByte() % 10));
					data.push_back(' ');
				}
			}

			data.resize(byteCount);
			return data;
		}

		/** Creates random bytes that repeat every @p periodByteCount bytes. */
		Vector<u8> CreateRepeatedData(u32 periodByteCount, u32 byteCount)
		{
			Vector<u8> data = CreateRandomData(periodByteCount);
			data.resize(byteCount);
			for(u32 byteIndex = periodByteCount; byteIndex < byteCount; ++byteIndex)
				data[byteIndex] = data[byteIndex - periodByteCount];

			return data;
		}

	private:
		u32 mState = 1;
	};

	TArrayView<const u8> GetStreamBytes(const MemoryDataStream& stream)
	{
		return TArrayView<const u8>(stream.Data(), stream.Size());
	}

	/** Returns true if @p stream decompresses to @p data. */
	bool IsStreamOf(const TShared<MemoryDataStream>& stream, const Vector<u8>& data)
	{
		Vector<u8> decompressedData;
		return stream != nullptr && UnitTestGDeflateDecoder::TryDecompress(GetStreamBytes(*stream), decompressedData) && decompressedData == data;
	}

	/** Returns true if both streams have the same bytes. */
	bool AreStreamsEqual(const TShared<MemoryDataStream>& left, const TShared<MemoryDataStream>& right)
	{
		return left != nullptr && right != nullptr && left->Size() == right->Size() && memcmp(left->Data(), right->Data(), right->Size()) == 0;
	}

	/** FNV-1a hash of the tiles of GDeflate streams. */
	class TileHash
	{
	public:
		TileHash() = default;

		/** Adds the tiles that got smaller. The others are written by the CPU. */
		void AddCompressedTiles(const MemoryDataStream& stream)
		{
			Vector<TArrayView<const u8>> tiles;
			u64 uncompressedByteCount = 0;
			if(!UnitTestGDeflateDecoder::TryGetTiles(GetStreamBytes(stream), tiles, uncompressedByteCount))
				return;

			for(u64 tileIndex = 0; tileIndex < tiles.size(); ++tileIndex)
			{
				if(tiles[tileIndex].size() > Math::Min(uncompressedByteCount - tileIndex * kTileSize, (u64)kTileSize))
					continue;

				for(u8 value : tiles[tileIndex])
					mHash = (mHash ^ value) * 1099511628211ull;
			}
		}

		u64 GetHash() const { return mHash; }

	private:
		u64 mHash = 1469598103934665603ull;
	};
} // namespace

GDeflateTestSuite::GDeflateTestSuite()
	: TestSuite("GDeflateTestSuite")
{
	B3D_ADD_TEST(GDeflateTestSuite::TestCompress)
	B3D_ADD_TEST(GDeflateTestSuite::TestIncompressibleData)
	B3D_ADD_TEST(GDeflateTestSuite::TestConcurrentRequests)
	B3D_ADD_TEST(GDeflateTestSuite::TestManyRequests)
	B3D_ADD_TEST(GDeflateTestSuite::TestDestroyWithActiveRequests)
	B3D_ADD_TEST(GDeflateTestSuite::TestEmptyData)
	B3D_ADD_TEST(GDeflateTestSuite::TestCpuEncoder)
	B3D_ADD_TEST(GDeflateTestSuite::TestFolder)
}

void GDeflateTestSuite::TestCompress()
{
	if(!HasGpu())
		return;

	DataGenerator generator;
	Vector<Vector<u8>> allData;
	allData.push_back(generator.CreateText(200000));
	allData.push_back(generator.CreateRepeatedData(1, kTileSize)); // Matches as long as possible, everywhere
	allData.push_back(generator.CreateRepeatedData(1000, kTileSize)); // Matches in every segment but the first
	allData.push_back(generator.CreateRepeatedData(40000, kTileSize + 100)); // Distances larger than those of regular Deflate
	allData.push_back(generator.CreateText(kTileSize * 20)); // More than a batch

	for(u32 byteCount : { 1u, 3u, 4u, 5u, 63u, 64u, 65u, 1023u, 1025u, kTileSize - 1, kTileSize, kTileSize + 1 })
		allData.push_back(generator.CreateText(byteCount));

	GpuGDeflateEncoder encoder;
	Vector<TAsyncOp<TShared<MemoryDataStream>>> operations;
	for(const Vector<u8>& data : allData)
		operations.push_back(encoder.CompressAsync(TArrayView<const u8>(data.data(), data.size())));

	TileHash hash;
	for(u64 dataIndex = 0; dataIndex < allData.size(); ++dataIndex)
	{
		operations[dataIndex].BlockUntilComplete();
		const TShared<MemoryDataStream> stream = operations[dataIndex].GetReturnValue();

		B3D_TEST_ASSERT_MSG(IsStreamOf(stream, allData[dataIndex]), StringUtility::Format("Data {0} with {1} bytes didn't compress correctly.", dataIndex, (u64)allData[dataIndex].size()))
		if(stream != nullptr)
			hash.AddCompressedTiles(*stream);
	}

	// Change this only together with the version of the encoder
	constexpr u64 kExpectedHash = 0x28AE988AA9EBC572ull;
	B3D_TEST_ASSERT_MSG(hash.GetHash() == kExpectedHash, StringUtility::Format("The compressed bytes changed. Their hash is {0}.", hash.GetHash()))
}

void GDeflateTestSuite::TestIncompressibleData()
{
	if(!HasGpu())
		return;

	DataGenerator generator;
	Vector<Vector<u8>> allData;
	for(u32 byteCount : { 5u, 1000u, kTileSize - 1, kTileSize, kTileSize * 2 + 33 })
		allData.push_back(generator.CreateRandomData(byteCount));

	Vector<u8> mixedData = generator.CreateText(kTileSize);
	for(const Vector<u8>& data : { generator.CreateRandomData(kTileSize), generator.CreateText(kTileSize) })
		mixedData.insert(mixedData.end(), data.begin(), data.end());

	allData.push_back(mixedData);

	GpuGDeflateEncoder encoder;
	for(const Vector<u8>& data : allData)
	{
		TAsyncOp<TShared<MemoryDataStream>> operation = encoder.CompressAsync(TArrayView<const u8>(data.data(), data.size()));
		operation.BlockUntilComplete();

		const TShared<MemoryDataStream> stream = operation.GetReturnValue();
		B3D_TEST_ASSERT_MSG(IsStreamOf(stream, data), StringUtility::Format("{0} bytes didn't compress correctly.", (u64)data.size()))

		// Each tile adds at most two words for each of its 32 bit streams
		const u64 tileCount = Math::DivideAndRoundUp((u64)data.size(), (u64)kTileSize);
		B3D_TEST_ASSERT(stream != nullptr && stream->Size() <= data.size() + 8 + tileCount * (sizeof(u32) + 64 * sizeof(u32)))
	}
}

void GDeflateTestSuite::TestConcurrentRequests()
{
	if(!HasGpu())
		return;

	constexpr u32 kThreadCount = 4;
	constexpr u32 kDataPerThread = 8;

	DataGenerator generator;
	Vector<Vector<u8>> allData;
	for(u32 dataIndex = 0; dataIndex < kThreadCount * kDataPerThread; ++dataIndex)
		allData.push_back(generator.CreateText(1 + dataIndex * 9973));

	GpuGDeflateEncoder encoder;
	Vector<TShared<MemoryDataStream>> streams(allData.size());

	{
		Vector<TUnique<Thread>> threads;
		for(u32 threadIndex = 0; threadIndex < kThreadCount; ++threadIndex)
		{
			threads.push_back(B3DMakeUnique<Thread>([threadIndex, &allData, &encoder, &streams]()
			{
				Vector<TAsyncOp<TShared<MemoryDataStream>>> operations;
				for(u32 dataIndex = threadIndex; dataIndex < (u32)allData.size(); dataIndex += kThreadCount)
					operations.push_back(encoder.CompressAsync(TArrayView<const u8>(allData[dataIndex].data(), allData[dataIndex].size())));

				for(u32 operationIndex = 0; operationIndex < (u32)operations.size(); ++operationIndex)
				{
					operations[operationIndex].BlockUntilComplete();
					streams[threadIndex + operationIndex * kThreadCount] = operations[operationIndex].GetReturnValue();
				}
			}));
		}

		for(const TUnique<Thread>& thread : threads)
			thread->WaitUntilComplete();
	}

	for(u32 dataIndex = 0; dataIndex < (u32)allData.size(); ++dataIndex)
	{
		B3D_TEST_ASSERT(IsStreamOf(streams[dataIndex], allData[dataIndex]))

		TAsyncOp<TShared<MemoryDataStream>> operation = encoder.CompressAsync(TArrayView<const u8>(allData[dataIndex].data(), allData[dataIndex].size()));
		operation.BlockUntilComplete();

		B3D_TEST_ASSERT(AreStreamsEqual(streams[dataIndex], operation.GetReturnValue()))
	}
}

void GDeflateTestSuite::TestManyRequests()
{
	if(!HasGpu())
		return;

	constexpr u32 kRequestCount = 700;

	DataGenerator generator;
	Vector<Vector<u8>> allData;
	for(u32 byteCount : { kTileSize, kTileSize / 2, kTileSize + 100, kTileSize * 3 })
		allData.push_back(generator.CreateText(byteCount));

	GpuGDeflateEncoder encoder;
	Vector<TAsyncOp<TShared<MemoryDataStream>>> operations;
	for(u32 requestIndex = 0; requestIndex < kRequestCount; ++requestIndex)
	{
		const Vector<u8>& data = allData[requestIndex % allData.size()];
		operations.push_back(encoder.CompressAsync(TArrayView<const u8>(data.data(), data.size())));
	}

	for(u32 requestIndex = 0; requestIndex < kRequestCount; ++requestIndex)
	{
		operations[requestIndex].BlockUntilComplete();

		const u32 dataIndex = requestIndex % (u32)allData.size();
		const TShared<MemoryDataStream> stream = operations[requestIndex].GetReturnValue();
		if(requestIndex == dataIndex)
			B3D_TEST_ASSERT(IsStreamOf(stream, allData[dataIndex]))
		else
			B3D_TEST_ASSERT_MSG(AreStreamsEqual(stream, operations[dataIndex].GetReturnValue()), StringUtility::Format("Request {0} has other bytes than request {1}.", requestIndex, dataIndex))
	}
}

void GDeflateTestSuite::TestDestroyWithActiveRequests()
{
	if(!HasGpu())
		return;

	DataGenerator generator;
	const Vector<u8> data = generator.CreateText(kTileSize * 3);

	Vector<TAsyncOp<TShared<MemoryDataStream>>> operations;
	{
		GpuGDeflateEncoder encoder;
		for(u32 requestIndex = 0; requestIndex < 10; ++requestIndex)
			operations.push_back(encoder.CompressAsync(TArrayView<const u8>(data.data(), data.size())));
	}

	for(const TAsyncOp<TShared<MemoryDataStream>>& operation : operations)
	{
		B3D_TEST_ASSERT(operation.HasCompleted())
		B3D_TEST_ASSERT(operation.HasCompleted() && IsStreamOf(operation.GetReturnValue(), data))
	}

	// An encoder that was never used
	GpuGDeflateEncoder unusedEncoder;
}

void GDeflateTestSuite::TestEmptyData()
{
	if(!HasGpu())
		return;

	LoggingScope logScope(*this);
	logScope.ExpectError("Cannot compress 0 bytes with GDeflate");

	GpuGDeflateEncoder encoder;
	const TAsyncOp<TShared<MemoryDataStream>> emptyOperation = encoder.CompressAsync(TArrayView<const u8>());
	B3D_TEST_ASSERT(emptyOperation.HasCompleted() && emptyOperation.GetReturnValue() == nullptr)

	const Vector<u8> data(100, 7);
	const TAsyncOp<TShared<MemoryDataStream>> operation = encoder.CompressAsync(TArrayView<const u8>(data.data(), data.size()));
	operation.BlockUntilComplete();
	B3D_TEST_ASSERT(IsStreamOf(operation.GetReturnValue(), data))
}

void GDeflateTestSuite::TestCpuEncoder()
{
	DataGenerator generator;
	Vector<Vector<u8>> allData;
	allData.push_back(generator.CreateText(kTileSize * 2 + 77));
	allData.push_back(generator.CreateRandomData(kTileSize + 3));
	for(u32 periodByteCount : { 1u, 300u, 40000u })
		allData.push_back(generator.CreateRepeatedData(periodByteCount, kTileSize));

	for(u32 byteCount : { 1u, 3u, 4u, 65u, 300u })
		allData.push_back(generator.CreateText(byteCount));

	UnitTestGDeflateEncoder encoder;
	for(const Vector<u8>& data : allData)
	{
		const TAsyncOp<TShared<MemoryDataStream>> operation = encoder.CompressAsync(TArrayView<const u8>(data.data(), data.size()));
		B3D_TEST_ASSERT_MSG(operation.HasCompleted() && IsStreamOf(operation.GetReturnValue(), data), StringUtility::Format("{0} bytes didn't compress correctly.", (u64)data.size()))
	}

	// Users of the encoder only convert data that gets at least 10% smaller
	const TShared<MemoryDataStream> textStream = encoder.CompressAsync(TArrayView<const u8>(allData[0].data(), allData[0].size())).GetReturnValue();
	B3D_TEST_ASSERT(textStream->Size() * 10 < allData[0].size() * 9)
}

void GDeflateTestSuite::TestFolder()
{
	const String folder = CommandLine::GetParameterValue("test.gdeflateFolder");
	if(folder.empty() || !HasGpu())
		return;

	Vector<Path> files;
	Vector<Path> directories;
	FileSystem::GetChildren(Path(folder), files, directories);
	std::sort(files.begin(), files.end(), [](const Path& left, const Path& right) { return left.ToString() < right.ToString(); });

	Vector<Vector<u8>> allData;
	u64 totalByteCount = 0;
	for(const Path& file : files)
	{
		const TShared<DataStream> fileStream = FileSystem::OpenFile(file);
		B3D_TEST_ASSERT(fileStream != nullptr)
		if(fileStream == nullptr || fileStream->Size() == 0)
			continue;

		Vector<u8> data(fileStream->Size());
		fileStream->Read(data.data(), data.size());
		totalByteCount += data.size();
		allData.push_back(std::move(data));
	}

	GpuGDeflateEncoder encoder;

	// Compiles the shaders
	const Vector<u8> warmupData(kTileSize, 0);
	encoder.CompressAsync(TArrayView<const u8>(warmupData.data(), warmupData.size())).BlockUntilComplete();

	Timer timer;
	Vector<TAsyncOp<TShared<MemoryDataStream>>> operations;
	for(const Vector<u8>& data : allData)
		operations.push_back(encoder.CompressAsync(TArrayView<const u8>(data.data(), data.size())));

	for(const TAsyncOp<TShared<MemoryDataStream>>& operation : operations)
		operation.BlockUntilComplete();

	const double seconds = Math::Max((double)timer.GetMicroseconds(), 1.0) / 1000000.0;

	TileHash hash;
	u64 compressedByteCount = 0;
	for(u64 dataIndex = 0; dataIndex < allData.size(); ++dataIndex)
	{
		const TShared<MemoryDataStream> stream = operations[dataIndex].GetReturnValue();
		B3D_TEST_ASSERT_MSG(IsStreamOf(stream, allData[dataIndex]), StringUtility::Format("File {0} didn't compress correctly.", dataIndex))
		if(stream != nullptr)
		{
			hash.AddCompressedTiles(*stream);
			compressedByteCount += stream->Size();
		}
	}

	B3D_LOG(Info, LogResources, "GDeflate: {0} files, {1} bytes compressed to {2}, {3} MiB/s, hash {4}", (u64)allData.size(), totalByteCount, compressedByteCount,
		totalByteCount / 1048576.0 / seconds, hash.GetHash());
}
