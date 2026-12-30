//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "TestSuites/B3DGDeflateTestSuite.h"

#include "B3DApplication.h"
#include "CoreObject/B3DRenderThread.h"
#include "FileSystem/B3DDataStream.h"
#include "FileSystem/B3DFileSystem.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/B3DGpuCommandBuffer.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuDeviceCapabilities.h"
#include "GpuBackend/B3DGpuQueries.h"
#include "GpuBackend/B3DGpuWorkContext.h"
#include "Resources/B3DGpuGDeflateDecoder.h"
#include "Resources/B3DGpuGDeflateEncoder.h"
#include "Threading/B3DThread.h"
#include "Utility/B3DCommandLine.h"
#include "Utility/B3DGpuBarrierTestUtility.h"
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

	/** Reads all files of a folder that aren't empty, in the order of their names. */
	Vector<Vector<u8>> ReadFiles(const Path& folder, u64& outTotalByteCount)
	{
		Vector<Path> files;
		Vector<Path> directories;
		FileSystem::GetChildren(folder, files, directories);
		std::sort(files.begin(), files.end(), [](const Path& left, const Path& right) { return left.ToString() < right.ToString(); });

		Vector<Vector<u8>> allData;
		for(const Path& file : files)
		{
			const TShared<DataStream> fileStream = FileSystem::OpenFile(file);
			if(fileStream == nullptr || fileStream->Size() == 0)
				continue;

			Vector<u8> data(fileStream->Size());
			fileStream->Read(data.data(), data.size());
			outTotalByteCount += data.size();
			allData.push_back(std::move(data));
		}

		return allData;
	}

	/** Stream to decompress on the GPU. */
	struct GpuDecoderInput
	{
		GpuDecoderInput(TArrayView<const u8> stream, u64 uncompressedByteCount)
			: Stream(stream), UncompressedByteCount((u32)uncompressedByteCount)
		{ }

		TArrayView<const u8> Stream;
		u32 UncompressedByteCount;
	};

	/** Result of decompressing streams on the GPU. */
	struct GpuDecoderOutput
	{
		bool IsRecorded = false; /**< False if the GPU did nothing. */
		bool IsMemoryBetweenRegionsUnchanged = false;
		Vector<Vector<u8>> Data; /**< For each stream. */
		Vector<Vector<u32>> TileStatus; /**< For each stream. */
		double Milliseconds = 0.0; /**< GPU time. */
	};

	/** Decompresses streams with GpuGDeflateDecoder, all at once, and waits for the result. */
	GpuDecoderOutput DecompressOnGpu(const Vector<GpuDecoderInput>& inputs)
	{
		static constexpr u32 kGuardByteCount = 64;
		static constexpr u8 kGuardValue = 0xCD;

		// Leave space before and after every output, to find writes outside of it
		Vector<GDeflateDecodeRegion> regions;
		u32 sourceByteCount = 0;
		u32 destinationByteCount = kGuardByteCount;
		for(const GpuDecoderInput& input : inputs)
		{
			regions.emplace_back(sourceByteCount, (u32)input.Stream.size(), destinationByteCount, input.UncompressedByteCount);
			sourceByteCount += Math::DivideAndRoundUp((u32)input.Stream.size(), 4u) * 4u;
			destinationByteCount += Math::DivideAndRoundUp(input.UncompressedByteCount, 4u) * 4u + kGuardByteCount;
		}

		const TArrayView<const GDeflateDecodeRegion> regionsView(regions.data(), regions.size());
		const u32 statusByteCount = GpuGDeflateDecoder::GetTileCount(regionsView) * sizeof(u32);

		GpuDecoderOutput output;
		GetRenderThread().PostCommand([&]()
		{
			GpuDevice& device = *GetApplication().GetPrimaryGpuDevice();
			const TShared<GpuWorkContext> context = GpuWorkContext::Create(device);

			const TShared<render::GpuBuffer> upload = device.CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingWrite(sourceByteCount + destinationByteCount));
			const TShared<render::GpuBuffer> source = device.CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), sourceByteCount / sizeof(u32)));
			const TShared<render::GpuBuffer> destination = device.CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), destinationByteCount / sizeof(u32), GpuBufferFlag::GpuWrite));
			const TShared<render::GpuBuffer> status = device.CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), statusByteCount / sizeof(u32), GpuBufferFlag::GpuWrite));
			const TShared<render::GpuBuffer> readback = device.CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(destinationByteCount + statusByteCount));

			{
				const render::GpuBufferMappedScope mapping = upload->Map(GpuMapOption::Write);
				u8* const mappedUpload = (u8*)mapping.GetMappedMemory();
				for(u64 inputIndex = 0; inputIndex < inputs.size(); ++inputIndex)
					memcpy(mappedUpload + regions[inputIndex].StreamOffset, inputs[inputIndex].Stream.data(), inputs[inputIndex].Stream.size());

				memset(mappedUpload + sourceByteCount, kGuardValue, destinationByteCount);
			}

			render::GpuQueryPoolCreateInformation queryPoolInformation;
			queryPoolInformation.Type = render::GpuQueryType::Timestamp;
			queryPoolInformation.PoolSize = 2;
			const TShared<render::GpuQueryPool> queryPool = device.CreateQueryPool(queryPoolInformation);

			const render::GpuAccessState computeRead(render::GpuStageFlag::ComputeShaderNonUniform, GpuAccessFlag::Read);
			const render::GpuAccessState computeReadWrite(render::GpuStageFlag::ComputeShaderNonUniform, GpuAccessFlag::Read | GpuAccessFlag::Write);
			const render::GpuAccessState transferRead(render::GpuStageFlag::Transfer, GpuAccessFlag::Read);
			const render::GpuAccessState transferWrite(render::GpuStageFlag::Transfer, GpuAccessFlag::Write);

			const TShared<render::GpuCommandBufferPool> commandBufferPool = render::GpuBarrierTestUtility::CreateCommandBufferPool(device);
			const TShared<render::GpuCommandBuffer> commandBuffer = commandBufferPool->Create(render::GpuCommandBufferCreateInformation::Create("GDeflate decoder test"));

			const render::GpuBufferBarrier uploadBarriers[] = { render::GpuBufferBarrier(source, render::GpuAccessState(), transferWrite), render::GpuBufferBarrier(destination, render::GpuAccessState(), transferWrite) };
			commandBuffer->IssueBarriers(render::GpuBarriers(TArrayView<const render::GpuBufferBarrier>(uploadBarriers, 2)));
			commandBuffer->CopyBufferToBuffer(upload, source, 0, 0, sourceByteCount);
			commandBuffer->CopyBufferToBuffer(upload, destination, sourceByteCount, 0, destinationByteCount);

			const render::GpuBufferBarrier decodeBarriers[] = { render::GpuBufferBarrier(source, transferWrite, computeRead), render::GpuBufferBarrier(destination, transferWrite, computeReadWrite),
				render::GpuBufferBarrier(status, render::GpuAccessState(), computeReadWrite) };
			commandBuffer->IssueBarriers(render::GpuBarriers(TArrayView<const render::GpuBufferBarrier>(decodeBarriers, 3)));

			commandBuffer->ResetQueries(queryPool);
			const render::GpuQueryId beginQuery = queryPool->AllocateQuery();
			const render::GpuQueryId endQuery = queryPool->AllocateQuery();
			commandBuffer->WriteTimestamp(beginQuery, queryPool);
			output.IsRecorded = GpuGDeflateDecoder::Record(*context, *commandBuffer, source, destination, status, regionsView);

			const render::GpuBufferBarrier readbackBarriers[] = { render::GpuBufferBarrier(destination, computeReadWrite, transferRead), render::GpuBufferBarrier(status, computeReadWrite, transferRead),
				render::GpuBufferBarrier(readback, render::GpuAccessState(), transferWrite) };
			commandBuffer->IssueBarriers(render::GpuBarriers(TArrayView<const render::GpuBufferBarrier>(readbackBarriers, 3)));
			commandBuffer->WriteTimestamp(endQuery, queryPool); // After the barrier, as some drivers don't wait for the dispatch otherwise
			commandBuffer->CopyBufferToBuffer(destination, readback, 0, 0, destinationByteCount);
			commandBuffer->CopyBufferToBuffer(status, readback, 0, destinationByteCount, statusByteCount);
			commandBuffer->IssueBarriers(render::GpuBarrierTestUtility::CreateReadbackBarrier(readback));

			context->SubmitCommandBuffer(commandBuffer);
			device.WaitUntilIdle();

			if(!output.IsRecorded)
				return;

			if(queryPool->TryResolve(true))
				output.Milliseconds = device.ConvertTimestampToMilliseconds(queryPool->GetQueryResult(endQuery) - queryPool->GetQueryResult(beginQuery));

			// Copy from the mapped memory once, as reading it can be slow
			Vector<u8> readbackBytes(destinationByteCount + statusByteCount);
			{
				const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
				memcpy(readbackBytes.data(), mapping.GetMappedMemory(), readbackBytes.size());
			}

			output.IsMemoryBetweenRegionsUnchanged = true;
			auto fnCheckGuard = [&output, &readbackBytes](u32 guardStart)
			{
				for(u32 byteIndex = 0; byteIndex < kGuardByteCount; ++byteIndex)
				{
					if(readbackBytes[guardStart + byteIndex] != kGuardValue)
						output.IsMemoryBetweenRegionsUnchanged = false;
				}
			};

			fnCheckGuard(0);

			const u32* nextStatus = (const u32*)(readbackBytes.data() + destinationByteCount);
			for(const GDeflateDecodeRegion& region : regions)
			{
				const u8* const data = readbackBytes.data() + region.DestinationOffset;
				output.Data.emplace_back(data, data + region.DestinationByteCount);
				fnCheckGuard(region.DestinationOffset + Math::DivideAndRoundUp(region.DestinationByteCount, 4u) * 4u);

				const u32 tileCount = GpuGDeflateDecoder::GetTileCount(TArrayView<const GDeflateDecodeRegion>(&region, 1));
				output.TileStatus.emplace_back(nextStatus, nextStatus + tileCount);
				nextStatus += tileCount;
			}
		}, "Decompress GDeflate", true);

		return output;
	}

	/** Returns true if all tiles of a stream were decompressed. */
	bool IsDecompressed(const Vector<u32>& tileStatus)
	{
		return std::all_of(tileStatus.begin(), tileStatus.end(), [](u32 status) { return status == 0; });
	}

	/**
	 * Decompresses streams with GpuGDeflateDecoder, in batches that the GPU finishes quickly. Returns the number of streams that don't decompress to the
	 * data with the same index in @p allData. Repeats every batch, and adds its shortest GPU time to @p outMilliseconds.
	 */
	u32 CountGpuDecoderFailures(const Vector<TArrayView<const u8>>& streams, const Vector<Vector<u8>>& allData, double& outMilliseconds)
	{
		static constexpr u32 kBatchByteCount = 64 * 1024 * 1024;
		static constexpr u32 kRepeatCount = 5;

		// Compiles the shader
		DecompressOnGpu(Vector<GpuDecoderInput>(1, GpuDecoderInput(streams[0], allData[0].size())));

		u32 failureCount = 0;
		for(u64 firstIndex = 0; firstIndex < streams.size();)
		{
			Vector<GpuDecoderInput> inputs;
			u64 batchByteCount = 0;
			for(u64 index = firstIndex; index < streams.size() && (inputs.empty() || batchByteCount + allData[index].size() <= kBatchByteCount); ++index)
			{
				inputs.emplace_back(streams[index], allData[index].size());
				batchByteCount += allData[index].size();
			}

			const GpuDecoderOutput output = DecompressOnGpu(inputs);
			double batchMilliseconds = output.Milliseconds;
			for(u32 repeatIndex = 1; repeatIndex < kRepeatCount; ++repeatIndex)
				batchMilliseconds = Math::Min(batchMilliseconds, DecompressOnGpu(inputs).Milliseconds);

			outMilliseconds += batchMilliseconds;
			for(u64 inputIndex = 0; inputIndex < inputs.size(); ++inputIndex)
			{
				if(!output.IsRecorded || !IsDecompressed(output.TileStatus[inputIndex]) || output.Data[inputIndex] != allData[firstIndex + inputIndex])
					++failureCount;
			}

			firstIndex += inputs.size();
		}

		return failureCount;
	}

	/** Streams with the data of CreateLibraryStreamData(), compressed with Microsoft's GDeflate library at its fastest and its slowest level. */
	constexpr u32 kFastLibraryStream[] =
	{
		0x0001FB04, 0x00003D4D, 0x00000194, 0xDCB1D7ED, 0x12E7A67D, 0xAAA5CEDC, 0x2E2C053A, 0xA8FCE3B4, 0xBFF1403B, 0x1B7DC658, 0x03FF8784, 0x68D94ED8,
		0x47015C62, 0x317DAFD0, 0x352A390B, 0x30413E08, 0xFA91D6B6, 0x48492E08, 0xA86AFFB0, 0x43F3EDC8, 0x3D4F3AB6, 0xE564A9F1, 0xA606578E, 0xAEDFC8F7,
		0xE30721C5, 0xEABB9817, 0x87D1A37A, 0x80EA31E5, 0xEB40FDA5, 0x4FAC159B, 0x189A3543, 0x0F638458, 0xF2908778, 0xC3D2CD4B, 0xD4948AED, 0xAD76E0E0,
		0x00112F76, 0x00F9A9A6, 0x1EFF69C7, 0x00002201, 0x13F6DEA2, 0x62D8FB6D, 0x002F8620, 0x2ED0FE14, 0x0000052F, 0x00011F33, 0x000627BE, 0x000195B5,
		0x0004F79E, 0x00000AB6, 0x24C7C168, 0x6BD0673B, 0xA66E1FAA, 0x002A7B53, 0x000168E9, 0x0007C7D5, 0x000000CF, 0x01537E69, 0x0000BCED, 0x0000333D,
		0x000054DB, 0x0000015A, 0x0000004F, 0x000000BC, 0x000008BC, 0x0002B6DA, 0x00001DBF, 0x00005E9E, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x00000011, 0x00000000, 0x00000000, 0x00000000, 0x00000003, 0x0000003C, 0x00000000, 0x000005E0, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000
	};

	constexpr u32 kSmallLibraryStream[] =
	{
		0x0001FB04, 0x00003D4D, 0x00000190, 0x3721D7ED, 0xBBCF667D, 0xD52B79D4, 0xD36C053A, 0x68D653AA, 0xC940803C, 0xF3501690, 0xE7D79784, 0x911F3B70,
		0x40FDBE63, 0x4ADBFF48, 0xE9BF1C0B, 0x0D44FD08, 0x128CB2E8, 0x2150DD08, 0xB299ECAE, 0xD4F3EDC8, 0x50254FAE, 0x20664ED9, 0x7B8C1DF5, 0x40CBC8F7,
		0xE511114B, 0xB5C5C817, 0xB7B283E5, 0x1574D5EB, 0x8612614B, 0xDECEB206, 0x73E8C143, 0x32BA0F64, 0x87A254B8, 0xF072B13A, 0xAB6865EB, 0x4EE22C38,
		0x0BEDE96B, 0x0179A4BD, 0xF19FFBB4, 0x00BE7D5D, 0x00013CDA, 0x000001EE, 0x3EFC79A0, 0x00007986, 0x00027B2D, 0x004C6BD9, 0x00006C40, 0x00007B3E,
		0x00000020, 0x00000D06, 0x00DAEDE2, 0x000C4B9D, 0x0000F2ED, 0x7C2ED3BD, 0x00000130, 0x000472F7, 0x00000013, 0x00000F79, 0xF0126EE0, 0x0A65EBFC,
		0x00000005, 0x0000000A, 0x00000570, 0x0000019E, 0x00000013, 0x0000001B, 0x0006EFF0, 0x00000139, 0x00000000, 0x00000000, 0x00000002, 0x00000004,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
		0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000
	};

	Vector<u8> CreateLibraryStreamData()
	{
		String data;
		for(u32 tileIndex = 0; tileIndex < 12; ++tileIndex)
			data += StringUtility::Format("Tile {0} has {1} bytes, and row {2} starts at {3}.\n", tileIndex, tileIndex * tileIndex % 977, tileIndex * 7 % 13, tileIndex * 4096);

		data.append(3000, '\0');
		for(u32 repeatIndex = 0; repeatIndex < 100; ++repeatIndex)
			data += "abc";

		for(u32 repeatIndex = 0; repeatIndex < 2; ++repeatIndex)
			data += "Tile 3 has 9 bytes, twice";

		return Vector<u8>(data.begin(), data.end());
	}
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
	B3D_ADD_TEST(GDeflateTestSuite::TestGpuDecoder)
	B3D_ADD_TEST(GDeflateTestSuite::TestGpuDecoderDamagedStreams)
	B3D_ADD_TEST(GDeflateTestSuite::TestGpuDecoderInvalidArguments)
	B3D_ADD_TEST(GDeflateTestSuite::TestFolder)
	B3D_ADD_TEST(GDeflateTestSuite::TestStreamFolder)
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

