//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DUtilityPrerequisites.h"
#include "Allocators/B3DFrameAllocator.h"
#include "Debug/B3DDebug.h"
#include "Error/B3DCrashHandler.h"
#include "Utility/B3DConfigVariable.h"

using namespace b3d;

#if B3D_DEBUG && B3D_BUILD_TYPE_DEVELOPMENT
namespace b3d
{
	TConfigVariable<u32> gDebugFrameAllocatorCheckFrequency("debug.FrameAllocatorCheckFrequency",
		"Every frame allocator checks all of its memory for corruption each time it makes this many allocations. Use this to find out when memory "
		"gets corrupted, as it's otherwise only checked when it's released. Low values are slow. 0 disables these checks. Only available in "
		"development builds with debug checks.", 0);
} // namespace b3d
#endif

u8* FrameAllocator::MemoryBlock::Alloc(u32 allocationSize)
{
	u8* freePointer = &Data[FreePointer];
	FreePointer += allocationSize;

	return freePointer;
}

void FrameAllocator::MemoryBlock::Clear()
{
	FreePointer = 0;
}

FrameAllocator::FrameAllocator(u32 blockSize, bool requiresFrame)
	: mBlockSize(blockSize), mFreeBlock(nullptr), mNextBlockIndex(0), mTotalAllocatedBytes(0), mLastFrame(nullptr)
	, mCurrentFrameDepth(0)
{
#if B3D_DEBUG
	mOwnerThread = ThreadId();
	mRequiresFrame = requiresFrame;
#endif
}

FrameAllocator::~FrameAllocator()
{
	for(auto& block : mBlocks)
		DeallocateBlock(block);
}

#if B3D_DEBUG
void FrameAllocator::WriteDebugHeader(u8* data, u32 totalSize, u32 frameDepth, u32 userSize)
{
	// The allocation can start at any byte, so the header and guards need not be aligned for u32.
	const u32 header[] = { kGuardPattern, totalSize, frameDepth, userSize };
	std::memcpy(data, header, sizeof(header));
}

void FrameAllocator::ReadDebugHeader(const u8* data, u32& outTotalSize, u32& outDepth, u32& outUserSize) const
{
	u32 fields[3];
	std::memcpy(fields, data + kGuardSize, sizeof(fields));

	outTotalSize = fields[0];
	outDepth = fields[1];
	outUserSize = fields[2];
}

bool FrameAllocator::ValidateAllocation(const u8* data, u32 totalSize, u32 userSize) const
{
	u32 preGuard;
	std::memcpy(&preGuard, data, kGuardSize);
	if(preGuard != kGuardPattern)
		return false;

	u32 postGuard;
	std::memcpy(&postGuard, data + kDebugHeaderSize + userSize, kGuardSize);
	return postGuard == kGuardPattern;
}
#endif

u8* FrameAllocator::Allocate(size_t allocationSize)
{
	return AllocateAligned(allocationSize, 1);
}

