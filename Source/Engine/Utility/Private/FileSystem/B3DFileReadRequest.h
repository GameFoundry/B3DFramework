//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "FileSystem/B3DDataStream.h"
#include "Utility/B3DBitwise.h"
#include "Utility/B3DNonCopyable.h"

namespace b3d
{
	/** @addtogroup Platform-Utility-Internal
	 *  @{
	 */

	/**
	 * Splits a single file read into chunks that satisfy the platform's transfer size and alignment requirements.
	 * The file stream issues the actual I/O, either synchronously or asynchronously.
	 *
	 * Call PrepareChunk() before each read. If it fails, abort the request. Otherwise, read GetChunkSize() bytes
	 * at GetChunkOffset() into GetChunkBuffer() and pass the actual number of bytes transferred to CompleteChunk().
	 * Repeat while it returns true. GetBytesRead() counts only bytes within the requested range, even when an
	 * unbuffered read covers whole sectors that extend beyond that range.
	 *
	 * Buffered reads and aligned unbuffered reads go directly into the supplied destination. If a chunk requires
	 * an aligned temporary buffer, CompleteChunk() copies only the requested bytes into the destination.
	 * If no destination is supplied, the request allocates the result buffer with room for any surrounding sector
	 * data. TakeResult() transfers ownership to a memory stream that exposes only the requested portion of the data.
	 */
	class FileReadRequest : INonCopyable
	{
	public:
		static constexpr size_t kMaxScratchSize = 4 * 1024 * 1024;

		/** Checks a supplied destination against the number of bytes available up to EOF. */
		static bool CanReadInto(const DataRange& destination, size_t byteCount)
		{
			const size_t stride = std::max<size_t>(1, destination.ExplicitStrideInBytes);
			return byteCount == 0 || (destination.Data && destination.ElementCount >= 1 + (byteCount - 1) / stride);
		}

		FileReadRequest(u64 offset, size_t byteCount, void* destination, size_t sectorSize, size_t bufferAlignment)
			: mTotalByteCount(byteCount), mBaseOffset(offset), mBuffer(static_cast<u8*>(destination)), mSectorSize(sectorSize), mBufferAlignment(bufferAlignment)
		{
			if(mBuffer == nullptr && mTotalByteCount != 0)
			{
				if(IsBuffered())
				{
					mAllocation = B3DAllocate(mTotalByteCount);
					mBuffer = static_cast<u8*>(mAllocation);
				}
				else
				{
					// An owned result can include the surrounding sectors. Only the requested slice is exposed.
					const size_t prefix = mBaseOffset & (mSectorSize - 1);
					const size_t allocationSize = Bitwise::AlignUp(prefix + mTotalByteCount, mSectorSize);

					mAllocation = B3DAllocateAligned(allocationSize, std::max(mSectorSize, mBufferAlignment));
					if(mAllocation)
						mBuffer = static_cast<u8*>(mAllocation) + prefix;
				}
			}
		}

		~FileReadRequest()
		{
			if(mScratch)
				B3DFreeAligned(mScratch);

			if(mAllocation)
			{
				if(IsBuffered())
					B3DFree(mAllocation);
				else
					B3DFreeAligned(mAllocation);
			}
		}

