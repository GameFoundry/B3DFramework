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
#include "GpuBackend/B3DGpuMemoryManager.h"
#include "GpuBackend/B3DGpuParameterSet.h"
#include "GpuBackend/B3DGpuQueue.h"
#include "GpuBackend/B3DGpuWorkContext.h"
#include "Math/B3DVector2.h"
#include "Renderer/B3DRendererMaterial.h"
#include "Threading/B3DScheduler.h"
#include "Threading/B3DWaitGroup.h"
#include "Utility/B3DBitwise.h"
#include "Utility/B3DConfigVariable.h"

using namespace b3d;

namespace b3d::render
{
	namespace
	{
		class GDeflateChainsMaterial : public RendererMaterial<GDeflateChainsMaterial> { RMAT_DEF("GDeflate/GDeflateChains.bsl") };
		class GDeflateMatchesMaterial : public RendererMaterial<GDeflateMatchesMaterial> { RMAT_DEF("GDeflate/GDeflateMatches.bsl") };
		class GDeflateCostMaterial : public RendererMaterial<GDeflateCostMaterial> { RMAT_DEF("GDeflate/GDeflateCost.bsl") };
		class GDeflateWalkMaterial : public RendererMaterial<GDeflateWalkMaterial> { RMAT_DEF("GDeflate/GDeflateWalk.bsl") };
		class GDeflateHuffmanMaterial : public RendererMaterial<GDeflateHuffmanMaterial> { RMAT_DEF("GDeflate/GDeflateHuffman.bsl") };
		class GDeflateEncodeMaterial : public RendererMaterial<GDeflateEncodeMaterial> { RMAT_DEF("GDeflate/GDeflateEncode.bsl") };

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
	/** Uncompressed size of every tile of a stream but the last, in bytes. Same as TILE_SIZE in GDeflateFormat.bslinc. */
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

	/** Data of a tile, and its offset and size. */
	constexpr u32 kStagingInputByteCountPerTile = kTileSize + (u32)sizeof(Vector2I);

	/** Space for a compressed tile, and its number of words. */
	constexpr u32 kStagingOutputByteCountPerTile = (kOutputStride + 1) * (u32)sizeof(u32);

	/** Names of the compute passes, in the order they run. */
	constexpr const char* kPassNames[] = { "GDeflateChains", "GDeflateMatches", "GDeflateCost first", "GDeflateWalk first", "GDeflateHuffman first", "GDeflateCost final", "GDeflateWalk final", "GDeflateHuffman final", "GDeflateEncode" };

	/** GPU time that a batch may take. Short enough for frames to be rendered in between, and far below the limit of the operating system. */
	constexpr float kTargetBatchMilliseconds = 50.0f;

	/** Maximum number of tiles in a batch. The largest buffer then has 128 MiB, which every device supports. */
	constexpr u32 kMaximumBatchTileCount = 512;

	/** Maximum factor by which a batch can be larger than one whose GPU time was measured. */
	constexpr float kMaximumBatchGrowth = 4.0f;

	/** GPU memory that a batch needs for each tile, in bytes. */
	constexpr u64 kGpuMemoryPerTile = 776 * 1024;

	/** A batch uses at most the free GPU memory divided by this. */
	constexpr u64 kFreeMemoryDivisor = 4;

	/** Time without requests after which the encoder releases its GPU memory. */
	constexpr std::chrono::seconds kIdleTimeBeforeRelease(5);

#if B3D_BUILD_TYPE_DEVELOPMENT
	TConfigVariable gGpuLogGDeflateTimings("gpu.LogGDeflateTimings",
		"Log the size and the GPU time of every batch of tiles that is compressed with GDeflate. Development builds only.",
		false);
#endif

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