u8* FrameAllocator::AllocateAligned(size_t allocationSize, size_t alignment)
{
	if(alignment == 0 || (alignment & (alignment - 1)) != 0)
		return nullptr;

#if B3D_DEBUG
	B3D_ASSERT(mOwnerThread == ThreadId() && "FrameAllocator accessed from different thread than owner");
	B3D_ENSURE_ONCE_LOG(!mRequiresFrame || mCurrentFrameDepth > 0, "Allocating from a frame allocator without an open frame. The memory will never be released. Use FrameAllocatorScope to open a frame. Allocated at:\n{0}", CrashHandler::GetStackTrace());

	constexpr size_t kOverhead = kDebugHeaderSize + kDebugTrailerSize;
#else
	constexpr size_t kOverhead = 0;
#endif

	// Check the remaining capacity before adding padding so even a SIZE_MAX request cannot wrap.
	constexpr size_t kMaxSize = std::numeric_limits<u32>::max() - kOverhead;
	const size_t maxPadding = alignment - 1;
	if(allocationSize > kMaxSize || maxPadding > kMaxSize - allocationSize)
		return nullptr;

	const size_t requiredSize = allocationSize + kOverhead;

	// The block itself only guarantees 16-byte alignment. Align the actual user address, including on a fresh block.
	const auto fnGetPadding = [alignment](const MemoryBlock& block)
	{
		uintptr_t address = reinterpret_cast<uintptr_t>(block.Data + block.FreePointer);
#if B3D_DEBUG
		address += kDebugHeaderSize;
#endif
		const size_t misalignment = address & (alignment - 1);
		return misalignment == 0 ? 0u : alignment - misalignment;
	};

	size_t alignmentOffset = mFreeBlock ? fnGetPadding(*mFreeBlock) : 0;
	if(!mFreeBlock || requiredSize + alignmentOffset > mFreeBlock->Size - mFreeBlock->FreePointer)
	{
		AllocateBlock((u32)(requiredSize + maxPadding));
		alignmentOffset = fnGetPadding(*mFreeBlock);
	}

	const u32 totalSize = (u32)(requiredSize + alignmentOffset);
	u8* data = mFreeBlock->Alloc(totalSize);

#if B3D_DEBUG
	mTotalAllocatedBytes.fetch_add(totalSize, std::memory_order_relaxed);

	// CheckMemory skips zero padding. The first byte of every header is part of the nonzero guard pattern.
	if(alignmentOffset > 0)
		std::memset(data, 0, alignmentOffset);

	WriteDebugHeader(data + alignmentOffset, totalSize, mCurrentFrameDepth, (u32)allocationSize);

	// Calculate user data pointer
	u8* userData = data + alignmentOffset + kDebugHeaderSize;

	// Fill user memory with uninitialized pattern
	std::memset(userData, kUninitPattern, allocationSize);

	// Write post-guard after user data
	std::memcpy(userData + allocationSize, &kGuardPattern, kGuardSize);

#if B3D_BUILD_TYPE_DEVELOPMENT
	mAllocationCount++;

	const u32 checkFrequency = gDebugFrameAllocatorCheckFrequency;
	if(checkFrequency > 0 && (mAllocationCount % checkFrequency) == 0)
		B3D_ASSERT(CheckMemory() && "Memory corruption detected: guard bytes overwritten");
#endif

	// Return pointer past both alignment offset and debug header
	return userData;
#else
	return data + alignmentOffset;
#endif
}

void FrameAllocator::Free(u8* data)
{
	// Note: Deallocation doesn't actually free memory - all memory is bulk-freed in Clear()
	// This method only updates debug tracking and validates cross-frame allocation/deallocation

#if B3D_DEBUG
	if(data)
	{
		// Step back to the start of the allocation (before debug header)
		data -= kDebugHeaderSize;

		// Read debug header to get size, frame depth, and user size
		u32 totalSize;
		u32 allocationDepth;
		u32 userSize;
		ReadDebugHeader(data, totalSize, allocationDepth, userSize);

		// Validate guards before freeing
		if(!ValidateAllocation(data, totalSize, userSize))
		{
			B3D_ASSERT(false && "Memory corruption detected on Free(): guard bytes overwritten");
		}

		// Validate that memory is being freed at the same frame depth it was allocated
		B3D_ASSERT(allocationDepth == mCurrentFrameDepth &&
			"Memory allocated at one frame depth is being freed at a different depth. "
			"This violates the frame allocator contract.");

		// Fill user memory with freed pattern to detect use-after-free
		u8* userData = data + kDebugHeaderSize;
		std::memset(userData, kFreedPattern, userSize);

		// Update total allocation tracking
		mTotalAllocatedBytes.fetch_sub(totalSize, std::memory_order_relaxed);
	}
#endif
}

