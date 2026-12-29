//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Resources/B3DGpuGDeflateEncoder.h"

#include "B3DApplication.h"
#include "CoreObject/B3DRenderThread.h"
#include "FileSystem/B3DDataStream.h"
#include "FrameGraph/B3DFrameGraph.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/B3DGpuCommandBuffer.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuParameterSet.h"
#include "GpuBackend/B3DGpuQueue.h"
#include "GpuBackend/B3DGpuWorkContext.h"
#include "Renderer/B3DRendererMaterial.h"

using namespace b3d;

namespace b3d::render
{
	namespace
	{
		class GDeflateChainsMaterial : public RendererMaterial<GDeflateChainsMaterial> { RMAT_DEF("GDeflateChains.bsl") };
		class GDeflateMatchesMaterial : public RendererMaterial<GDeflateMatchesMaterial> { RMAT_DEF("GDeflateMatches.bsl") };
		class GDeflateCostMaterial : public RendererMaterial<GDeflateCostMaterial> { RMAT_DEF("GDeflateCost.bsl") };
		class GDeflateWalkMaterial : public RendererMaterial<GDeflateWalkMaterial> { RMAT_DEF("GDeflateWalk.bsl") };
		class GDeflateHuffmanMaterial : public RendererMaterial<GDeflateHuffmanMaterial> { RMAT_DEF("GDeflateHuffman.bsl") };
		class GDeflateEncodeMaterial : public RendererMaterial<GDeflateEncodeMaterial> { RMAT_DEF("GDeflateEncode.bsl") };

		/** Returns the variation of material @p T for the first or the final pass. */
		template<class T>
		RendererMaterialBase* GetPassVariation(GpuWorkContext& gpuContext, bool isFinalPass)
		{
			return T::Get(gpuContext, ShaderVariationParameters({ ShaderVariationParameter("FINAL_PASS", isFinalPass ? 1 : 0) }));
		}
	} // namespace
} // namespace b3d::render

namespace
{
	/** Uncompressed size of every tile of a stream but the last, in bytes. Same as TILE_SIZE in GDeflateCommon.bslinc. */
	constexpr u32 kTileSize = 64 * 1024;

	/** Maximum number of tiles in a stream, whose header has 16 bits for them. */
	constexpr u32 kMaximumTileCount = 0xFFFF;

	/** Number of bit streams that a tile is made of. */
	constexpr u32 kBitStreamCount = 32;

	/** Space for each compressed tile in the output buffer, in words. Same as OUTPUT_STRIDE in GDeflateCommon.bslinc. */
	constexpr u32 kOutputStride = 16448;

	/** Words per tile of the buffer that holds Huffman codes. Same as CODES_STRIDE in GDeflateCommon.bslinc. */
	constexpr u32 kCodesStride = 1088;

	/** Words at the end of the input buffer that the shaders may read, but don't use. */
	constexpr u32 kInputPaddingWordCount = 32;

	/** Number of groups that find the matches of a tile, with 64 positions each. */
	constexpr u32 kMatchesGroupCount = kTileSize / 64;

	/** Start of a GDeflate stream. Followed by a u32 for every tile, and then the compressed tiles. */
	struct GDeflateStreamHeader
	{
		static constexpr u8 kId = 4;

		GDeflateStreamHeader(u32 tileCount, u64 uncompressedByteCount)
			: TileCount((u16)tileCount), TileSizeIndex(1), LastTileByteCount((u32)(uncompressedByteCount % kTileSize)), Reserved(0)
		{ }

		u8 Id = kId;
		u8 InverseId = (u8)~kId;
		u16 TileCount;
		u32 TileSizeIndex : 2; /**< 1 for tiles of 64 KiB. */
		u32 LastTileByteCount : 18; /**< Uncompressed size of the last tile, or 0 if it has the full size. */
		u32 Reserved : 12;
	};

	static_assert(sizeof(GDeflateStreamHeader) == 8);