	/** Calls @p fnProcessItem with every index below @p itemCount, and returns once all calls are done. They can run at the same time, on any thread and in any order. */
	template<class FunctionType>
	void ForEachInParallel(u32 itemCount, const FunctionType& fnProcessItem) // TODO - This should move to a utility layer so other code can use it, but probably needs a way to limit to actual CPU core count and pin to cores (or might be fine as is, but that needs profiling)
	{
		constexpr u32 kItemsPerTask = 32;

		auto fnProcessItems = [&fnProcessItem](u32 firstItemIndex, u32 endItemIndex)
		{
			for(u32 itemIndex = firstItemIndex; itemIndex < endItemIndex; ++itemIndex)
				fnProcessItem(itemIndex);
		};

		if(itemCount <= kItemsPerTask)
		{
			fnProcessItems(0, itemCount);
			return;
		}

		WaitGroup waitGroup(Math::DivideAndRoundUp(itemCount, kItemsPerTask));
		for(u32 firstItemIndex = 0; firstItemIndex < itemCount; firstItemIndex += kItemsPerTask)
		{
			GetApplication().GetTaskScheduler().Post(SchedulerTask([&fnProcessItems, &waitGroup, firstItemIndex, itemCount]()
			{
				fnProcessItems(firstItemIndex, Math::Min(firstItemIndex + kItemsPerTask, itemCount));
				waitGroup.NotifyDone();
			}, "Copy GDeflate tiles"));
		}

		waitGroup.Wait();
	}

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
		outTile.reserve(kOutputStride);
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
	: mBatchTileCountLimit(kMaximumBatchTileCount), mThread([this]() { RunBatches(); })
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
	DestroyGpuObjects();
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

	for(u32 batchIndex = 0;; ++batchIndex)
	{
		// The batches take turns, so this is the one that was submitted first. While its output is stored and its next tiles are copied, the GPU
		// compresses the other batch.
		Batch& batch = mBatches[batchIndex % kBatchesInFlight];
		WaitAndStoreBatch(batch);

		const bool isAnyBatchInFlight = std::any_of(std::begin(mBatches), std::end(mBatches), [](const Batch& other) { return !other.Tiles.empty(); });
		if(!BuildBatch(batch, !isAnyBatchInFlight))
		{
			if(isAnyBatchInFlight)
				continue;

			break;
		}

		if(CopyBatchInput(batch))
			GetRenderThread().PostCommand([this, &batch]() { SubmitBatch(batch); }, "Submit GDeflate batch", true);
	}
}

bool GpuGDeflateEncoder::BuildBatch(Batch& batch, bool canWait)
{
	Lock lock(mMutex);

	auto fnCanContinue = [this]() { return mIsStopping || !mRequests.empty(); };
	if(canWait && !mRequestAddedSignal.WaitFor(lock, kIdleTimeBeforeRelease, fnCanContinue))
	{
		lock.unlock();
		DestroyGpuObjects();
		lock.lock();

		mRequestAddedSignal.Wait(lock, fnCanContinue);
	}

	while(batch.Tiles.size() < mMaximumBatchTileCount && !mRequests.empty())
	{
		const TShared<Request> request = mRequests.front();
		const u64 tileOffset = (u64)request->BatchedTileCount * kTileSize;
		const u64 tileByteCount = Math::Min((u64)request->Data.size() - tileOffset, (u64)kTileSize);

		batch.Tiles.emplace_back(request, TArrayView<const u8>(request->Data.data() + tileOffset, tileByteCount));
		++request->BatchedTileCount;

		if(request->BatchedTileCount == request->TileCount)
			mRequests.pop_front();
	}

	return !batch.Tiles.empty();
}

bool GpuGDeflateEncoder::CopyBatchInput(Batch& batch)
{
	const TShared<GpuDevice> gpuDevice = GetApplication().GetPrimaryGpuDevice();
	if(gpuDevice == nullptr)
	{
		B3D_LOG(Error, LogResources, "Cannot compress with GDeflate. There is no GPU device.");
		return false;
	}

	if(IsDeviceLost())
	{
		B3D_LOG(Error, LogResources, "Cannot compress with GDeflate. The GPU device was lost.");
		return false;
	}

	const u32 tileCount = (u32)batch.Tiles.size();
	const u32 inputByteCount = tileCount * kStagingInputByteCountPerTile;
	if(batch.StagingTileCapacity < tileCount)
	{
		batch.StagingTileCapacity = Bitwise::NextPow2(tileCount);
		batch.Input = gpuDevice->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingWrite(batch.StagingTileCapacity * kStagingInputByteCountPerTile));
		batch.Output = gpuDevice->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(batch.StagingTileCapacity * kStagingOutputByteCountPerTile));
	}

	auto fnHasMemory = [](const TShared<render::GpuBuffer>& buffer) { return buffer != nullptr && buffer->GetGpuResource() != nullptr; };
	if(!fnHasMemory(batch.Input) || !fnHasMemory(batch.Output))
	{
		B3D_LOG(Error, LogResources, "Cannot compress with GDeflate. Creating the staging buffers for {0} tiles failed.", batch.StagingTileCapacity);
		LimitBatchSizeAfterFailure(tileCount);
		batch.StagingTileCapacity = 0;
		return false;
	}

	const render::GpuBufferMappedScope mapping = batch.Input->Map(0, inputByteCount, GpuMapOption::Write);
	u8* const mappedInput = (u8*)mapping.GetMappedMemory();
	Vector2I* const tileRanges = (Vector2I*)(mappedInput + tileCount * kTileSize);

	ForEachInParallel(tileCount, [&batch, mappedInput, tileRanges](u32 tileIndex)
	{
		const TArrayView<const u8>& tileData = batch.Tiles[tileIndex].Data;
		u8* const tileInput = mappedInput + tileIndex * kTileSize;

		// Shaders read whole words
		const u32 alignedByteCount = Math::DivideAndRoundUp((u32)tileData.size(), 4u) * 4u;
		memcpy(tileInput, tileData.data(), tileData.size());
		memset(tileInput + tileData.size(), 0, alignedByteCount - tileData.size());

		tileRanges[tileIndex] = Vector2I((i32)(tileIndex * kTileSize), (i32)tileData.size());
	});

	return true;
}

