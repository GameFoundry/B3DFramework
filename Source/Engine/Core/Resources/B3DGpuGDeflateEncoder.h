//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "Resources/B3DGDeflateEncoder.h"
#include "Math/B3DVector2.h"
#include "Threading/B3DSignal.h"
#include "Threading/B3DThread.h"

namespace b3d
{
	class GpuTimelineFence;
	class GpuWorkContext;

	/** @addtogroup Resources-Internal
	 *  @{
	 */

	/**
	 * Compresses GDeflate streams with compute shaders on the primary GPU device.
	 *
	 * A stream is made of tiles of up to 64 KiB that are compressed separately. A thread owned by the encoder compresses the tiles of all
	 * requests in batches, one at a time. A batch goes through these stages:
	 *  - BuildBatch(): waits for requests, and copies their next tiles.
	 *  - SubmitBatch(): uploads the tiles and submits the compute passes. Runs on the render thread, which doesn't wait for the GPU.
	 *  - ReadBatch(): gets the compressed tiles, once the GPU is done. Runs on the render thread.
	 *  - StoreBatch(): adds the tiles to their requests, and completes requests that have all of their tiles with a stream.
	 */
	class GpuGDeflateEncoder final : public IGDeflateEncoder
	{
	public:
		B3D_EXPORT GpuGDeflateEncoder();

		/** Blocks until all operations complete. Must not be called on the render thread. */
		B3D_EXPORT ~GpuGDeflateEncoder() override;

		u32 GetVersion() const override { return (u32)GDeflateEncoderVersion::Gpu1; }
		B3D_EXPORT TAsyncOp<TShared<MemoryDataStream>> CompressAsync(TArrayView<const u8> data) override;

	private:
		/** Data passed to CompressAsync(), and the tiles of its stream that are done. */
		struct Request
		{
			Request(TArrayView<const u8> data, u32 tileCount);

			TArrayView<const u8> Data;
			TAsyncOp<TShared<MemoryDataStream>> Operation;
			u32 TileCount;
			u32 BatchedTileCount = 0; /**< Number of tiles that are, or were, part of a batch. */
			Vector<Vector<u8>> CompressedTiles; /**< In the order of the stream. */
			bool HasFailed = false;
		};

		/** Tile of the current batch. */
		struct BatchTile
		{
			BatchTile(const TShared<Request>& request, TArrayView<const u8> data)
				: Request(request), Data(data)
			{ }

			TShared<GpuGDeflateEncoder::Request> Request;
			TArrayView<const u8> Data; /**< Uncompressed data. */
		};

		/** Maximum number of tiles in a batch. */
		static constexpr u32 kBatchTileCount = 16;

		/** Compresses batches until the encoder is destroyed and no requests are left. */
		void RunBatches();

		/** Blocks until there are requests, and fills the batch with their tiles. Returns false if the encoder is destroyed instead. */
		bool BuildBatch();

		/** Submits the GPU work of the batch. Returns false if that isn't possible, which is logged. */
		bool SubmitBatch();

		/** Reads the output of the batch, whose GPU work must be done. Returns false if it can't be read, which is logged. */
		bool ReadBatch();

		/** Stores the output of the batch. If @p isValid is false, the requests with tiles in the batch fail instead. */
		void StoreBatch(bool isValid);

		Mutex mMutex;
		Signal mRequestAddedSignal;
		Deque<TShared<Request>> mRequests; /**< Requests with tiles that aren't part of a batch yet. Guarded by mMutex. */
		bool mIsStopping = false; /**< Guarded by mMutex. */

		// Current batch. Used by one thread at a time
		Vector<BatchTile> mBatchTiles;
		Vector<u32> mBatchInput; /**< Data of every tile, at multiples of the tile size. */
		Vector<Vector2I> mBatchTileRanges; /**< Offset and size in mBatchInput of every tile, in bytes. */
		TShared<MemoryDataStream> mBatchOutput; /**< Compressed tiles, at multiples of the output stride. */
		TShared<MemoryDataStream> mBatchOutputWordCounts; /**< Size of every compressed tile. */
		Vector<u32> mUncompressedTile; /**< Temporary memory for tiles that didn't get smaller. */
		Vector<u32> mTileOffsets; /**< Temporary memory for the tile offsets of a stream. */

		// GPU objects. Used on the render thread, except for waiting on the fence
		TShared<GpuWorkContext> mGpuContext;
		TShared<render::GpuBuffer> mInputBuffer;
		TShared<render::GpuBuffer> mTilesBuffer;
		TShared<GpuTimelineFence> mFence;
		u64 mFenceValue = 0; /**< Signalled by the GPU work of the last submitted batch. */
		TAsyncOp<TShared<MemoryDataStream>> mReadOutputOperation;
		TAsyncOp<TShared<MemoryDataStream>> mReadOutputWordCountsOperation;

		Thread mThread; /**< Runs RunBatches(). Declared last, as it uses the other members. */
	};

	/** @} */
} // namespace b3d