	/** Writes a tile that holds @p data without compressing it. */
	void WriteUncompressedTile(TArrayView<const u8> data, Vector<u32>& outTile)
	{
		// Each of the 32 bit streams gets a word at a time. Which one is next depends on when a decoder runs out of bits, which it checks after
		// every value it reads.
		struct BitStream
		{
			u64 PendingBits = 0;
			u32 PendingBitCount = 0;
			u32 DecoderBitCount = 32; /**< Bits that a decoder has read but not used. */
			u32 WordIndices[2] = { ~0u, ~0u }; /**< Words that the pending bits go into. */
		};

		BitStream bitStreams[kBitStreamCount];
		for(u32 bitStreamIndex = 0; bitStreamIndex < kBitStreamCount; ++bitStreamIndex)
			bitStreams[bitStreamIndex].WordIndices[0] = bitStreamIndex;

		outTile.clear();
		outTile.resize(kBitStreamCount, 0);

		auto fnWriteBits = [&bitStreams, &outTile](u32 bitStreamIndex, u32 bits, u32 bitCount)
		{
			BitStream& bitStream = bitStreams[bitStreamIndex];
			bitStream.PendingBits |= (u64)bits << bitStream.PendingBitCount;
			bitStream.PendingBitCount += bitCount;
			bitStream.DecoderBitCount -= bitCount;

			if(bitStream.PendingBitCount >= 32)
			{
				outTile[bitStream.WordIndices[0]] = (u32)bitStream.PendingBits;
				bitStream.PendingBits >>= 32;
				bitStream.PendingBitCount -= 32;
				bitStream.WordIndices[0] = bitStream.WordIndices[1];
				bitStream.WordIndices[1] = ~0u;
			}

			if(bitStream.DecoderBitCount < 32)
			{
				bitStream.WordIndices[bitStream.WordIndices[0] == ~0u ? 0 : 1] = (u32)outTile.size();
				outTile.push_back(0);
				bitStream.DecoderBitCount += 32;
			}
		};

		// The size of a block has 16 bits, so a full tile needs a second block for its last byte
		u32 blockStart = 0;
		while(blockStart < data.size())
		{
			const u32 blockByteCount = Math::Min((u32)data.size() - blockStart, 0xFFFFu);
			const bool isLastBlock = blockStart + blockByteCount == data.size();

			fnWriteBits(0, isLastBlock ? 1 : 0, 3); // Followed by two zero bits, for a block without compression
			fnWriteBits(0, blockByteCount, 16);

			for(u32 byteIndex = 0; byteIndex < blockByteCount; ++byteIndex)
				fnWriteBits(byteIndex % kBitStreamCount, data[blockStart + byteIndex], 8);

			blockStart += blockByteCount;
		}

		for(const BitStream& bitStream : bitStreams)
		{
			if(bitStream.PendingBitCount > 0)
				outTile[bitStream.WordIndices[0]] = (u32)bitStream.PendingBits;
		}
	}
} // namespace

GpuGDeflateEncoder::Request::Request(TArrayView<const u8> data, u32 tileCount)
	: Data(data), TileCount(tileCount)
{ }

GpuGDeflateEncoder::GpuGDeflateEncoder()
	: mThread([this]() { RunBatches(); })
{ }

GpuGDeflateEncoder::~GpuGDeflateEncoder()
{
	AssertIfRenderThread();

	{
		Lock lock(mMutex);
		mIsStopping = true;
		mRequestAddedSignal.NotifyAll();
	}

	mThread.WaitUntilComplete();

	if(mGpuContext != nullptr)
	{
		auto fnDestroyGpuObjects = [this]()
		{
			mInputBuffer = nullptr;
			mTilesBuffer = nullptr;
			mFence = nullptr;
			mGpuContext = nullptr;
		};

		GetRenderThread().PostCommand(std::move(fnDestroyGpuObjects), "Destroy GDeflate encoder", true);
	}
}

TAsyncOp<TShared<MemoryDataStream>> GpuGDeflateEncoder::CompressAsync(TArrayView<const u8> data)
{
	const u64 tileCount = Math::DivideAndRoundUp((u64)data.size(), (u64)kTileSize);
	if(tileCount == 0 || tileCount > kMaximumTileCount)
	{
		B3D_LOG(Error, LogResources, "Cannot compress {0} bytes with GDeflate. The size must be between 1 and {1}.", (u64)data.size(), (u64)kMaximumTileCount * kTileSize);

		TAsyncOp<TShared<MemoryDataStream>> failedOperation;
		failedOperation.CompleteOperation(nullptr);
		return failedOperation;
	}

	const TShared<Request> request = B3DMakeShared<Request>(data, (u32)tileCount);

	Lock lock(mMutex);
	mRequests.push_back(request);
	mRequestAddedSignal.NotifyOne();

	return request->Operation;
}