void GpuGDeflateEncoder::SubmitBatch(Batch& batch)
{
	AssertIfNotRenderThread();

	if(mGpuContext == nullptr)
	{
		// The encoder can run without frames, so it can't use a context that depends on them
		GpuDevice& gpuDevice = *GetApplication().GetPrimaryGpuDevice();
		mGpuContext = GpuWorkContext::Create(gpuDevice);
		mFence = gpuDevice.CreateTimelineFence();
		mLastFenceValue = 0;
	}

	// Compute passes in the order they run. Those with one group for each tile dispatch as many groups as there are tiles.
	struct EncoderPass
	{
		EncoderPass(render::RendererMaterialBase* material, bool hasGroupPerTile = true)
			: Material(material), HasGroupPerTile(hasGroupPerTile)
		{ }

		render::RendererMaterialBase* Material;
		bool HasGroupPerTile;
	};

	const EncoderPass encoderPasses[] =
	{
		EncoderPass(render::GDeflateChainsMaterial::Get(*mGpuContext)),
		EncoderPass(render::GDeflateMatchesMaterial::Get(*mGpuContext), false),
		EncoderPass(render::GetPassVariation<render::GDeflateCostMaterial>(*mGpuContext, false)),
		EncoderPass(render::GetPassVariation<render::GDeflateWalkMaterial>(*mGpuContext, false)),
		EncoderPass(render::GetPassVariation<render::GDeflateHuffmanMaterial>(*mGpuContext, false)),
		EncoderPass(render::GetPassVariation<render::GDeflateCostMaterial>(*mGpuContext, true)),
		EncoderPass(render::GetPassVariation<render::GDeflateWalkMaterial>(*mGpuContext, true)),
		EncoderPass(render::GetPassVariation<render::GDeflateHuffmanMaterial>(*mGpuContext, true)),
		EncoderPass(render::GDeflateEncodeMaterial::Get(*mGpuContext))
	};

	static_assert(std::size(encoderPasses) == std::size(kPassNames));

	for(u32 passIndex = 0; passIndex < (u32)std::size(encoderPasses); ++passIndex)
	{
		const render::RendererMaterialBase* const material = encoderPasses[passIndex].Material;
		if(material == nullptr || material->GetComputePipeline() == nullptr)
		{
			B3D_LOG(Error, LogResources, "Cannot compress with GDeflate. The shader of pass {0} is not available.", kPassNames[passIndex]);
			return;
		}
	}

	// Without timestamps the batches keep their initial size
	if(batch.TimestampQueryPool == nullptr)
	{
		render::GpuQueryPoolCreateInformation queryPoolInformation;
		queryPoolInformation.Type = render::GpuQueryType::Timestamp;
		queryPoolInformation.PoolSize = (u32)std::size(encoderPasses) + 1;
		batch.TimestampQueryPool = mGpuContext->GetDevice().CreateQueryPool(queryPoolInformation);
	}

	batch.TimestampQueryIds.Clear();

	auto fnWriteTimestamp = [&batch](render::GpuCommandBuffer& commandBuffer)
	{
		if(batch.TimestampQueryPool == nullptr)
			return;

		if(batch.TimestampQueryIds.Empty())
			commandBuffer.ResetQueries(batch.TimestampQueryPool);

		batch.TimestampQueryIds.Add(batch.TimestampQueryPool->AllocateQuery());
		commandBuffer.WriteTimestamp(batch.TimestampQueryIds.Back(), batch.TimestampQueryPool);
	};

	render::FrameGraph graph(*mGpuContext, "GDeflateEncode");

	// The graph keeps its buffers for later batches of the same size, so round the size to have few different ones
	const u32 tileCount = (u32)batch.Tiles.size();
	const u32 tileCapacity = Bitwise::NextPow2(tileCount);
	auto fnCreateBuffer = [&graph](const char* name, u32 elementSize, u32 elementCount)
	{
		return graph.CreateBuffer(name, GpuBufferCreateInformation::CreateStructuredStorage(elementSize, elementCount, GpuBufferFlag::GpuWrite));
	};

	const TShared<render::GpuBuffer> inputBuffer = fnCreateBuffer("GDeflateInput", sizeof(u32), tileCapacity * kTileSize / sizeof(u32) + kInputPaddingWordCount);
	const TShared<render::GpuBuffer> tilesBuffer = fnCreateBuffer("GDeflateTiles", sizeof(Vector2I), tileCapacity);
	const TShared<render::GpuBuffer> outputBuffer = fnCreateBuffer("GDeflateOutput", sizeof(u32), tileCapacity * kOutputStride);
	const TShared<render::GpuBuffer> outputWordCountsBuffer = fnCreateBuffer("GDeflateOutputWordCounts", sizeof(u32), tileCapacity);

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
		EncoderBuffer("gInput", inputBuffer),
		EncoderBuffer("gTiles", tilesBuffer),
		EncoderBuffer("gPreviousPositions", fnCreateBuffer("GDeflatePreviousPositions", sizeof(u32), tileCapacity * kTileSize / 2)),
		EncoderBuffer("gMatches", fnCreateBuffer("GDeflateMatches", sizeof(u32), tileCapacity * kTileSize)),
		EncoderBuffer("gTokens", fnCreateBuffer("GDeflateTokens", sizeof(u32), tileCapacity * kTileSize)),
		EncoderBuffer("gCodes", fnCreateBuffer("GDeflateCodes", sizeof(u32), tileCapacity * kCodesStride)),
		EncoderBuffer("gOutput", outputBuffer),
		EncoderBuffer("gOutputWordCounts", outputWordCountsBuffer)
	};

	for(const EncoderBuffer& buffer : buffers)
	{
		if(buffer.Buffer == nullptr)
		{
			B3D_LOG(Error, LogResources, "Cannot compress with GDeflate. Creating the GPU buffers for {0} tiles failed.", tileCapacity);
			return;
		}
	}

	// The buffers get their memory when the graph is compiled. A compiled graph must be executed, so its passes do nothing if that failed.
	bool hasMemory = false;

	graph.ImportBuffer(batch.Input);
	graph.ImportBuffer(batch.Output);

	render::FrameGraphCopyPass uploadPass;
	uploadPass.AddSource(batch.Input);
	uploadPass.AddDestination(inputBuffer);
	uploadPass.AddDestination(tilesBuffer);
	graph.AddCopyPass("GDeflateUpload", std::move(uploadPass), [&batch, &inputBuffer, &tilesBuffer, &hasMemory, tileCount](render::FrameGraphPassContext& passContext)
	{
		if(!hasMemory)
			return;

		const u32 inputByteCount = tileCount * kTileSize;
		passContext.GetCommandBuffer().CopyBufferToBuffer(batch.Input, inputBuffer, 0, 0, inputByteCount);
		passContext.GetCommandBuffer().CopyBufferToBuffer(batch.Input, tilesBuffer, inputByteCount, 0, tileCount * sizeof(Vector2I));
	});

	for(u32 passIndex = 0; passIndex < (u32)std::size(encoderPasses); ++passIndex)
	{
		render::RendererMaterialBase* const material = encoderPasses[passIndex].Material;
		const GpuPipelineParameterLayout& parameterLayout = *material->GetComputePipeline()->GetParameterLayout();

		render::FrameGraphComputePass pass;
		const TShared<render::GpuParameterSet> parameterSet = material->CreateGpuParameterSet(pass);
		for(const EncoderBuffer& buffer : buffers)
		{
			render::GpuParameterStorageBuffer parameter;
			if(parameterLayout.TryGetStorageBufferParameter(buffer.ParameterName, parameter))
				parameter.Set(parameterSet, buffer.Buffer);
		}

		const Vector2I groupCount = encoderPasses[passIndex].HasGroupPerTile ? Vector2I((i32)tileCount, 1) : Vector2I((i32)kMatchesGroupCount, (i32)tileCount);
		graph.AddComputePass(kPassNames[passIndex], std::move(pass), [material, parameterSet, groupCount, passIndex, &hasMemory, &fnWriteTimestamp](render::FrameGraphPassContext& passContext)
		{
			if(!hasMemory)
				return;

			render::GpuCommandBuffer& commandBuffer = passContext.GetCommandBuffer();
			if(passIndex == 0)
				fnWriteTimestamp(commandBuffer);

			material->Bind(commandBuffer, parameterSet);
			commandBuffer.DispatchCompute((u32)groupCount.X, (u32)groupCount.Y);
			fnWriteTimestamp(commandBuffer);
		});
	}

	render::FrameGraphCopyPass readbackPass;
	readbackPass.AddSource(outputBuffer);
	readbackPass.AddSource(outputWordCountsBuffer);
	readbackPass.AddDestination(batch.Output);
	graph.AddCopyPass("GDeflateReadback", std::move(readbackPass), [&batch, &outputBuffer, &outputWordCountsBuffer, &hasMemory, tileCount](render::FrameGraphPassContext& passContext)
	{
		if(!hasMemory)
			return;

		const u32 outputByteCount = tileCount * kOutputStride * sizeof(u32);
		passContext.GetCommandBuffer().CopyBufferToBuffer(outputBuffer, batch.Output, 0, 0, outputByteCount);
		passContext.GetCommandBuffer().CopyBufferToBuffer(outputWordCountsBuffer, batch.Output, 0, outputByteCount, tileCount * sizeof(u32));
	});

	graph.AddSignalFence(mFence, ++mLastFenceValue);
	graph.Compile();

	hasMemory = std::all_of(std::begin(buffers), std::end(buffers), [](const EncoderBuffer& buffer) { return buffer.Buffer->GetGpuResource() != nullptr; });
	if(!hasMemory)
	{
		B3D_LOG(Error, LogResources, "Cannot compress with GDeflate. There is not enough GPU memory for {0} tiles.", tileCapacity);
		LimitBatchSizeAfterFailure(tileCount);
	}

	graph.Execute();

	batch.FenceValue = mLastFenceValue;
	batch.HasGpuOutput = hasMemory;
}