void FrameAllocator::MarkFrame()
{
#if B3D_DEBUG
	// Validate thread ownership
	B3D_ASSERT(mOwnerThread == ThreadId() && "FrameAllocator accessed from different thread than owner");
#endif

	// The marker itself belongs to the new frame
	mCurrentFrameDepth++;

	// Store the previous marker without padding so Clear() rewinds to the exact byte where the frame began.
	u8* framePointer = Allocate(sizeof(mLastFrame));
	std::memcpy(framePointer, &mLastFrame, sizeof(mLastFrame));
	mLastFrame = framePointer;
}

void FrameAllocator::Clear()
{
#if B3D_DEBUG
	// Validate thread ownership
	B3D_ASSERT(mOwnerThread == ThreadId() && "FrameAllocator accessed from different thread than owner");
#endif

	// Check if we have a frame marker
	// If mLastFrame is not null, we're doing a frame-scoped clear (pop to last MarkFrame)
	// If mLastFrame is null, we're doing a full clear (deallocate everything)

	if(mLastFrame != nullptr)
	{
		// Frame marker exists - perform frame-scoped clear

		B3D_ASSERT(mBlocks.size() > 0 && mNextBlockIndex > 0);

		// Save the frame pointer and follow linked list BEFORE calling Free,
		// because Free fills memory with 0xDD pattern in debug builds
		u8* framePointer = (u8*)mLastFrame;
		void* previousFrame;
		std::memcpy(&previousFrame, framePointer, sizeof(previousFrame));

		// Free the frame marker allocation (this will fill memory with freed pattern)
		Free((u8*)mLastFrame);

		// The marker belongs to the frame being closed, and Free() asserts that the depth matches, so leave the frame only after freeing it
		mCurrentFrameDepth--;

		// Update to previous frame marker
		mLastFrame = previousFrame;

#if B3D_DEBUG
		// In debug builds, step back past the debug header to get to the actual allocation start
		framePointer -= kDebugHeaderSize;
#endif

		// Find which block contains the frame marker and rewind allocations
		// Walk backwards through blocks to find the one containing our frame marker

		u32 startBlockIndex = mNextBlockIndex - 1;
		u32 numberOfFreedBlocks = 0;

		for(i32 blockIndex = startBlockIndex; blockIndex >= 0; blockIndex--)
		{
			MemoryBlock* currentBlock = mBlocks[blockIndex];
			u8* blockEnd = currentBlock->Data + currentBlock->Size;

			// Check if frame marker is within this block's memory range
			if(framePointer >= currentBlock->Data && framePointer < blockEnd)
			{
				// Found the block containing the frame marker
				B3D_ASSERT(CheckBlock(*currentBlock, framePointer) && "Memory corruption detected on Clear(): guard bytes overwritten");

				// Calculate how much memory to free from this block
				u8* dataEnd = currentBlock->Data + currentBlock->FreePointer;
				u32 sizeInBlock = (u32)(dataEnd - framePointer);
				B3D_ASSERT(sizeInBlock <= currentBlock->FreePointer);

				// Rewind the block's free pointer to the frame marker position
				currentBlock->FreePointer -= sizeInBlock;

				if(currentBlock->FreePointer == 0)
				{
					numberOfFreedBlocks++;

					// If we're freeing more than one block, reset the block counter
					if(numberOfFreedBlocks > 1)
						mNextBlockIndex = (u32)blockIndex;
				}

				break;
			}
			else
			{
				// Frame marker is not in this block - this entire block was allocated after the marker
				B3D_ASSERT(CheckBlock(*currentBlock, currentBlock->Data) && "Memory corruption detected on Clear(): guard bytes overwritten");

				// Mark it as completely freed
				currentBlock->FreePointer = 0;
				mNextBlockIndex = (u32)blockIndex;
				numberOfFreedBlocks++;
			}
		}

		// Optionally merge freed blocks to reduce fragmentation
		// If we freed multiple blocks, merge them into one large block

		if(numberOfFreedBlocks > 1)
		{
			// Calculate total size of all freed blocks
			u32 totalBytes = 0;
			for(u32 blockIndex = 0; blockIndex < numberOfFreedBlocks; blockIndex++)
			{
				MemoryBlock* currentBlock = mBlocks[mNextBlockIndex];
				totalBytes += currentBlock->Size;

				// Deallocate the block
				DeallocateBlock(currentBlock);
				mBlocks.erase(mBlocks.begin() + mNextBlockIndex);
			}

			// Allocate a single new block with the combined size
			u32 oldNextBlockIndex = mNextBlockIndex;
			AllocateBlock(totalBytes);

			// Point to the first non-full block, or the block we just allocated if none available
			if(oldNextBlockIndex > 0)
				mFreeBlock = mBlocks[oldNextBlockIndex - 1];
		}
		else
		{
			// Only one block was affected, just point to it as the free block
			mFreeBlock = mBlocks[mNextBlockIndex - 1];
		}
	}
	else
	{
		// No frame marker - full clear with debug validation

#if B3D_DEBUG
		// In debug builds, validate that all allocated memory was explicitly freed
		if(mTotalAllocatedBytes.load(std::memory_order_relaxed) > 0)
		{
			B3D_ASSERT(false &&
				"Not all frame allocated bytes were properly released. "
				"This indicates a memory leak - memory was allocated but not freed before Clear().");
		}

		B3D_ASSERT(CheckMemory() && "Memory corruption detected on Clear(): guard bytes overwritten");
#endif

		// Merge all blocks into one large block to reduce fragmentation

		if(mBlocks.size() > 1)
		{
			// Calculate total size of all blocks
			u32 totalBytes = 0;
			for(auto& block : mBlocks)
			{
				totalBytes += block->Size;
				DeallocateBlock(block);
			}

			// Clear the block list and reset counters
			mBlocks.clear();
			mNextBlockIndex = 0;

			// Allocate a single merged block
			AllocateBlock(totalBytes);
		}
		else if(mBlocks.size() > 0)
		{
			// Only one block exists - just reset its free pointer
			mBlocks[0]->FreePointer = 0;
		}
	}
}