void GpuGDeflateEncoder::RunBatches()
{
	Thread::SetName("GDeflate encoder");

	while(BuildBatch())
	{
		bool isValid = false;
		GetRenderThread().PostCommand([this, &isValid]() { isValid = SubmitBatch(); }, "Submit GDeflate batch", true);

		if(isValid)
		{
			mFence->Wait(mFenceValue);
			GetRenderThread().PostCommand([this, &isValid]() { isValid = ReadBatch(); }, "Read GDeflate batch", true);
		}

		StoreBatch(isValid);
	}
}

bool GpuGDeflateEncoder::BuildBatch()
{
	{
		Lock lock(mMutex);
		mRequestAddedSignal.Wait(lock, [this]() { return mIsStopping || !mRequests.empty(); });

		if(mRequests.empty())
			return false;

		while(mBatchTiles.size() < kBatchTileCount && !mRequests.empty())
		{
			const TShared<Request> request = mRequests.front();
			const u64 tileOffset = (u64)request->BatchedTileCount * kTileSize;
			const u64 tileByteCount = Math::Min((u64)request->Data.size() - tileOffset, (u64)kTileSize);

			mBatchTiles.emplace_back(request, TArrayView<const u8>(request->Data.data() + tileOffset, tileByteCount));
			++request->BatchedTileCount;

			if(request->BatchedTileCount == request->TileCount)
				mRequests.pop_front();
		}
	}

	mBatchInput.resize(mBatchTiles.size() * kTileSize / sizeof(u32));
	mBatchTileRanges.clear();
	for(u32 tileIndex = 0; tileIndex < (u32)mBatchTiles.size(); ++tileIndex)
	{
		const TArrayView<const u8>& tileData = mBatchTiles[tileIndex].Data;
		u8* const tileInput = (u8*)mBatchInput.data() + tileIndex * kTileSize;

		// Shaders read whole words
		const u32 alignedByteCount = Math::DivideAndRoundUp((u32)tileData.size(), 4u) * 4u;
		memcpy(tileInput, tileData.data(), tileData.size());
		memset(tileInput + tileData.size(), 0, alignedByteCount - tileData.size());

		mBatchTileRanges.emplace_back((i32)(tileIndex * kTileSize), (i32)tileData.size());
	}

	return true;
}