void GDeflateTestSuite::TestGpuDecoder()
{
	if(!HasGpu())
		return;

	DataGenerator generator;
	Vector<Vector<u8>> allData;
	allData.push_back(generator.CreateText(kTileSize * 3 + 77));
	allData.push_back(generator.CreateRandomData(kTileSize + 3)); // Not compressed
	for(u32 periodByteCount : { 1u, 2u, 3u, 4u, 5u, 7u, 33u, 300u, 40000u })
		allData.push_back(generator.CreateRepeatedData(periodByteCount, kTileSize - periodByteCount));

	for(u32 byteCount : { 1u, 2u, 3u, 4u, 5u, 65u, 300u, kTileSize - 1, kTileSize, kTileSize + 1 })
		allData.push_back(generator.CreateText(byteCount));

	const u64 dataCountPerEncoder = allData.size();
	for(u64 dataIndex = 0; dataIndex < dataCountPerEncoder; ++dataIndex)
		allData.push_back(allData[dataIndex]);

	GpuGDeflateEncoder gpuEncoder;
	UnitTestGDeflateEncoder cpuEncoder;
	Vector<TAsyncOp<TShared<MemoryDataStream>>> operations;
	for(u64 dataIndex = 0; dataIndex < allData.size(); ++dataIndex)
	{
		IGDeflateEncoder& encoder = dataIndex < dataCountPerEncoder ? (IGDeflateEncoder&)gpuEncoder : cpuEncoder;
		operations.push_back(encoder.CompressAsync(TArrayView<const u8>(allData[dataIndex].data(), allData[dataIndex].size())));
	}

	Vector<GpuDecoderInput> inputs;
	for(u64 dataIndex = 0; dataIndex < allData.size(); ++dataIndex)
	{
		operations[dataIndex].BlockUntilComplete();

		const TShared<MemoryDataStream> stream = operations[dataIndex].GetReturnValue();
		B3D_TEST_ASSERT(stream != nullptr)
		if(stream == nullptr)
			return;

		inputs.emplace_back(GetStreamBytes(*stream), allData[dataIndex].size());
	}

	const Vector<u8> libraryStreamData = CreateLibraryStreamData();
	inputs.emplace_back(TArrayView<const u8>((const u8*)kFastLibraryStream, sizeof(kFastLibraryStream)), libraryStreamData.size());
	inputs.emplace_back(TArrayView<const u8>((const u8*)kSmallLibraryStream, sizeof(kSmallLibraryStream)), libraryStreamData.size());
	allData.push_back(libraryStreamData);
	allData.push_back(libraryStreamData);

	const GpuDecoderOutput output = DecompressOnGpu(inputs);
	B3D_TEST_ASSERT(output.IsRecorded && output.IsMemoryBetweenRegionsUnchanged)
	if(!output.IsRecorded)
		return;

	for(u64 dataIndex = 0; dataIndex < allData.size(); ++dataIndex)
	{
		B3D_TEST_ASSERT_MSG(IsDecompressed(output.TileStatus[dataIndex]), StringUtility::Format("The GPU couldn't decompress stream {0} with {1} bytes.", dataIndex, (u64)allData[dataIndex].size()))
		B3D_TEST_ASSERT_MSG(output.Data[dataIndex] == allData[dataIndex], StringUtility::Format("The GPU decompressed stream {0} with {1} bytes to something else.", dataIndex, (u64)allData[dataIndex].size()))
	}
}