void GpuGDeflateEncoder::WaitAndStoreBatch(Batch& batch)
{
	if(batch.Tiles.empty())
		return;

	bool isValid = false;
	if(batch.FenceValue != 0)
	{
		mFence->Wait(batch.FenceValue);
		GetRenderThread().PostCommand([this, &batch]() { ReleaseSubmissionAndMeasureTime(batch); }, "Release GDeflate submission", true);

		if(IsDeviceLost())
			B3D_LOG(Error, LogResources, "Compressing with GDeflate failed. The GPU device was lost.");
		else if(batch.HasGpuOutput)
		{
			const u32 tileCount = (u32)batch.Tiles.size();
			const render::GpuBufferMappedScope mapping = batch.Output->Map(tileCount * kOutputStride * sizeof(u32), tileCount * sizeof(u32), GpuMapOption::Read);
			const u32* const outputWordCounts = (const u32*)mapping.GetMappedMemory();

			// A tile has at least one word for each bit stream, unless the shaders couldn't finish it
			isValid = std::all_of(outputWordCounts, outputWordCounts + tileCount, [](u32 wordCount) { return wordCount >= kBitStreamCount; });
			if(!isValid)
				B3D_LOG(Error, LogResources, "Compressing with GDeflate failed. The GPU returned an invalid tile.");
		}
	}

	StoreBatch(batch, isValid);

	batch.Tiles.clear();
	batch.FenceValue = 0;
	batch.HasGpuOutput = false;
}