bool GpuGDeflateEncoder::SubmitBatch()
{
	AssertIfNotRenderThread();

	if(mGpuContext == nullptr)
	{
		const TShared<GpuDevice> gpuDevice = GetApplication().GetPrimaryGpuDevice();
		if(gpuDevice == nullptr)
		{
			B3D_LOG(Error, LogResources, "Cannot compress with GDeflate. There is no GPU device.");
			return false;
		}

		// The encoder can run without frames, so it can't use a context that depends on them
		mGpuContext = GpuWorkContext::Create(*gpuDevice);
		mInputBuffer = gpuDevice->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kBatchTileCount * kTileSize / sizeof(u32) + kInputPaddingWordCount));
		mTilesBuffer = gpuDevice->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(Vector2I), kBatchTileCount));
		mFence = gpuDevice->CreateTimelineFence();
	}

	if(mInputBuffer == nullptr || mTilesBuffer == nullptr || mFence == nullptr)
	{
		B3D_LOG(Error, LogResources, "Cannot compress with GDeflate. Creating the GPU resources failed.");
		return false;
	}

	// Compute passes in the order they run. Those with one group for each tile dispatch as many groups as there are tiles.
	struct EncoderPass
	{
		EncoderPass(const char* name, render::RendererMaterialBase* material, bool hasGroupPerTile = true)
			: Name(name), Material(material), HasGroupPerTile(hasGroupPerTile)
		{ }

		const char* Name;
		render::RendererMaterialBase* Material;
		bool HasGroupPerTile;
	};

	const EncoderPass encoderPasses[] =
	{
		EncoderPass("GDeflateChains", render::GDeflateChainsMaterial::Get(*mGpuContext)),
		EncoderPass("GDeflateMatches", render::GDeflateMatchesMaterial::Get(*mGpuContext), false),
		EncoderPass("GDeflateCost first", render::GetPassVariation<render::GDeflateCostMaterial>(*mGpuContext, false)),
		EncoderPass("GDeflateWalk first", render::GetPassVariation<render::GDeflateWalkMaterial>(*mGpuContext, false)),
		EncoderPass("GDeflateHuffman first", render::GetPassVariation<render::GDeflateHuffmanMaterial>(*mGpuContext, false)),
		EncoderPass("GDeflateCost final", render::GetPassVariation<render::GDeflateCostMaterial>(*mGpuContext, true)),
		EncoderPass("GDeflateWalk final", render::GetPassVariation<render::GDeflateWalkMaterial>(*mGpuContext, true)),
		EncoderPass("GDeflateHuffman final", render::GetPassVariation<render::GDeflateHuffmanMaterial>(*mGpuContext, true)),
		EncoderPass("GDeflateEncode", render::GDeflateEncodeMaterial::Get(*mGpuContext))
	};

	for(const EncoderPass& encoderPass : encoderPasses)
	{
		if(encoderPass.Material == nullptr || encoderPass.Material->GetComputePipeline() == nullptr)
		{
			B3D_LOG(Error, LogResources, "Cannot compress with GDeflate. The shader of pass {0} is not available.", encoderPass.Name);
			return false;
		}
	}

	render::GpuBufferUtility::Write(mInputBuffer, 0, (u32)(mBatchInput.size() * sizeof(u32)), mBatchInput.data());
	render::GpuBufferUtility::Write(mTilesBuffer, 0, (u32)(mBatchTileRanges.size() * sizeof(Vector2I)), mBatchTileRanges.data());

	render::FrameGraph graph(*mGpuContext, "GDeflateEncode");

	auto fnCreateBuffer = [&graph](const char* name, u32 wordsPerTile)
	{
		return graph.CreateBuffer(name, GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kBatchTileCount * wordsPerTile, GpuBufferFlag::GpuWrite));
	};

	const TShared<render::GpuBuffer> outputBuffer = fnCreateBuffer("GDeflateOutput", kOutputStride);
	const TShared<render::GpuBuffer> outputWordCountsBuffer = fnCreateBuffer("GDeflateOutputWordCounts", 1);

	struct EncoderBuffer
	{
		EncoderBuffer(const char* parameterName, const TShared<render::GpuBuffer>& buffer)
			: ParameterName(parameterName), Buffer(buffer)
		{ }

		const char* ParameterName;
		TShared<render::GpuBuffer> Buffer;
	};

	const EncoderBuffer buffers[] =
	{
		EncoderBuffer("gInput", mInputBuffer),
		EncoderBuffer("gTiles", mTilesBuffer),
		EncoderBuffer("gPreviousPositions", fnCreateBuffer("GDeflatePreviousPositions", kTileSize / 2)),
		EncoderBuffer("gMatches", fnCreateBuffer("GDeflateMatches", kTileSize)),
		EncoderBuffer("gTokens", fnCreateBuffer("GDeflateTokens", kTileSize)),
		EncoderBuffer("gCodes", fnCreateBuffer("GDeflateCodes", kCodesStride)),
		EncoderBuffer("gOutput", outputBuffer),
		EncoderBuffer("gOutputWordCounts", outputWordCountsBuffer)
	};

	const u32 tileCount = (u32)mBatchTiles.size();
	for(const EncoderPass& encoderPass : encoderPasses)
	{
		render::RendererMaterialBase* const material = encoderPass.Material;
		const GpuPipelineParameterLayout& parameterLayout = *material->GetComputePipeline()->GetParameterLayout();

		render::FrameGraphComputePass pass;
		const TShared<render::GpuParameterSet> parameterSet = material->CreateGpuParameterSet(pass);
		for(const EncoderBuffer& buffer : buffers)
		{
			render::GpuParameterStorageBuffer parameter;
			if(parameterLayout.TryGetStorageBufferParameter(buffer.ParameterName, parameter))
				parameter.Set(parameterSet, buffer.Buffer);
		}

		const Vector2I groupCount = encoderPass.HasGroupPerTile ? Vector2I((i32)tileCount, 1) : Vector2I((i32)kMatchesGroupCount, (i32)tileCount);
		graph.AddComputePass(encoderPass.Name, std::move(pass), [material, parameterSet, groupCount](render::FrameGraphPassContext& passContext)
		{
			render::GpuCommandBuffer& commandBuffer = passContext.GetCommandBuffer();
			material->Bind(commandBuffer, parameterSet);
			commandBuffer.DispatchCompute((u32)groupCount.X, (u32)groupCount.Y);
		});
	}

	mReadOutputOperation = render::GpuBufferUtility::ReadAsync(graph, outputBuffer, 0, tileCount * kOutputStride * sizeof(u32));
	mReadOutputWordCountsOperation = render::GpuBufferUtility::ReadAsync(graph, outputWordCountsBuffer, 0, tileCount * sizeof(u32));

	graph.AddSignalFence(mFence, ++mFenceValue);
	graph.Compile();
	graph.Execute();
	return true;
}