void GDeflateTestSuite::TestGpuDecoderDamagedStreams()
{
	if(!HasGpu())
		return;

	static constexpr u32 kDamagedStreamCount = 1500;

	DataGenerator generator;
	Vector<Vector<u8>> allData;
	allData.push_back(generator.CreateText(3000));
	allData.push_back(generator.CreateRandomData(500));
	allData.push_back(generator.CreateRepeatedData(700, 5000));
	allData.push_back(generator.CreateText(kTileSize + 1000));

	GpuGDeflateEncoder gpuEncoder;
	UnitTestGDeflateEncoder cpuEncoder;
	Vector<Vector<u8>> streams;
	Vector<u64> uncompressedByteCounts;
	for(const Vector<u8>& data : allData)
	{
		for(IGDeflateEncoder* const encoder : { (IGDeflateEncoder*)&gpuEncoder, (IGDeflateEncoder*)&cpuEncoder })
		{
			TAsyncOp<TShared<MemoryDataStream>> operation = encoder->CompressAsync(TArrayView<const u8>(data.data(), data.size()));
			operation.BlockUntilComplete();

			const TArrayView<const u8> streamBytes = GetStreamBytes(*operation.GetReturnValue());
			streams.emplace_back(streamBytes.begin(), streamBytes.end());
			uncompressedByteCounts.push_back(data.size());
		}
	}

	const Vector<u8> libraryStreamData = CreateLibraryStreamData();
	const u8* const libraryStream = (const u8*)kFastLibraryStream;
	streams.emplace_back(libraryStream, libraryStream + sizeof(kFastLibraryStream));
	uncompressedByteCounts.push_back(libraryStreamData.size());

	auto fnGetRandomNumber = [&generator](u32 end)
	{
		u32 value = generator.GetRandomByte();
		value = (value << 8) | generator.GetRandomByte();
		value = (value << 8) | generator.GetRandomByte();
		return value % end;
	};

	Vector<Vector<u8>> damagedStreams;
	Vector<GpuDecoderInput> inputs;
	for(u32 damagedStreamIndex = 0; damagedStreamIndex < kDamagedStreamCount; ++damagedStreamIndex)
	{
		const u32 streamIndex = damagedStreamIndex % (u32)streams.size();
		Vector<u8> stream = streams[streamIndex];
		u32 uncompressedByteCount = (u32)uncompressedByteCounts[streamIndex];

		switch(fnGetRandomNumber(6))
		{
		case 0: // Bytes anywhere
			for(u32 changeIndex = fnGetRandomNumber(8); changeIndex < 8; ++changeIndex)
				stream[fnGetRandomNumber((u32)stream.size())] = generator.GetRandomByte();
			break;
		case 1: // A bit at the start, which has the sizes, the tile table and the codes
			stream[fnGetRandomNumber(Math::Min((u32)stream.size(), 200u))] ^= 1 << fnGetRandomNumber(8);
			break;
		case 2: // A bit of the tile table or the start of the first block
			stream[8 + fnGetRandomNumber(12)] ^= 1 << fnGetRandomNumber(8);
			break;
		case 3: // Everything after a random byte
			for(u32 byteIndex = 12 + fnGetRandomNumber((u32)stream.size() - 12); byteIndex < (u32)stream.size(); ++byteIndex)
				stream[byteIndex] = generator.GetRandomByte();
			break;
		case 4: // Cut off
			stream.resize(1 + fnGetRandomNumber((u32)stream.size()));
			break;
		case 5: // Another size than the stream has
			uncompressedByteCount = 1 + fnGetRandomNumber(uncompressedByteCount * 2);
			break;
		}

		damagedStreams.push_back(std::move(stream));
		inputs.emplace_back(TArrayView<const u8>(damagedStreams.back().data(), damagedStreams.back().size()), uncompressedByteCount);
	}

	// Streams that decompress without end, or with as much work as possible, unless something stops them. Without bits the first block has no data, and
	// is followed by another one. With all bits set the block has the reserved type.
	for(u8 value : { 0x00, 0xFF, 0x02, 0x04 })
	{
		Vector<u8> stream(12 + 128 * 1024, value);
		const u32 header[3] = { 0xFB04u | (1 << 16), 1, 128 * 1024 };
		memcpy(stream.data(), header, sizeof(header));

		damagedStreams.push_back(std::move(stream));
		inputs.emplace_back(TArrayView<const u8>(damagedStreams.back().data(), damagedStreams.back().size()), kTileSize);
	}

	const GpuDecoderOutput output = DecompressOnGpu(inputs);
	B3D_TEST_ASSERT(output.IsRecorded && output.IsMemoryBetweenRegionsUnchanged)
	if(!output.IsRecorded)
		return;

	u32 decompressedCount = 0;
	for(u64 inputIndex = 0; inputIndex < inputs.size(); ++inputIndex)
	{
		Vector<u8> decompressedData;
		const bool isValid = UnitTestGDeflateDecoder::TryDecompress(inputs[inputIndex].Stream, decompressedData) && decompressedData.size() == inputs[inputIndex].UncompressedByteCount;
		if(isValid)
		{
			++decompressedCount;
			B3D_TEST_ASSERT_MSG(IsDecompressed(output.TileStatus[inputIndex]) && output.Data[inputIndex] == decompressedData, StringUtility::Format("The GPU couldn't decompress stream {0}, which is valid.", inputIndex))
		}
	}

	// Some damage only changes literals
	B3D_TEST_ASSERT(decompressedCount > 0 && decompressedCount < kDamagedStreamCount / 2)
}

