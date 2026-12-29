#include "$ENGINE$\GDeflate\GDeflateCommon.bslinc"

// Writes the compressed tile, which is a single block. Its symbols are dealt out to 32 bit streams, in rounds of one symbol for each. The
// 32-bit words of the streams are mixed in the order in which a decoder reads them, so the threads repeat what a decoder does. One group per
// tile, and one thread per stream.
//
// Inputs:
//   gCodes             For each tile, its codes, at CODES_SYMBOLS, and its block header, at CODES_HEADER_*, see GDeflateHuffman. Also the number of
//                      tokens in each segment, at CODES_TOKEN_COUNTS, see GDeflateWalk.
//   gTokens            Literals and matches of every segment, see GDeflateWalk.
//
// Outputs:
//   gOutput            For each tile, its compressed data. Replaces the decisions of GDeflateCost.
//   gOutputWordCounts  For each tile, the size of its compressed data in words. Larger than OUTPUT_STRIDE if it didn't fit, or 0 if encoding failed.
shader GDeflateEncode
{
	featureset = HighEnd;

	mixin GDeflateCommon;

	code
	{
		StructuredBuffer<uint> gCodes;
		StructuredBuffer<uint> gTokens;
		RWStructuredBuffer<uint> gOutput;
		RWStructuredBuffer<uint> gOutputWordCounts;

		#define STREAM_COUNT 32u
		#define NO_WORD 0xFFFFFFFFu

		// Start of a block: one bit that is set for the last block, and two bits with the type
		#define BLOCK_START_BIT_COUNT 3u
		#define LAST_BLOCK_BIT 1u
		#define BLOCK_TYPE_SHIFT 1u
		#define CUSTOM_CODES_BLOCK_TYPE 2u // The block comes with its own Huffman codes

		#define HEADER_BITS_BIT_COUNT 14u
		#define HEADER_LENGTH_BIT_COUNT 3u

		// Larger than any tile needs. Keeps the GPU from hanging if a driver gets something wrong.
		#define MAXIMUM_ROUND_COUNT 140000u

		groupshared uint gSymbolCodes[SYMBOL_COUNT];
		groupshared uint gStreamMasks[3]; // See GetStreamMask()
		groupshared uint gFirstTokens[SEGMENT_COUNT + 1u]; // Index of the first token of every segment, then the number of tokens

		// State of the thread's stream. Pending bits aren't written yet. There can be up to 64, as a decoder may read a word before it uses up the
		// last one. The first bit is the lowest one of sPendingBitsLow.
		static uint sPendingBitsLow;
		static uint sPendingBitsHigh;
		static uint sPendingBitCount;
		static uint sDecoderBitCount; // Bits that a decoder has read but not used
		static uint sWordIndex; // Words that the pending bits go into. NO_WORD if a decoder hasn't read them yet
		static uint sNextWordIndex;

		// State shared by all streams, with the same values on all threads
		static uint sDecoderWordCount; // Words that a decoder has read
		static uint sTileOutputOffset;
		static uint sStreamMaskIndex;

		uint GetLiteralSymbol(uint token)
		{
			return token & 0xFFFFu;
		}

		uint GetHeaderItemBits(uint item)
		{
			return GetLowestBits(item, HEADER_ITEM_BIT_COUNT);
		}

		uint GetHeaderItemBitCount(uint item)
		{
			return item >> HEADER_ITEM_BIT_COUNT;
		}

		// Returns a mask of the streams that passed true. All threads must call this together.
		uint GetStreamMask(bool value, uint stream)
		{
			if (value)
				InterlockedOr(gStreamMasks[sStreamMaskIndex], 1u << stream);

			GroupMemoryBarrierWithGroupSync();
			const uint mask = gStreamMasks[sStreamMaskIndex];

			// The mask can still be read by other threads, so clear the one after the next instead
			if (stream == 0u)
				gStreamMasks[(sStreamMaskIndex + 2u) % 3u] = 0u;

			sStreamMaskIndex = (sStreamMaskIndex + 1u) % 3u;
			return mask;
		}

		// Returns how many of the streams in @p mask come before @p stream
		uint CountStreamsBefore(uint mask, uint stream)
		{
			const uint streamsBefore = GetLowestBits(mask, stream);
			return countbits(streamsBefore);
		}

		void WriteWord(uint wordIndex, uint value)
		{
			// Data that gets larger than its space can't be used anyway. Its size shows that.
			if (wordIndex < OUTPUT_STRIDE)
				gOutput[sTileOutputOffset + wordIndex] = value;
		}

		void WriteBits(uint bits, uint bitCount)
		{
			// Add the bits above the pending ones. Those that don't fit into the lower word go into the upper one. With no pending bits all of them fit,
			// and shifting by 32 bits wouldn't remove them.
			const uint freeLowBitCount = 32u - sPendingBitCount;
			sPendingBitsLow |= bits << sPendingBitCount;
			if (sPendingBitCount != 0u)
				sPendingBitsHigh |= bits >> freeLowBitCount;

			sPendingBitCount += bitCount;
			sDecoderBitCount -= bitCount;

			if (sPendingBitCount >= 32u)
			{
				WriteWord(sWordIndex, sPendingBitsLow);
				sPendingBitsLow = sPendingBitsHigh;
				sPendingBitsHigh = 0u;
				sPendingBitCount -= 32u;
				sWordIndex = sNextWordIndex;
				sNextWordIndex = NO_WORD;
			}
		}

		// Writes a symbol of a length or distance, followed by its extra bits
		void WriteSymbol(uint code, SlotAndExtraBits slotAndExtraBits)
		{
			const uint codeLength = GetCodeLength(code);
			const uint bits = GetCodeBits(code) | (slotAndExtraBits.ExtraBits << codeLength);
			WriteBits(bits, codeLength + slotAndExtraBits.ExtraBitCount);
		}

		// Ends a round. A decoder now reads a word for every stream that has less than 32 bits left, in the order of the streams, which decides
		// where the next word of this stream goes. All threads must call this together.
		void EndRound(uint stream)
		{
			const bool isReadingWord = sDecoderBitCount < 32u;
			const uint readingStreams = GetStreamMask(isReadingWord, stream);
			if (isReadingWord)
			{
				const uint wordIndex = sDecoderWordCount + CountStreamsBefore(readingStreams, stream);
				if (sWordIndex == NO_WORD)
					sWordIndex = wordIndex;
				else
					sNextWordIndex = wordIndex;

				sDecoderBitCount += 32u;
			}

			sDecoderWordCount += countbits(readingStreams);
		}

		[numthreads(32, 1, 1)]
		void csmain(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
		{
			const uint stream = groupThreadId.x;
			const uint firstTilePosition = groupId.x * TILE_SIZE;
			const uint codesOffset = groupId.x * CODES_STRIDE;

			if (stream < 3u)
				gStreamMasks[stream] = 0u;

			for (uint symbolIndex = stream; symbolIndex < SYMBOL_COUNT; symbolIndex += STREAM_COUNT)
				gSymbolCodes[symbolIndex] = gCodes[codesOffset + CODES_SYMBOLS + symbolIndex];

			if (stream == 0u)
			{
				uint firstToken = 0u;
				[loop]
				for (uint segmentIndex = 0u; segmentIndex < SEGMENT_COUNT; ++segmentIndex)
				{
					gFirstTokens[segmentIndex] = firstToken;
					firstToken += gCodes[codesOffset + CODES_TOKEN_COUNTS + segmentIndex];
				}

				gFirstTokens[SEGMENT_COUNT] = firstToken;
			}

			GroupMemoryBarrierWithGroupSync();

			// A decoder starts by reading one word for every stream
			sPendingBitsLow = 0u;
			sPendingBitsHigh = 0u;
			sPendingBitCount = 0u;
			sDecoderBitCount = 32u;
			sWordIndex = stream;
			sNextWordIndex = NO_WORD;
			sDecoderWordCount = STREAM_COUNT;
			sTileOutputOffset = groupId.x * OUTPUT_STRIDE;
			sStreamMaskIndex = 0u;

			// Block header. The first stream has its first two parts.
			if (stream == 0u)
				WriteBits(LAST_BLOCK_BIT | (CUSTOM_CODES_BLOCK_TYPE << BLOCK_TYPE_SHIFT), BLOCK_START_BIT_COUNT);

			EndRound(stream);

			if (stream == 0u)
				WriteBits(gCodes[codesOffset + CODES_HEADER_BITS], HEADER_BITS_BIT_COUNT);

			EndRound(stream);

			const uint headerLengthCount = gCodes[codesOffset + CODES_HEADER_LENGTH_COUNT];
			for (uint firstLength = 0u; firstLength < headerLengthCount; firstLength += STREAM_COUNT)
			{
				if (firstLength + stream < headerLengthCount)
					WriteBits(gCodes[codesOffset + CODES_HEADER_LENGTHS + firstLength + stream], HEADER_LENGTH_BIT_COUNT);

				EndRound(stream);
			}

			const uint headerItemCount = gCodes[codesOffset + CODES_HEADER_ITEM_COUNT];
			for (uint firstItem = 0u; firstItem < headerItemCount; firstItem += STREAM_COUNT)
			{
				if (firstItem + stream < headerItemCount)
				{
					const uint item = gCodes[codesOffset + CODES_HEADER_ITEMS + firstItem + stream];
					WriteBits(GetHeaderItemBits(item), GetHeaderItemBitCount(item));
				}

				EndRound(stream);
			}

			// Tokens, followed by the end of the block. A stream that wrote a match's length writes its distance in the next round, and the
			// others share the next tokens.
			const uint tokenCount = gFirstTokens[SEGMENT_COUNT] + 1u;
			uint nextToken = 0u;
			uint segment = 0u;
			uint pendingDistance = 0u;
			bool isDone = false;
			[loop]
			for (uint roundIndex = 0u; roundIndex < MAXIMUM_ROUND_COUNT; ++roundIndex)
			{
				const uint distanceStreams = GetStreamMask(pendingDistance != 0u, stream);
				if (distanceStreams == 0u && nextToken >= tokenCount)
				{
					isDone = true;
					break;
				}

				const uint freeStreams = ~distanceStreams;
				if (pendingDistance != 0u)
				{
					const SlotAndExtraBits distanceSlot = GetDistanceSlot(pendingDistance);
					WriteSymbol(gSymbolCodes[FIRST_DISTANCE_SYMBOL + distanceSlot.Slot], distanceSlot);
					pendingDistance = 0u;
				}
				else
				{
					const uint tokenIndex = nextToken + CountStreamsBefore(freeStreams, stream);
					if (tokenIndex < tokenCount)
					{
						uint token = PackLiteralToken(END_OF_BLOCK_SYMBOL);
						if (tokenIndex + 1u != tokenCount)
						{
							while (tokenIndex >= gFirstTokens[segment + 1u])
								++segment;

							const uint segmentTokenIndex = tokenIndex - gFirstTokens[segment];
							token = gTokens[firstTilePosition + GetInterleavedIndex(segment, segmentTokenIndex)];
						}

						const uint tokenLength = GetTokenLength(token);
						if (tokenLength == LITERAL_TOKEN_LENGTH)
						{
							const uint code = gSymbolCodes[GetLiteralSymbol(token)];
							WriteBits(GetCodeBits(code), GetCodeLength(code));
						}
						else
						{
							const SlotAndExtraBits lengthSlot = GetLengthSlot(tokenLength);
							WriteSymbol(gSymbolCodes[FIRST_LENGTH_SYMBOL + lengthSlot.Slot], lengthSlot);
							pendingDistance = GetMatchDistance(token);
						}
					}
				}

				nextToken = min(nextToken + countbits(freeStreams), tokenCount);
				EndRound(stream);
			}

			// Words that a decoder has already read must exist, even if no bits went into them
			if (sWordIndex != NO_WORD)
				WriteWord(sWordIndex, sPendingBitsLow);

			if (sNextWordIndex != NO_WORD)
				WriteWord(sNextWordIndex, 0u);

			if (stream == 0u)
				gOutputWordCounts[groupId.x] = isDone ? sDecoderWordCount : 0u; // The encoder reports an error for 0
		}
	};
};
