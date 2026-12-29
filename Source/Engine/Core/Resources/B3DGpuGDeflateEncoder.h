//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "Resources/B3DGDeflateEncoder.h"
#include "GpuBackend/B3DGpuQueries.h"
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
	 * requests in batches. A batch goes through these stages:
	 *  - BuildBatch(): takes the next tiles of the waiting requests.
	 *  - CopyBatchInput(): copies the tiles to memory that the GPU can read.
	 *  - SubmitBatch(): submits the compute passes. Runs on the render thread, which doesn't wait for the GPU.
	 *  - ReleaseSubmissionAndMeasureTime(): runs on the render thread, once the GPU is done. The measured time sets the size of later batches.
	 *  - StoreBatch(): adds the compressed tiles to their requests, and completes requests that have all of their tiles with a stream.
	 *
	 * Many requests at once compress much faster than one after another. The GPU work is split into short submissions, so that rendering can
	 * continue in between.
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

		/** Tile of a batch. */
		struct BatchTile
		{
			BatchTile(const TShared<Request>& request, TArrayView<const u8> data)
				: Request(request), Data(data)
			{ }

			TShared<GpuGDeflateEncoder::Request> Request;
			TArrayView<const u8> Data; /**< Uncompressed data. */
		};

		/** Tiles that are compressed together, with the staging buffers and timestamp queries of their GPU work. */
		struct Batch
		{
			Batch() = default;

			Vector<BatchTile> Tiles; /**< Empty if the batch isn't in use. */
			u64 FenceValue = 0; /**< Signalled when the GPU is done, or 0 if the batch wasn't submitted. */
			bool HasGpuOutput = false; /**< False if the submission did nothing, as there wasn't enough GPU memory. */

			// Kept for later batches, as creating large staging buffers takes longer than copying the tiles
			TShared<render::GpuBuffer> Input; /**< Data of every tile at multiples of the tile size, and then the offset and size of each as Vector2I. */
			TShared<render::GpuBuffer> Output; /**< Compressed tiles at multiples of the output stride, and then the number of words of each as u32. */
			u32 StagingTileCapacity = 0; /**< Number of tiles that fit in the staging buffers. */
			TShared<render::GpuQueryPool> TimestampQueryPool;
			TInlineArray<render::GpuQueryId, 16> TimestampQueryIds; /**< Written before the first compute pass and after every pass. */
		};

		/** Number of batches that are in flight at once. */
		static constexpr u32 kBatchesInFlight = 2;

		/** Maximum number of tiles in the first batches, compressed before any GPU time was measured. */
		static constexpr u32 kInitialBatchTileCount = 16;

		/** Compresses batches until the encoder is destroyed and no requests are left. */
		void RunBatches();

		/**
		 * Fills an unused batch with the next tiles of the waiting requests. If there are none and @p canWait is true, blocks until there are
		 * or the encoder is destroyed. Returns false if the batch is still unused.
		 */
		bool BuildBatch(Batch& batch, bool canWait);

		/** Copies the tiles of a batch to its staging buffer, and creates larger ones if needed. Returns false if that isn't possible, which is logged. */
		bool CopyBatchInput(Batch& batch);

		/** Submits the GPU work of a batch. If that isn't possible, logs an error and leaves the batch without a fence value or without output. Render thread only. */
		void SubmitBatch(Batch& batch);

		/** Waits until the GPU is done with a batch, and stores its output. The batch can then be used again. Does nothing for an unused batch. */
		void WaitAndStoreBatch(Batch& batch);

		/** Releases what the GPU work of a batch used, and updates the maximum size of batches from its GPU time. Render thread only. */
		void ReleaseSubmissionAndMeasureTime(Batch& batch);

		/** Returns true if the GPU device was lost, after which batches can't be compressed, and output memory can hold anything. */
		bool IsDeviceLost() const;

		/** Stores the output of a batch. If @p isValid is false, the requests with tiles in the batch fail instead. */
		void StoreBatch(const Batch& batch, bool isValid);

		/** Destroys the GPU objects, which are created again for the next batch. No batch can be in flight. */
		void DestroyGpuObjects();

		/** Makes later batches smaller, after there wasn't enough memory for one with @p tileCount tiles. Applies until the GPU objects are destroyed. */
		void LimitBatchSizeAfterFailure(u32 tileCount);

		Mutex mMutex;
		Signal mRequestAddedSignal;
		Deque<TShared<Request>> mRequests; /**< Requests with tiles that aren't part of a batch yet. Guarded by mMutex. */
		bool mIsStopping = false; /**< Guarded by mMutex. */

		// Used by the encoder's thread, and by the render thread while the encoder's thread waits for it
		Batch mBatches[kBatchesInFlight];
		u32 mMaximumBatchTileCount = kInitialBatchTileCount; /**< Follows from the GPU time of earlier batches. */
		u32 mBatchTileCountLimit; /**< Upper limit of mMaximumBatchTileCount. Lower than usual after there wasn't enough memory for a batch. */
		TShared<GpuWorkContext> mGpuContext; /**< Render thread only. */
		TShared<GpuTimelineFence> mFence;
		u64 mLastFenceValue = 0; /**< Fence value of the last submitted batch. */

		Thread mThread; /**< Runs RunBatches(). Declared last, as it uses the other members. */
	};

	/** @} */
} // namespace b3d