		/** Selects the destination and file range for the next read. The transfer limit must satisfy both alignments. */
		bool PrepareChunk(u32 maxTransferSize)
		{
			if(!mBuffer)
				return false;

			const u64 offset = mBaseOffset + mBytesRead;
			const size_t remaining = mTotalByteCount - mBytesRead;
			u8* destination = mBuffer + mBytesRead;

			mPrefix = offset & (mSectorSize - 1);
			mChunkOffset = offset - mPrefix;

			// Buffered reads, no need to align to sector size
			if(IsBuffered())
			{
				mChunkBuffer = destination;
				mChunkSize = (u32)std::min<size_t>(remaining, maxTransferSize);
			}
			// Unbuffered reads into our internal allocation buffer, which is always aligned to at least the sector size
			else if(mAllocation && ((uintptr_t)(destination - mPrefix) & (mBufferAlignment - 1)) == 0)
			{
				mChunkBuffer = destination - mPrefix;
				mChunkSize = (u32)std::min<size_t>(Bitwise::AlignUp(mPrefix + remaining, mSectorSize), maxTransferSize);
			}
			// Unbuffered reads into an external allocation buffer that is aligned
			else if(mPrefix == 0 && ((uintptr_t)destination & (mBufferAlignment - 1)) == 0 && remaining >= mSectorSize)
			{
				// Read whole sectors directly. A partial final sector must never overwrite the end of the destination.
				mChunkBuffer = destination;
				mChunkSize = (u32)(std::min<size_t>(remaining, maxTransferSize) & ~(mSectorSize - 1));
			}
			// Unbuffered reads into a misaligned external buffer needs a scratch buffer to hold the aligned sectors
			else
			{
				// Reuse a bounded buffer even when the entire destination is misaligned.
				mChunkSize = (u32)std::min(Bitwise::AlignUp(mPrefix + remaining, mSectorSize), std::min<size_t>(maxTransferSize, kMaxScratchSize));
				if(!mScratch)
					mScratch = static_cast<u8*>(B3DAllocateAligned(mChunkSize, std::max(mSectorSize, mBufferAlignment)));

				mChunkBuffer = mScratch;
			}

			return mChunkBuffer != nullptr;
		}

		/** Counts only bytes within the requested range. Returns true if another chunk is needed. */
		bool CompleteChunk(size_t bytesTransferred)
		{
			if(bytesTransferred <= mPrefix)
				return false;

			const size_t byteCount = std::min(bytesTransferred - mPrefix, mTotalByteCount - mBytesRead);
			if(mChunkBuffer == mScratch)
				memcpy(mBuffer + mBytesRead, mScratch + mPrefix, byteCount);

			mBytesRead += byteCount;
			return mBytesRead < mTotalByteCount;
		}

		/** Transfers ownership of the allocation, if any, to the result stream. */
		TShared<MemoryDataStream> TakeResult()
		{
			if(!mAllocation)
				return B3DMakeShared<MemoryDataStream>(mBuffer, mBytesRead);

			void* allocation = std::exchange(mAllocation, nullptr);
			if(IsBuffered())
				return B3DMakeShared<MemoryDataStream>(mBuffer, mBytesRead, true);
			else
				return B3DMakeShared<MemoryDataStream>(mBuffer, mBytesRead, [allocation](void*) { B3DFreeAligned(allocation); });
		}

		/** Number of bytes requested, excluding any padding required for alignment. */
		size_t GetTotalByteCount() const { return mTotalByteCount; }

		/** Number of requested bytes available in the destination after the last completed chunk. */
		size_t GetBytesRead() const { return mBytesRead; }

		/** File offset of the prepared chunk, which may precede the requested range. */
		u64 GetChunkOffset() const { return mChunkOffset; }

		/** Writable destination for the prepared chunk. It remains valid until CompleteChunk() is called. */
		u8* GetChunkBuffer() const { return mChunkBuffer; }

		/** Number of bytes to transfer for the prepared chunk, including any alignment padding. */
		u32 GetChunkSize() const { return mChunkSize; }

	private:
		/** Buffered reads have no file or memory alignment requirements. */
		bool IsBuffered() const { return mSectorSize == 1 && mBufferAlignment == 1; }

		const size_t mTotalByteCount;
		size_t mBytesRead = 0;

		u64 mChunkOffset = 0;
		u8* mChunkBuffer = nullptr;
		u32 mChunkSize = 0;

		const u64 mBaseOffset;
		u8* mBuffer;
		const size_t mSectorSize;
		const size_t mBufferAlignment;
		void* mAllocation = nullptr;
		u8* mScratch = nullptr;
		size_t mPrefix = 0;
	};

	/** @} */
} // namespace b3d
