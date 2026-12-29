#include "$ENGINE$\GDeflate\GDeflateCommon.bslinc"

// Goes through the literals and matches that GDeflateCost picked, and counts their symbols. The final pass also writes them as tokens. One
// group per tile, and one thread per segment.
//
// Inputs:
//   gTiles    For each tile, the offset of its first byte in the uncompressed data, and its size in bytes.
//   gMatches  Longest match and byte of every position, see GDeflateMatches.
//   gOutput   One bit for every position, set if its match is used, see GDeflateCost.
//
// Outputs:
//   gCodes    For each tile, how often it uses every symbol, at CODES_HISTOGRAM, and the number of tokens in each segment, at CODES_TOKEN_COUNTS.
//   gTokens   Only in the final pass: for each segment, the literals and matches that it is made of, see GetTokenLength().
//             They are without gaps from the start of the segment, and interleaved, see GetInterleavedIndex().
shader GDeflateWalk
{
	featureset = HighEnd;

	mixin GDeflateCommon;

	variations
	{
		FINAL_PASS = { 0, 1 };
	};

	code
	{
		#define THREAD_COUNT 64u
		#define NO_DECISIONS 0xFFFFFFFFu

		StructuredBuffer<uint2> gTiles;
		StructuredBuffer<uint> gMatches;
		StructuredBuffer<uint> gOutput;
		RWStructuredBuffer<uint> gCodes;
		#if FINAL_PASS
			RWStructuredBuffer<uint> gTokens;
		#endif

		groupshared uint gHistogram[SYMBOL_COUNT];

		[numthreads(64, 1, 1)]
		void csmain(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
		{
			const uint segment = groupThreadId.x;
			const uint tileSize = gTiles[groupId.x].y;
			const uint firstTilePosition = groupId.x * TILE_SIZE;
			const uint codesOffset = groupId.x * CODES_STRIDE;
			const uint segmentStart = min(segment * SEGMENT_SIZE, tileSize);
			const uint segmentEnd = min(segmentStart + SEGMENT_SIZE, tileSize);

			for (uint symbolIndex = segment; symbolIndex < SYMBOL_COUNT; symbolIndex += THREAD_COUNT)
				gHistogram[symbolIndex] = symbolIndex == END_OF_BLOCK_SYMBOL ? 1u : 0u;

			GroupMemoryBarrierWithGroupSync();

			uint tokenCount = 0u;
			uint decisionsIndex = NO_DECISIONS;
			uint decisions = 0u; // Decisions of 32 positions, read again once the position leaves them
			uint position = segmentStart;
			while (position < segmentEnd)
			{
				const uint segmentPosition = GetSegmentPosition(position);
				const uint positionDecisionsIndex = GetDecisionsIndex(groupId.x, segment, segmentPosition);
				if (positionDecisionsIndex != decisionsIndex)
				{
					decisionsIndex = positionDecisionsIndex;
					decisions = gOutput[decisionsIndex];
				}

				const uint entry = gMatches[firstTilePosition + GetInterleavedIndex(segment, segmentPosition)];
				const bool isMatch = (decisions & GetDecisionBit(position)) != 0u;
				uint token;
				uint symbol;
				uint advance;
				if (isMatch)
				{
					token = GetEntryMatchToken(entry);
					advance = GetTokenLength(token);
					symbol = FIRST_LENGTH_SYMBOL + GetLengthSlot(advance).Slot;

					const uint distanceSymbol = FIRST_DISTANCE_SYMBOL + GetDistanceSlot(GetMatchDistance(token)).Slot;
					InterlockedAdd(gHistogram[distanceSymbol], 1u);
				}
				else
				{
					symbol = GetEntryLiteral(entry);
					token = PackLiteralToken(symbol);
					advance = 1u;
				}

				InterlockedAdd(gHistogram[symbol], 1u);

				#if FINAL_PASS
					gTokens[firstTilePosition + GetInterleavedIndex(segment, tokenCount)] = token;
				#endif

				position += advance;
				++tokenCount;
			}

			gCodes[codesOffset + CODES_TOKEN_COUNTS + segment] = tokenCount;

			GroupMemoryBarrierWithGroupSync();

			for (uint histogramIndex = segment; histogramIndex < SYMBOL_COUNT; histogramIndex += THREAD_COUNT)
				gCodes[codesOffset + CODES_HISTOGRAM + histogramIndex] = gHistogram[histogramIndex];
		}
	};
};
