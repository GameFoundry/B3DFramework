#include "$ENGINE$\GDeflate\GDeflateCommon.bslinc"

// Decides for every position whether to use its match or its literal, so that the segment takes the fewest bits. One group per tile, and
// one thread per segment.
//
// Inputs:
//   gInput    Uncompressed bytes of all tiles. Not used in the final pass.
//   gTiles    For each tile, the offset of its first byte in gInput, a multiple of 4, and its size in bytes.
//   gMatches  Longest match and byte of every position, see GDeflateMatches.
//   gCodes    Only in the final pass: codes that the first pass built, at CODES_SYMBOLS.
//
// Outputs:
//   gOutput   For each position of a tile, one bit that is set if its match is used, see GetDecisionsIndex().
shader GDeflateCost
{
	featureset = HighEnd;

	mixin GDeflateCommon;
	mixin GDeflateInput;

	variations
	{
		FINAL_PASS = { 0, 1 };
	};

	code
	{
		#define THREAD_COUNT 64u

		StructuredBuffer<uint> gMatches;
		#if FINAL_PASS
			StructuredBuffer<uint> gCodes;
		#endif
		RWStructuredBuffer<uint> gOutput;

		// Costs are in quarters of a bit, and include the extra bits of a symbol
		#define COST_PER_BIT 4u
		#define FIRST_LENGTH_COST 256u
		#define FIRST_DISTANCE_COST 288u
		#define COST_COUNT 320u

		// Number of slots that have a symbol. There is space for 32 costs.
		#define LENGTH_SLOT_COUNT 29u

		// Costs of symbols without a code, in bits. They may still get one in the final pass.
		#define UNUSED_LENGTH_CODE_BITS 13u
		#define UNUSED_DISTANCE_CODE_BITS 10u

		// Costs that the first pass assumes, in bits
		#define MINIMUM_LITERAL_BITS 2u
		#define MAXIMUM_LITERAL_BITS 13u
		#define ESTIMATED_LENGTH_CODE_BITS 6u
		#define ESTIMATED_DISTANCE_CODE_BITS 4u

		groupshared uint gCosts[COST_COUNT]; // Literals, length slots, then distance slots

		// Ring buffers with the cost from a position to the end of its segment, for the last 64 positions of every segment. That is as far as a match
		// reaches. Two 16-bit values per word, and the words of the segments are interleaved.
		#define REMAINING_COST_COUNT (MAXIMUM_MATCH_LENGTH + 1u)
		groupshared uint gRemainingCosts[SEGMENT_COUNT * REMAINING_COST_COUNT / 2u];

		uint GetRemainingCostIndex(uint segment, uint position)
		{
			const uint ringPosition = position % REMAINING_COST_COUNT;
			const uint rowStart = (ringPosition / 2u) * SEGMENT_COUNT;

			return rowStart + segment;
		}

		uint LoadRemainingCost(uint segment, uint position)
		{
			return UnpackHalfWord(gRemainingCosts[GetRemainingCostIndex(segment, position)], position);
		}

		// Same as ExtraBitCount of GetLengthSlot(), but for a slot
		uint GetLengthExtraBitCount(uint slot)
		{
			return slot < 8u ? 0u : slot / 4u - 1u;
		}

		// Same as ExtraBitCount of GetDistanceSlot(), but for a slot
		uint GetDistanceExtraBitCount(uint slot)
		{
			return slot < 4u ? 0u : slot / 2u - 1u;
		}

		#if FINAL_PASS
			// Returns the number of bits in a symbol's code, or @p unusedBitCount if it has none
			uint LoadCodeBitCount(uint codesOffset, uint symbol, uint unusedBitCount)
			{
				const uint codeLength = GetCodeLength(gCodes[codesOffset + CODES_SYMBOLS + symbol]);
				return codeLength != 0u ? codeLength : unusedBitCount;
			}
		#else
			// Returns the cost of a byte that occurs @p count times in the tile. The ideal cost is log2(TILE_SIZE / count) bits, or 16 - log2(count).
			uint EstimateLiteralCost(uint count)
			{
				// The highest set bit is the whole part of the logarithm, and the 2 bits after it approximate the fraction, in quarters. For example,
				// 6144 = 0b1100000000000 has bit 12 set, followed by 0b10, which gives 12 and 2 quarters.
				const uint wholePart = firstbithigh(count);
				const uint countFromWholePart = wholePart >= 2u ? count >> (wholePart - 2u) : count << (2u - wholePart);
				const uint quarters = countFromWholePart % 4u;

				const uint cost = (16u - wholePart) * COST_PER_BIT - quarters;
				return clamp(cost, MINIMUM_LITERAL_BITS * COST_PER_BIT, MAXIMUM_LITERAL_BITS * COST_PER_BIT);
			}
		#endif

		[numthreads(64, 1, 1)]
		void csmain(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
		{
			const uint segment = groupThreadId.x;
			const uint tileAddress = gTiles[groupId.x].x;
			const uint tileSize = gTiles[groupId.x].y;
			const uint firstTilePosition = groupId.x * TILE_SIZE;
			const uint segmentStart = min(segment * SEGMENT_SIZE, tileSize);
			const uint segmentEnd = min(segmentStart + SEGMENT_SIZE, tileSize);
			uint costIndex;

			#if FINAL_PASS
				const uint codesOffset = groupId.x * CODES_STRIDE;
				for (costIndex = segment; costIndex < COST_COUNT; costIndex += THREAD_COUNT)
				{
					uint bitCount;
					if (costIndex < FIRST_LENGTH_COST)
						bitCount = LoadCodeBitCount(codesOffset, costIndex, UNUSED_LENGTH_CODE_BITS);
					else if (costIndex < FIRST_DISTANCE_COST)
					{
						const uint slot = costIndex - FIRST_LENGTH_COST;
						const uint codeBitCount = LoadCodeBitCount(codesOffset, FIRST_LENGTH_SYMBOL + slot, UNUSED_LENGTH_CODE_BITS);
						bitCount = (slot < LENGTH_SLOT_COUNT ? codeBitCount : UNUSED_LENGTH_CODE_BITS) + GetLengthExtraBitCount(slot);
					}
					else
					{
						const uint slot = costIndex - FIRST_DISTANCE_COST;
						bitCount = LoadCodeBitCount(codesOffset, FIRST_DISTANCE_SYMBOL + slot, UNUSED_DISTANCE_CODE_BITS) + GetDistanceExtraBitCount(slot);
					}

					gCosts[costIndex] = bitCount * COST_PER_BIT;
				}
			#else
				// Estimate the costs of literals from a histogram of the tile's bytes, and use fixed ones for lengths and distances. The costs replace
				// the histogram.
				for (costIndex = segment; costIndex < COST_COUNT; costIndex += THREAD_COUNT)
					gCosts[costIndex] = 0u;

				GroupMemoryBarrierWithGroupSync();

				for (uint inputPosition = segmentStart; inputPosition < segmentEnd; inputPosition += 4u)
				{
					const uint fourBytes = gInput[(tileAddress + inputPosition) / 4u];
					InterlockedAdd(gCosts[fourBytes & 0xFFu], 1u);
					InterlockedAdd(gCosts[(fourBytes >> 8u) & 0xFFu], 1u);
					InterlockedAdd(gCosts[(fourBytes >> 16u) & 0xFFu], 1u);
					InterlockedAdd(gCosts[fourBytes >> 24u], 1u);
				}

				GroupMemoryBarrierWithGroupSync();

				for (costIndex = segment; costIndex < COST_COUNT; costIndex += THREAD_COUNT)
				{
					uint cost;
					if (costIndex < FIRST_LENGTH_COST)
						cost = EstimateLiteralCost(max(gCosts[costIndex], 1u));
					else if (costIndex < FIRST_DISTANCE_COST)
						cost = (ESTIMATED_LENGTH_CODE_BITS + GetLengthExtraBitCount(costIndex - FIRST_LENGTH_COST)) * COST_PER_BIT;
					else
						cost = (ESTIMATED_DISTANCE_CODE_BITS + GetDistanceExtraBitCount(costIndex - FIRST_DISTANCE_COST)) * COST_PER_BIT;

					gCosts[costIndex] = cost;
				}
			#endif

			GroupMemoryBarrierWithGroupSync();

			if (segmentStart == segmentEnd)
				return;

			// Go through the segment backwards, so the cost of everything that follows a position is known. Reads 4 positions at a time, which are next
			// to each other in gMatches.
			const uint lastFourPositions = ((segmentEnd - 1u) / 4u) * 4u;
			uint nextCost = 0u;
			uint oddPositionCost = 0u;
			uint decisions = 0u;
			for (uint firstPosition = lastFourPositions; ; firstPosition -= 4u)
			{
				const uint firstEntry = firstTilePosition + GetInterleavedIndex(segment, GetSegmentPosition(firstPosition));
				const uint4 entries = uint4(gMatches[firstEntry], gMatches[firstEntry + 1u], gMatches[firstEntry + 2u], gMatches[firstEntry + 3u]);

				[unroll]
				for (int offset = 3; offset >= 0; --offset)
				{
					const uint position = firstPosition + (uint)offset;
					if (position < segmentEnd)
					{
						uint bestCost = nextCost + gCosts[GetEntryLiteral(entries[offset])];

						const uint matchToken = GetEntryMatchToken(entries[offset]);
						if (matchToken != 0u)
						{
							const uint matchLength = GetTokenLength(matchToken);
							const uint matchEnd = position + matchLength;
							const uint lengthCost = gCosts[FIRST_LENGTH_COST + GetLengthSlot(matchLength).Slot];
							const uint distanceCost = gCosts[FIRST_DISTANCE_COST + GetDistanceSlot(GetMatchDistance(matchToken)).Slot];
							const uint costAfterMatch = matchEnd == segmentEnd ? 0u : LoadRemainingCost(segment, matchEnd);

							const uint matchCost = lengthCost + distanceCost + costAfterMatch;
							if (matchCost < bestCost)
							{
								bestCost = matchCost;
								decisions |= GetDecisionBit(position);
							}
						}

						// Two costs share a word. Keep the odd one, and store both together at the even position. No match is short enough to read the
						// odd one before that.
						if (offset % 2 != 0)
							oddPositionCost = bestCost;
						else
							gRemainingCosts[GetRemainingCostIndex(segment, position)] = PackHalfWords(bestCost, oddPositionCost);

						nextCost = bestCost;
					}
				}

				if (firstPosition % DECISIONS_PER_WORD == 0u)
				{
					gOutput[GetDecisionsIndex(groupId.x, segment, GetSegmentPosition(firstPosition))] = decisions;
					decisions = 0u;
				}

				if (firstPosition == segmentStart)
					break;
			}
		}
	};
};