void GDeflateTestSuite::TestGpuDecoderInvalidArguments()
{
	if(!HasGpu())
		return;

	LoggingScope logScope(*this);
	logScope.ExpectError("Cannot decompress");

	GetRenderThread().PostCommand([this]()
	{
		GpuDevice& device = *GetApplication().GetPrimaryGpuDevice();
		const TShared<GpuWorkContext> context = GpuWorkContext::Create(device);
		const TShared<render::GpuCommandBufferPool> commandBufferPool = render::GpuBarrierTestUtility::CreateCommandBufferPool(device);
		const TShared<render::GpuCommandBuffer> commandBuffer = commandBufferPool->Create(render::GpuCommandBufferCreateInformation::Create("GDeflate decoder test"));

		const TShared<render::GpuBuffer> source = device.CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), 256));
		const TShared<render::GpuBuffer> destination = device.CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kTileSize / 2, GpuBufferFlag::GpuWrite));
		const TShared<render::GpuBuffer> status = device.CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), 1, GpuBufferFlag::GpuWrite));

		auto fnRecord = [&](const GDeflateDecodeRegion& region)
		{
			return GpuGDeflateDecoder::Record(*context, *commandBuffer, source, destination, status, TArrayView<const GDeflateDecodeRegion>(&region, 1));
		};

		B3D_TEST_ASSERT(!GpuGDeflateDecoder::Record(*context, *commandBuffer, source, destination, status, TArrayView<const GDeflateDecodeRegion>()))
		B3D_TEST_ASSERT(!fnRecord(GDeflateDecodeRegion(0, 1024, 0, 0)))
		B3D_TEST_ASSERT(!fnRecord(GDeflateDecodeRegion(2, 100, 0, 100)))
		B3D_TEST_ASSERT(!fnRecord(GDeflateDecodeRegion(0, 100, 2, 100)))
		B3D_TEST_ASSERT(!fnRecord(GDeflateDecodeRegion(4, 1024, 0, 100)))
		B3D_TEST_ASSERT(!fnRecord(GDeflateDecodeRegion(0, 1024, kTileSize * 2 - 4, 100)))
		B3D_TEST_ASSERT(!fnRecord(GDeflateDecodeRegion(0, 1024, 0, kTileSize + 1))) // Two tiles, but one status word

		commandBuffer->End();
	}, "Record invalid GDeflate regions", true);
}