bool GpuGDeflateEncoder::ReadBatch()
{
	AssertIfNotRenderThread();

	// Completes the reads, which otherwise happens at the end of a frame. This must be on the render thread, as there may be no submit thread.
	mGpuContext->GetDevice().GetQueue(GQT_GRAPHICS, 0)->WaitUntilFence(mFence, mFenceValue);
	mBatchOutput = mReadOutputOperation.HasCompleted() ? mReadOutputOperation.GetReturnValue() : nullptr;
	mBatchOutputWordCounts = mReadOutputWordCountsOperation.HasCompleted() ? mReadOutputWordCountsOperation.GetReturnValue() : nullptr;

	mGpuContext->AdvanceFrame();

	if(mBatchOutput == nullptr || mBatchOutputWordCounts == nullptr)
	{
		B3D_LOG(Error, LogResources, "Compressing with GDeflate failed. The result can't be read from the GPU.");
		return false;
	}

	// A tile has at least one word for each bit stream, unless the shaders didn't run or couldn't finish it
	const u32* const outputWordCounts = (const u32*)mBatchOutputWordCounts->Data();
	for(u32 tileIndex = 0; tileIndex < (u32)mBatchTiles.size(); ++tileIndex)
	{
		if(outputWordCounts[tileIndex] < kBitStreamCount)
		{
			B3D_LOG(Error, LogResources, "Compressing with GDeflate failed. The GPU returned an invalid tile.");
			return false;
		}
	}

	return true;
}

void GpuGDeflateEncoder::StoreBatch(bool isValid)
{
	for(u32 tileIndex = 0; tileIndex < (u32)mBatchTiles.size(); ++tileIndex)
	{
		const TShared<Request>& request = mBatchTiles[tileIndex].Request;
		if(request->HasFailed)
			continue;

		if(!isValid)
		{
			request->HasFailed = true;

			// Skip the tiles that aren't part of a batch yet
			{
				Lock lock(mMutex);
				if(!mRequests.empty() && mRequests.front() == request)
					mRequests.pop_front();
			}

			request->Operation.CompleteOperation(nullptr);
			continue;
		}

		const TArrayView<const u8>& tileData = mBatchTiles[tileIndex].Data;
		const u8* compressedTile = mBatchOutput->Data() + (u64)tileIndex * kOutputStride * sizeof(u32);
		u32 compressedByteCount = ((const u32*)mBatchOutputWordCounts->Data())[tileIndex] * sizeof(u32);
		if(compressedByteCount > tileData.size())
		{
			WriteUncompressedTile(tileData, mUncompressedTile);

			const u32 uncompressedByteCount = (u32)(mUncompressedTile.size() * sizeof(u32));
			if(uncompressedByteCount < compressedByteCount)
			{
				compressedTile = (const u8*)mUncompressedTile.data();
				compressedByteCount = uncompressedByteCount;
			}
		}

		request->CompressedTiles.emplace_back(compressedTile, compressedTile + compressedByteCount);
		if(request->CompressedTiles.size() < request->TileCount)
			continue;

		// Entry 0 holds the size of the last tile instead, as the offset of the first tile is always zero
		mTileOffsets.resize(request->TileCount);
		u64 tileOffset = 0;
		for(u32 requestTileIndex = 0; requestTileIndex < request->TileCount; ++requestTileIndex)
		{
			mTileOffsets[requestTileIndex] = (u32)tileOffset;
			tileOffset += request->CompressedTiles[requestTileIndex].size();
		}

		mTileOffsets[0] = compressedByteCount;

		// Only happens for data close to the maximum size that can't be compressed
		if(tileOffset - compressedByteCount > std::numeric_limits<u32>::max())
		{
			B3D_LOG(Error, LogResources, "Compressing with GDeflate failed. The compressed data is larger than 4 GiB.");
			request->HasFailed = true;
			request->Operation.CompleteOperation(nullptr);
			continue;
		}

		const GDeflateStreamHeader header(request->TileCount, request->Data.size());
		const TShared<MemoryDataStream> stream = B3DMakeShared<MemoryDataStream>(sizeof(header) + mTileOffsets.size() * sizeof(u32) + tileOffset);
		stream->Write(&header, sizeof(header));
		stream->Write(mTileOffsets.data(), mTileOffsets.size() * sizeof(u32));
		for(const Vector<u8>& tile : request->CompressedTiles)
			stream->Write(tile.data(), tile.size());

		stream->Seek(0);
		request->Operation.CompleteOperation(stream);
	}

	mBatchTiles.clear();
	mBatchOutput = nullptr;
	mBatchOutputWordCounts = nullptr;
}