void GpuGDeflateEncoder::ReleaseSubmissionAndMeasureTime(Batch& batch)
{
	AssertIfNotRenderThread();

	// Processes the end of the submission, which otherwise happens at the end of a frame. This must be on the render thread, as there may be no
	// submit thread.
	GpuDevice& gpuDevice = mGpuContext->GetDevice();
	gpuDevice.GetQueue(GQT_GRAPHICS, 0)->WaitUntilFence(mFence, batch.FenceValue);
	mGpuContext->AdvanceFrame();

	const bool hasTimestamps = batch.TimestampQueryIds.Size() == std::size(kPassNames) + 1 && batch.TimestampQueryPool->TryResolve(false);
	if(!hasTimestamps)
		return;

	auto fnGetMilliseconds = [&batch, &gpuDevice](u32 firstTimestampIndex, u32 lastTimestampIndex)
	{
		const u64 begin = batch.TimestampQueryPool->GetQueryResult(batch.TimestampQueryIds[firstTimestampIndex]);
		const u64 end = batch.TimestampQueryPool->GetQueryResult(batch.TimestampQueryIds[lastTimestampIndex]);
		return end > begin ? gpuDevice.ConvertTimestampToMilliseconds(end - begin) : 0.0f;
	};

	const u32 tileCount = (u32)batch.Tiles.size();
	const float milliseconds = fnGetMilliseconds(0, (u32)std::size(kPassNames));
	if(milliseconds > 0.0f)
	{
		// Small batches are slower per tile than large ones, so one that is fast enough never lowers the maximum
		const float targetTileCount = (float)tileCount / milliseconds * kTargetBatchMilliseconds;
		if(milliseconds > kTargetBatchMilliseconds)
			mMaximumBatchTileCount = Math::Max((u32)targetTileCount, 1u);
		else
			mMaximumBatchTileCount = Math::Max(mMaximumBatchTileCount, (u32)Math::Min(targetTileCount, (float)tileCount * kMaximumBatchGrowth));

		u32 tileCountLimit = mBatchTileCountLimit;
		const GpuMemoryManager& memoryManager = gpuDevice.GetMemoryManager();
		if(const TOptional<u64> memoryCapacity = memoryManager.GetDeviceMemoryCapacity())
		{
			const u64 usedMemory = memoryManager.GetDeviceMemoryUsage().value_or(0);
			const u64 freeMemory = *memoryCapacity - Math::Min(*memoryCapacity, usedMemory);
			const u32 affordableTileCount = (u32)Math::Clamp(freeMemory / kFreeMemoryDivisor / kGpuMemoryPerTile, (u64)1, (u64)tileCountLimit);

			// Buffers have space for a power of two tiles, so round down to one
			tileCountLimit = Bitwise::NextPow2(affordableTileCount / 2 + 1);
		}

		mMaximumBatchTileCount = Math::Min(mMaximumBatchTileCount, tileCountLimit);
	}

#if B3D_BUILD_TYPE_DEVELOPMENT
	if(gGpuLogGDeflateTimings.Get())
	{
		StringStream passTimings;
		for(u32 passIndex = 0; passIndex < (u32)std::size(kPassNames); ++passIndex)
			passTimings << ", " << kPassNames[passIndex] << " " << fnGetMilliseconds(passIndex, passIndex + 1);

		B3D_LOG(Info, LogResources, "[GDeflate] {0} tiles in {1} ms GPU time, next batch up to {2} tiles{3}", tileCount, milliseconds, mMaximumBatchTileCount, passTimings.str());
	}
#endif
}

