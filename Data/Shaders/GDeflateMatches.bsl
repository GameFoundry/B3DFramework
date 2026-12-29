#include "$ENGINE$\GDeflate\GDeflateCommon.bslinc"

// Finds the longest match at every position, by comparing it with the first few positions of its chain. One thread per position. Groups
// are laid out as (group in tile, tile).
//
// Inputs:
//   gInput              Uncompressed bytes of all tiles.
//   gTiles              For each tile, the offset of its first byte in gInput, a multiple of 4, and its size in bytes.
//   gPreviousPositions  Chain of candidates for every position, see GDeflateChains.
//
// Outputs:
//   gMatches            For each position of a tile, the token of its longest match and its byte, see TOKEN_BIT_COUNT. Interleaved, see
//                       GetInterleavedIndex().
shader GDeflateMatches
{
	featureset = HighEnd;

	mixin GDeflateCommon;
	mixin GDeflateInput;

	code
	{
		#define MAXIMUM_CANDIDATE_COUNT 6u

		StructuredBuffer<uint> gPreviousPositions;
		RWStructuredBuffer<uint> gMatches;

		uint PackMatchToken(uint matchLength, uint distance)
		{
			return (matchLength << 16u) | (distance - 1u);
		}

		uint PackMatchEntry(uint matchToken, uint literal)
		{
			return matchToken | (literal << TOKEN_BIT_COUNT);
		}

		// Returns the previous position + 1, or 0 if there is none
		uint LoadPreviousPosition(uint index)
		{
			return UnpackHalfWord(gPreviousPositions[index / 2u], index);
		}

		[numthreads(64, 1, 1)]
		void csmain(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
		{
			const uint tileAddress = gTiles[groupId.y].x;
			const uint tileSize = gTiles[groupId.y].y;
			const uint firstTilePosition = groupId.y * TILE_SIZE;
			const uint position = groupId.x * 64u + groupThreadId.x;
			const uint segment = position / SEGMENT_SIZE;

			uint matchToken = 0u;
			if (position + MINIMUM_MATCH_LENGTH <= tileSize)
			{
				const uint segmentEnd = min((segment + 1u) * SEGMENT_SIZE, tileSize);
				const uint maximumLength = min(segmentEnd - position, MAXIMUM_MATCH_LENGTH);

				uint bestLength = MINIMUM_MATCH_LENGTH - 1u;
				uint bestDistance = 0u;
				uint candidateCount = 0u;
				uint matchedLength = 0u;

				// A longer match than the best one must include the byte after it. These are the 4 bytes that end with that byte, so they start
				// at bestLength - 3. Comparing them first rejects most candidates with a single read.
				uint requiredDword = LoadInputDword(tileAddress + position);
				bool isCheckingRequiredDword = true;

				// Loops over both the candidates and their bytes, so threads with long matches don't hold up the others
				uint candidate = maximumLength >= MINIMUM_MATCH_LENGTH ? LoadPreviousPosition(firstTilePosition + position) : 0u;
				[loop]
				while (candidate != 0u)
				{
					const uint candidatePosition = candidate - 1u;
					const uint compareOffset = isCheckingRequiredDword ? bestLength - 3u : matchedLength;

					uint ownDword = requiredDword;
					if (!isCheckingRequiredDword)
						ownDword = LoadInputDword(tileAddress + position + compareOffset);

					const uint candidateDword = LoadInputDword(tileAddress + candidatePosition + compareOffset);
					const uint difference = ownDword ^ candidateDword; // Has set bits only in bytes that differ

					bool isCandidateDone = false;
					if (isCheckingRequiredDword)
					{
						if (difference == 0u)
						{
							// As long as there is no match, the required bytes are the first ones, and needn't be compared again
							const bool isFirstDword = bestLength < MINIMUM_MATCH_LENGTH;
							isCheckingRequiredDword = false;
							matchedLength = isFirstDword ? 4u : 0u;
							isCandidateDone = matchedLength >= maximumLength;
						}
						else
						{
							isCandidateDone = true;
							matchedLength = 0u;
						}
					}
					else if (difference != 0u)
					{
						// The first byte is in the lowest bits, so the lowest set bit is in the first byte that differs
						const uint equalByteCount = firstbitlow(difference) / 8u;
						matchedLength += equalByteCount;
						isCandidateDone = true;
					}
					else
					{
						matchedLength += 4u;
						isCandidateDone = matchedLength >= maximumLength;
					}

					if (isCandidateDone)
					{
						matchedLength = min(matchedLength, maximumLength);
						if (matchedLength > bestLength)
						{
							bestLength = matchedLength;
							bestDistance = position - candidatePosition;
							if (matchedLength == maximumLength)
								break;

							requiredDword = LoadInputDword(tileAddress + position + bestLength - 3u);
						}

						++candidateCount;
						if (candidateCount == MAXIMUM_CANDIDATE_COUNT)
							break;

						candidate = LoadPreviousPosition(firstTilePosition + candidatePosition);
						isCheckingRequiredDword = true;
					}
				}

				if (bestDistance != 0u)
					matchToken = PackMatchToken(bestLength, bestDistance);
			}

			uint literal = 0u;
			if (position < tileSize)
				literal = LoadInputDword(tileAddress + position) & 0xFFu;

			gMatches[firstTilePosition + GetInterleavedIndex(segment, GetSegmentPosition(position))] = PackMatchEntry(matchToken, literal);
		}
	};
};