FrameAllocator::MemoryBlock* FrameAllocator::AllocateBlock(u32 wantedSize)
{
	// Determine the size of the block to allocate
	// Use the default block size unless the wanted size is larger
	u32 blockSize = mBlockSize;
	if(wantedSize > blockSize)
		blockSize = wantedSize;

	// Try to reuse an existing block from the pool
	MemoryBlock* newBlock = nullptr;
	while(mNextBlockIndex < mBlocks.size())
	{
		MemoryBlock* currentBlock = mBlocks[mNextBlockIndex];

		if(blockSize <= currentBlock->Size)
		{
			// Found a suitable block to reuse
			newBlock = currentBlock;
			mNextBlockIndex++;
			break;
		}
		else
		{
			// Found an empty block that's too small - delete it
			DeallocateBlock(currentBlock);
			mBlocks.erase(mBlocks.begin() + mNextBlockIndex);
		}
	}

	// If no suitable block was found, allocate a new one
	if(newBlock == nullptr)
	{
		// Calculate alignment offset for the MemoryBlock object itself
		// We want the data buffer to be 16-byte aligned, so we need to account for
		// the MemoryBlock header size when calculating the offset
		u32 alignmentOffset = kBlockAlignment - (sizeof(MemoryBlock) & (kBlockAlignment - 1));

		// Allocate memory for both the MemoryBlock object and the data buffer
		u8* data = (u8*)reinterpret_cast<u8*>(B3DAllocateAligned16(blockSize + sizeof(MemoryBlock) + alignmentOffset));

		// Construct MemoryBlock object at the start using placement new
		newBlock = new(data) MemoryBlock(blockSize);

		// Data buffer starts after the MemoryBlock object and alignment offset
		data += sizeof(MemoryBlock) + alignmentOffset;
		newBlock->Data = data;

		// Add the new block to our pool
		mBlocks.push_back(newBlock);
		mNextBlockIndex++;
	}

	// Set this as the current free block
	// Note: Any remaining space in the previous free block is lost until the next Clear()
	mFreeBlock = newBlock;

	return newBlock;
}

