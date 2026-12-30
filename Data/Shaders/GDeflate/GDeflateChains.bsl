#include "$ENGINE$\GDeflate\GDeflateCommon.bslinc"

// For every position of a tile, finds the closest earlier position whose 4 bytes have the same hash. Followed repeatedly, these form
// a chain of candidates for a match. One group per tile.
//
// Inputs:
//   gInput              Uncompressed bytes of all tiles.
//   gTiles              For each tile, the offset of its first byte in gInput, a multiple of 4, and its size in bytes.
//
// Outputs:
//   gPreviousPositions  For each position of a tile, the previous position with the same hash + 1, or 0 if there is none. Two 16-bit values per
//                       word, see UnpackHalfWord().
shader GDeflateChains
{
	featureset = HighEnd;

	mixin GDeflateCommon;
	mixin GDeflateInput;

	code
	{
		#define THREAD_COUNT 64u
		#define NO_THREAD 0xFFFFFFFFu

		#define HASH_BIT_COUNT 13u
		#define HASH_COUNT 8192u
		#define HASH_WORD_COUNT (HASH_COUNT / 2u)
		#define INVALID_HASH 0xFFFFFFFFu

		// Hashes are grouped by their lowest 7 bits. Each group has a mask of the threads whose hash is in it.
		#define HASH_GROUP_COUNT 128u

		RWStructuredBuffer<uint> gPreviousPositions;

		groupshared uint gLastPositions[HASH_WORD_COUNT]; // Last position with each hash + 1, or 0 if there is none. Two 16-bit values per word
		groupshared uint gHashes[THREAD_COUNT]; // Hash of each thread's position
		groupshared uint gHashGroupThreads[HASH_GROUP_COUNT * 2u]; // Thread mask of each hash group
		groupshared uint gFoundPositions[THREAD_COUNT]; // Result of each thread, as in gPreviousPositions

		// Thread masks have one bit for each of the 64 threads: threads 0 to 31 in x, and 32 to 63 in y
		uint GetThreadBit(uint threadIndex)
		{
			return 1u << (threadIndex % 32u);
		}

		uint2 GetThreadsBefore(uint threadIndex)
		{
			const uint lowerBits = GetThreadBit(threadIndex) - 1u;
			return threadIndex < 32u ? uint2(lowerBits, 0u) : uint2(0xFFFFFFFFu, lowerBits);
		}

		uint2 GetThreadsAfter(uint threadIndex)
		{
			const uint threadBit = GetThreadBit(threadIndex);
			const uint lowerBits = threadBit - 1u;
			const uint higherBits = ~(threadBit | lowerBits);
			return threadIndex < 32u ? uint2(higherBits, 0xFFFFFFFFu) : uint2(0u, higherBits);
		}

		// Returns the last of the threads in a mask whose hash is the same as the provided one, or NO_THREAD
		uint FindLastThreadWithHash(uint2 threads, uint hash)
		{
			uint foundThread = NO_THREAD;
			while ((threads.x | threads.y) != 0u)
			{
				uint lastThread;
				if (threads.y != 0u)
				{
					const uint highestBit = firstbithigh(threads.y);
					threads.y ^= 1u << highestBit; // Remove the thread from the mask
					lastThread = 32u + highestBit;
				}
				else
				{
					const uint highestBit = firstbithigh(threads.x);
					threads.x ^= 1u << highestBit;
					lastThread = highestBit;
				}

				if (gHashes[lastThread] == hash)
				{
					foundThread = lastThread;
					break;
				}
			}

			return foundThread;
		}

		// Writes what all threads found for the 64 positions starting at @p firstPosition. Even threads write a word, with the result of the next
		// thread in its upper half.
		void StoreFoundPositions(uint threadIndex, uint firstPosition)
		{
			if (threadIndex % 2u == 0u)
				gPreviousPositions[(firstPosition + threadIndex) / 2u] = PackHalfWords(gFoundPositions[threadIndex], gFoundPositions[threadIndex + 1u]);
		}

		[numthreads(64, 1, 1)]
		void csmain(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
		{
			const uint threadIndex = groupThreadId.x;
			const uint tileAddress = gTiles[groupId.x].x;
			const uint tileSize = gTiles[groupId.x].y;
			const uint firstTilePosition = groupId.x * TILE_SIZE;

			for (uint wordIndex = threadIndex; wordIndex < HASH_WORD_COUNT; wordIndex += THREAD_COUNT)
				gLastPositions[wordIndex] = 0u;

			for (uint maskIndex = threadIndex; maskIndex < HASH_GROUP_COUNT * 2u; maskIndex += THREAD_COUNT)
				gHashGroupThreads[maskIndex] = 0u;

			GroupMemoryBarrierWithGroupSync();

			const uint threadBit = GetThreadBit(threadIndex);
			const uint threadBitWord = threadIndex / 32u; // Word of a mask that has the bit
			const uint2 threadsBefore = GetThreadsBefore(threadIndex);
			const uint2 threadsAfter = GetThreadsAfter(threadIndex);

			// Processes 64 positions at a time, one per thread
			uint nextDword = LoadInputDword(tileAddress + threadIndex);
			for (uint batchPosition = 0u; batchPosition < tileSize; batchPosition += THREAD_COUNT)
			{
				const uint position = batchPosition + threadIndex;
				const bool isValid = position + 4u <= tileSize;

				// Share the hash with the other threads
				uint hash = INVALID_HASH;
				uint hashGroupMask = 0u; // Index of the first word of the mask
				if (isValid)
				{
					// The highest bits of the product depend on all 4 bytes, so use those
					hash = (nextDword * 2654435761u) >> (32u - HASH_BIT_COUNT);
					hashGroupMask = (hash % HASH_GROUP_COUNT) * 2u;
					InterlockedOr(gHashGroupThreads[hashGroupMask + threadBitWord], threadBit);
				}

				gHashes[threadIndex] = hash;
				nextDword = LoadInputDword(tileAddress + position + THREAD_COUNT); // Read ahead, so the next iteration doesn't wait for memory

				if (batchPosition != 0u)
					StoreFoundPositions(threadIndex, firstTilePosition + batchPosition - THREAD_COUNT);

				GroupMemoryBarrierWithGroupSync();

				uint foundPosition = 0u;
				uint lastPositionChange = 0u;
				if (isValid)
				{
					const uint lastPosition = UnpackHalfWord(gLastPositions[hash / 2u], hash);
					const uint2 hashGroupThreads = uint2(gHashGroupThreads[hashGroupMask], gHashGroupThreads[hashGroupMask + 1u]);

					// A thread before this one with the same hash is closer than any position of an earlier batch
					const uint closestThread = FindLastThreadWithHash(hashGroupThreads & threadsBefore, hash);
					foundPosition = closestThread != NO_THREAD ? batchPosition + closestThread + 1u : lastPosition;

					// If several threads have the same hash, only the last one updates gLastPositions. Its half of the word is replaced with an XOR, as
					// another thread may replace the other half at the same time: old ^ (old ^ new) = new, and XOR with 0 changes nothing.
					const bool isLastWithHash = FindLastThreadWithHash(hashGroupThreads & threadsAfter, hash) == NO_THREAD;
					if (isLastWithHash)
						lastPositionChange = (lastPosition ^ (position + 1u)) << GetHalfWordShift(hash);
				}

				GroupMemoryBarrierWithGroupSync();

				if (isValid)
				{
					if (lastPositionChange != 0u)
						InterlockedXor(gLastPositions[hash / 2u], lastPositionChange);

					gHashGroupThreads[hashGroupMask + threadBitWord] = 0u;
				}

				gFoundPositions[threadIndex] = foundPosition;
				GroupMemoryBarrierWithGroupSync();
			}

			const uint lastBatchPosition = ((tileSize - 1u) / THREAD_COUNT) * THREAD_COUNT;
			StoreFoundPositions(threadIndex, firstTilePosition + lastBatchPosition);
		}
	};
};