void GpuGDeflateEncoder::DestroyGpuObjects()
{
	auto fnDestroyGpuObjects = [this]()
	{
		for(Batch& batch : mBatches)
			batch = Batch();

		mFence = nullptr;
		mGpuContext = nullptr;
		mBatchTileCountLimit = kMaximumBatchTileCount;
	};

	if(mFence != nullptr)
		GetRenderThread().PostCommand(std::move(fnDestroyGpuObjects), "Destroy GDeflate encoder", true);
}

void GpuGDeflateEncoder::LimitBatchSizeAfterFailure(u32 tileCount)
{
	// Buffers have space for a power of two tiles, so go to the next smaller one
	mBatchTileCountLimit = Math::Max(Bitwise::NextPow2(tileCount) / 2, 1u);
	mMaximumBatchTileCount = Math::Min(mMaximumBatchTileCount, mBatchTileCountLimit);
}

bool GpuGDeflateEncoder::IsDeviceLost() const
{
	// Fences get this value when the device is lost
	return mFence != nullptr && mFence->GetCompletedValue() == ~0ull;
}

void GpuGDeflateEncoder::StoreBatch(const Batch& batch, bool isValid)
{
	const u32 tileCount = (u32)batch.Tiles.size();
	if(!isValid)
	{
		for(const BatchTile& tile : batch.Tiles)
		{
			if(tile.Request->HasFailed)
				continue;

			tile.Request->HasFailed = true;

			// Skip the tiles that aren't part of a batch yet
			{
				Lock lock(mMutex);
				if(!mRequests.empty() && mRequests.front() == tile.Request)
					mRequests.pop_front();
			}

			tile.Request->Operation.CompleteOperation(nullptr);
		}

		return;
	}

	FrameAllocatorScope frameScope;
	FrameVector<Vector<u8>> compressedTiles(tileCount);
	{
		const render::GpuBufferMappedScope mapping = batch.Output->Map(0, tileCount * kStagingOutputByteCountPerTile, GpuMapOption::Read);
		const u32* const mappedOutput = (const u32*)mapping.GetMappedMemory();

		ForEachInParallel(tileCount, [&batch, &compressedTiles, mappedOutput, tileCount](u32 tileIndex)
		{
			// The request failed because of tiles in another batch, after which its data may be freed
			const BatchTile& tile = batch.Tiles[tileIndex];
			if(tile.Request->HasFailed)
				return;

			// Tiles that don't fit in the output still have their full number of words here. It is larger than the data, so they are replaced below.
			const u8* compressedTile = (const u8*)(mappedOutput + tileIndex * kOutputStride);
			u32 compressedByteCount = mappedOutput[tileCount * kOutputStride + tileIndex] * sizeof(u32);

			Vector<u32> uncompressedTile;
			if(compressedByteCount > tile.Data.size())
			{
				WriteUncompressedTile(tile.Data, uncompressedTile);

				const u32 uncompressedByteCount = (u32)(uncompressedTile.size() * sizeof(u32));
				if(uncompressedByteCount < compressedByteCount)
				{
					compressedTile = (const u8*)uncompressedTile.data();
					compressedByteCount = uncompressedByteCount;
				}
			}

			compressedTiles[tileIndex].assign(compressedTile, compressedTile + compressedByteCount);
		});
	}

	FrameVector<Request*> finishedRequests;
	for(u32 tileIndex = 0; tileIndex < tileCount; ++tileIndex)
	{
		Request& request = *batch.Tiles[tileIndex].Request;
		if(request.HasFailed)
			continue;

		request.CompressedTiles.push_back(std::move(compressedTiles[tileIndex]));
		if(request.CompressedTiles.size() == request.TileCount)
			finishedRequests.push_back(&request);
	}

	ForEachInParallel((u32)finishedRequests.size(), [&finishedRequests](u32 requestIndex)
	{
		Request& request = *finishedRequests[requestIndex];

		// Not in frame memory, as the worker can switch to another task while this one waits for the copies
		Vector<u64> tileOffsets(request.TileCount);
		u64 tilesByteCount = 0;
		for(u32 tileIndex = 0; tileIndex < request.TileCount; ++tileIndex)
		{
			tileOffsets[tileIndex] = tilesByteCount;
			tilesByteCount += request.CompressedTiles[tileIndex].size();
		}

		// Only happens for data close to the maximum size that can't be compressed
		if(tileOffsets.back() > std::numeric_limits<u32>::max())
		{
			B3D_LOG(Error, LogResources, "Compressing with GDeflate failed. The compressed data is larger than 4 GiB.");
			request.Operation.CompleteOperation(nullptr);
			return;
		}

		const u64 tilesOffset = sizeof(GDeflateStreamHeader) + request.TileCount * sizeof(u32);
		const TShared<MemoryDataStream> stream = B3DMakeShared<MemoryDataStream>(tilesOffset + tilesByteCount);

		const GDeflateStreamHeader header(request.TileCount, request.Data.size());
		memcpy(stream->Data(), &header, sizeof(header));

		u32* const streamTileOffsets = (u32*)(stream->Data() + sizeof(header));
		ForEachInParallel(request.TileCount, [&request, &stream, &tileOffsets, streamTileOffsets, tilesOffset](u32 tileIndex)
		{
			// Entry 0 holds the size of the last tile instead, as the offset of the first tile is always zero
			streamTileOffsets[tileIndex] = tileIndex == 0 ? (u32)request.CompressedTiles.back().size() : (u32)tileOffsets[tileIndex];

			const Vector<u8>& tile = request.CompressedTiles[tileIndex];
			memcpy(stream->Data() + tilesOffset + tileOffsets[tileIndex], tile.data(), tile.size());
		});

		request.Operation.CompleteOperation(stream);
	});
}