void FrameAllocator::DeallocateBlock(MemoryBlock* block)
{
	block->~MemoryBlock();
	B3DFreeAligned16(block);
}

#if B3D_DEBUG
bool FrameAllocator::CheckMemory() const
{
	B3D_ASSERT(mOwnerThread == ThreadId() && "FrameAllocator accessed from different thread than owner");

	for(u32 blockIndex = 0; blockIndex < mNextBlockIndex; ++blockIndex)
	{
		const MemoryBlock& block = *mBlocks[blockIndex];
		if(!CheckBlock(block, block.Data))
			return false;
	}

	return true;
}

bool FrameAllocator::CheckBlock(const MemoryBlock& block, const u8* start) const
{
	const u8* current = start;
	const u8* const end = block.Data + block.FreePointer;
	while(current < end)
	{
		// Aligned allocations keep their header next to the user data. Their total size includes the leading padding.
		const u8* header = current;
		while(header < end && *header == 0)
			header++;

		constexpr u32 kOverhead = kDebugHeaderSize + kDebugTrailerSize;
		if(end - header < kOverhead)
			return false;

		u32 totalSize;
		u32 frameDepth;
		u32 userSize;
		ReadDebugHeader(header, totalSize, frameDepth, userSize);

		// A damaged size must never stall the walk or let it read outside the block.
		if(userSize > end - header - kOverhead || totalSize != (header - current) + kOverhead + userSize)
			return false;

		if(!ValidateAllocation(header, totalSize, userSize))
			return false;

		current += totalSize;
	}

	return true;
}
#endif

namespace b3d
{
B3D_THREADLOCAL TUnique<FrameAllocator>* gFiberFrameAllocator = nullptr;

B3D_EXPORT FrameAllocator& GetFrameAllocator()
{
	if(gFiberFrameAllocator)
	{
		constexpr u32 kFiberBlockSize = 4 * 1024;
		if(!*gFiberFrameAllocator)
			*gFiberFrameAllocator = B3DMakeUnique<FrameAllocator>(kFiberBlockSize, true);

		return **gFiberFrameAllocator;
	}
	else
	{
		// Keep the thread allocator available through thread-local destruction.
		static B3D_THREADLOCAL FrameAllocator* threadFrameAllocator = nullptr;
		if(!threadFrameAllocator)
			threadFrameAllocator = B3DNew<FrameAllocator>(FrameAllocator::kDefaultBlockSize, true);

		return *threadFrameAllocator;
	}
}

B3D_EXPORT u8* B3DFrameAllocate(size_t byteCount)
{
	return GetFrameAllocator().Allocate(byteCount);
}

B3D_EXPORT u8* B3DFrameAllocateAligned(size_t byteCount, size_t alignment)
{
	return GetFrameAllocator().AllocateAligned(byteCount, alignment);
}

B3D_EXPORT void B3DFrameFree(void* data)
{
	GetFrameAllocator().Free((u8*)data);
}

B3D_EXPORT void B3DFrameFreeAligned(void* data)
{
	GetFrameAllocator().Free((u8*)data);
}

B3D_EXPORT void B3DMarkAllocatorFrame()
{
	GetFrameAllocator().MarkFrame();
}

B3D_EXPORT void B3DClearAllocatorFrame()
{
	GetFrameAllocator().Clear();
}

#if B3D_DEBUG
B3D_EXPORT bool B3DFrameCheckMemory()
{
	return GetFrameAllocator().CheckMemory();
}
#endif
} // namespace b3d