void GDeflateTestSuite::TestFolder()
{
	const String folder = CommandLine::GetParameterValue("test.gdeflateFolder");
	if(folder.empty() || !HasGpu())
		return;

	u64 totalByteCount = 0;
	const Vector<Vector<u8>> allData = ReadFiles(Path(folder), totalByteCount);
	B3D_TEST_ASSERT(!allData.empty())
	if(allData.empty())
		return;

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
	Vector<TArrayView<const u8>> streams;
	for(u64 dataIndex = 0; dataIndex < allData.size(); ++dataIndex)
	{
		const TShared<MemoryDataStream> stream = operations[dataIndex].GetReturnValue();
		B3D_TEST_ASSERT_MSG(IsStreamOf(stream, allData[dataIndex]), StringUtility::Format("File {0} didn't compress correctly.", dataIndex))
		if(stream != nullptr)
		{
			hash.AddCompressedTiles(*stream);
			compressedByteCount += stream->Size();
			streams.push_back(GetStreamBytes(*stream));
		}
	}

	B3D_LOG(Info, LogResources, "GDeflate: {0} files, {1} bytes compressed to {2}, {3} MiB/s, hash {4}", (u64)allData.size(), totalByteCount, compressedByteCount,
		totalByteCount / 1048576.0 / seconds, hash.GetHash());

	if(streams.size() != allData.size())
		return;

	double decoderMilliseconds = 0.0;
	B3D_TEST_ASSERT(CountGpuDecoderFailures(streams, allData, decoderMilliseconds) == 0)
	B3D_LOG(Info, LogResources, "GDeflate decoder: {0} ms GPU time, {1} MiB/s", decoderMilliseconds, totalByteCount / 1048.576 / decoderMilliseconds);
}

void GDeflateTestSuite::TestStreamFolder()
{
	const String folder = CommandLine::GetParameterValue("test.gdeflateStreamFolder");
	if(folder.empty() || !HasGpu())
		return;

	u64 compressedByteCount = 0;
	const Vector<Vector<u8>> files = ReadFiles(Path(folder), compressedByteCount);
	B3D_TEST_ASSERT(!files.empty())

	Vector<TArrayView<const u8>> streams;
	Vector<Vector<u8>> allData;
	u64 totalByteCount = 0;
	for(const Vector<u8>& file : files)
	{
		Vector<u8> data;
		const TArrayView<const u8> stream(file.data(), file.size());
		const bool isValid = UnitTestGDeflateDecoder::TryDecompress(stream, data);
		B3D_TEST_ASSERT(isValid)
		if(!isValid)
			return;

		totalByteCount += data.size();
		streams.push_back(stream);
		allData.push_back(std::move(data));
	}

	double decoderMilliseconds = 0.0;
	B3D_TEST_ASSERT(CountGpuDecoderFailures(streams, allData, decoderMilliseconds) == 0)
	B3D_LOG(Info, LogResources, "GDeflate stream decoder: {0} streams, {1} bytes decompressed to {2}, {3} ms GPU time, {4} MiB/s", (u64)files.size(), compressedByteCount, totalByteCount, decoderMilliseconds, totalByteCount / 1048.576 / decoderMilliseconds);
}
