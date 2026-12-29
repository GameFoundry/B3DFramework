#include "$ENGINE$\GDeflate\GDeflateCommon.bslinc"

// Builds the Huffman codes of a tile from its histogram. The final pass also encodes the code lengths, for the header of the tile's block.
// One group per tile. Sorting uses all threads, and building a code uses one.
//
// Inputs:
//   gCodes  For each tile, how often it uses every symbol, at CODES_HISTOGRAM, see GDeflateWalk.
//
// Outputs:
//   gCodes  For each tile, the code of every symbol, at CODES_SYMBOLS, see GetCodeBits(). In the final pass also the rest of the block header, which is
//           everything at CODES_HEADER_*, ready for GDeflateEncode to write.
shader GDeflateHuffman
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

		RWStructuredBuffer<uint> gCodes;

		// The three codes. Each has a range of its own in the arrays below, at the same offset.
		#define LITERAL_CODE 0u // Literals, end of block and lengths
		#define LITERAL_CODE_OFFSET 0u
		#define LITERAL_CODE_SYMBOL_COUNT 288u
		#define DISTANCE_CODE 1u
		#define DISTANCE_CODE_OFFSET FIRST_DISTANCE_SYMBOL
		#define DISTANCE_CODE_SYMBOL_COUNT 32u
		#define HEADER_CODE 2u // Compresses the code lengths of the other two
		#define HEADER_CODE_OFFSET 320u
		#define HEADER_CODE_SYMBOL_COUNT 19u
		#define SYMBOL_CAPACITY 340u

		// Symbols of the header code, after the code lengths 0 to 15
		#define REPEAT_PREVIOUS_SYMBOL 16u // 3 to 6 times, 2 extra bits
		#define REPEAT_PREVIOUS_MINIMUM 3u
		#define REPEAT_PREVIOUS_MAXIMUM 6u
		#define REPEAT_ZERO_SHORT_SYMBOL 17u // 3 to 10 times, 3 extra bits
		#define REPEAT_ZERO_SHORT_MINIMUM 3u
		#define REPEAT_ZERO_LONG_SYMBOL 18u // 11 to 138 times, 7 extra bits
		#define REPEAT_ZERO_LONG_MINIMUM 11u
		#define REPEAT_ZERO_LONG_MAXIMUM 138u

		// Smallest and largest number of code lengths that the format allows in a block header
		#define LITERAL_LENGTHS_MINIMUM 257u
		#define LITERAL_LENGTHS_MAXIMUM 286u
		#define DISTANCE_LENGTHS_MINIMUM 1u
		#define DISTANCE_LENGTHS_MAXIMUM 32u
		#define HEADER_LENGTHS_MINIMUM 4u

		// Longest codes that the format allows
		#define MAXIMUM_CODE_LENGTH 15u
		#define MAXIMUM_HEADER_CODE_LENGTH 7u
		#define LENGTH_COUNT_STRIDE 16u // Entries per code in gLengthCounts

		groupshared uint gSortKeys[SYMBOL_CAPACITY]; // See PackSortKey(), or 0 if the symbol isn't used
		groupshared uint gSortedKeys[SYMBOL_CAPACITY]; // Keys of used symbols, rarest first
		groupshared uint gTreeNodes[SYMBOL_CAPACITY * 2u]; // Leaves in sorted order, then inner nodes. Holds a weight, then the parent, then the depth
		groupshared uint gCodeLengths[SYMBOL_CAPACITY];
		groupshared uint gUsedSymbolCounts[3];
		groupshared uint gLengthCounts[3u * LENGTH_COUNT_STRIDE]; // Number of codes of each length

		// Symbols of the header code in the lowest 5 bits, with their extra bits above. They become the entries of CODES_HEADER_ITEMS once the
		// header code is known.
		#define HEADER_SYMBOL_BIT_COUNT 5u
		groupshared uint gHeaderItems[SYMBOL_COUNT];

		// Sort keys have the symbol in the lowest 9 bits, and its count above. This sorts by count first, and no two keys are equal.
		#define SORT_KEY_SYMBOL_BIT_COUNT 9u

		uint PackSortKey(uint count, uint symbol)
		{
			return (count << SORT_KEY_SYMBOL_BIT_COUNT) | symbol;
		}

		uint GetSortKeyCount(uint key)
		{
			return key >> SORT_KEY_SYMBOL_BIT_COUNT;
		}

		uint GetSortKeySymbol(uint key)
		{
			return GetLowestBits(key, SORT_KEY_SYMBOL_BIT_COUNT);
		}

		// Returns the place of a key among those of the used symbols in a range, once they are sorted. It is the number of smaller keys.
		uint GetSortedIndex(uint key, uint rangeStart, uint rangeEnd)
		{
			uint smallerKeyCount = 0u;
			for (uint otherIndex = rangeStart; otherIndex < rangeEnd; ++otherIndex)
			{
				const uint otherKey = gSortKeys[otherIndex];
				smallerKeyCount += (otherKey != 0u && otherKey < key) ? 1u : 0u;
			}

			return smallerKeyCount;
		}

		// Finds the length of every code. Expects the symbols in gSortedKeys and their number in gUsedSymbolCounts.
		void BuildCodeLengths(uint codeIndex, uint symbolOffset, uint symbolCount, uint maximumLength)
		{
			const uint usedSymbolCount = gUsedSymbolCounts[codeIndex];
			const uint firstNode = symbolOffset * 2u;
			const uint firstLengthCount = codeIndex * LENGTH_COUNT_STRIDE;
			uint index;

			for (index = 0u; index < symbolCount; ++index)
				gCodeLengths[symbolOffset + index] = 0u;

			for (index = 0u; index < LENGTH_COUNT_STRIDE; ++index)
				gLengthCounts[firstLengthCount + index] = 0u;

			if (usedSymbolCount == 0u)
				return;

			// A code needs two symbols to be complete
			if (usedSymbolCount == 1u)
			{
				const uint symbol = GetSortKeySymbol(gSortedKeys[symbolOffset]);
				gCodeLengths[symbolOffset + symbol] = 1u;

				const uint otherSymbol = symbol != 0u ? 0u : 1u;
				gCodeLengths[symbolOffset + otherSymbol] = 1u;
				gLengthCounts[firstLengthCount + 1u] = 2u;
				return;
			}

			// Build the tree. Inner nodes are created in order of weight, so the two lightest nodes without a parent are always the next
			// leaf or the next inner node. A node's weight isn't needed once it has a parent, so the parent replaces it.
			for (index = 0u; index < usedSymbolCount; ++index)
				gTreeNodes[firstNode + index] = GetSortKeyCount(gSortedKeys[symbolOffset + index]);

			const uint rootNode = 2u * usedSymbolCount - 2u;
			uint nextLeaf = 0u;
			uint nextInnerNode = usedSymbolCount;
			for (uint newNode = usedSymbolCount; newNode <= rootNode; ++newNode)
			{
				uint weight = 0u;
				for (uint childIndex = 0u; childIndex < 2u; ++childIndex)
				{
					bool isLeaf = false;
					if (nextLeaf < usedSymbolCount)
					{
						isLeaf = true;
						if (nextInnerNode < newNode)
							isLeaf = gTreeNodes[firstNode + nextLeaf] <= gTreeNodes[firstNode + nextInnerNode];
					}

					// Not a conditional operator, as that would increase both
					uint child;
					if (isLeaf)
					{
						child = nextLeaf;
						++nextLeaf;
					}
					else
					{
						child = nextInnerNode;
						++nextInnerNode;
					}

					weight += gTreeNodes[firstNode + child];
					gTreeNodes[firstNode + child] = newNode;
				}

				gTreeNodes[firstNode + newNode] = weight;
			}

			// Replace parents with depths, from the root down. Leaves that are too deep are counted at the maximum length.
			gTreeNodes[firstNode + rootNode] = 0u;
			for (int node = (int)rootNode - 1; node >= 0; --node)
			{
				const uint parent = gTreeNodes[firstNode + (uint)node];
				const uint depth = gTreeNodes[firstNode + parent] + 1u;
				gTreeNodes[firstNode + (uint)node] = depth;

				if ((uint)node < usedSymbolCount)
					gLengthCounts[firstLengthCount + min(depth, maximumLength)] += 1u;
			}

			// The code space is the number of values with the maximum length. A shorter code takes up all values that start with it: with a maximum of 7
			// bits, a code of 5 bits takes up 4 of the 128.
			const uint codeSpace = 1u << maximumLength;
			uint usedCodeSpace = 0u;
			for (index = 1u; index <= maximumLength; ++index)
			{
				const uint missingBitCount = maximumLength - index; // Each code takes up 2 to the power of this
				usedCodeSpace += gLengthCounts[firstLengthCount + index] << missingBitCount;
			}

			// Codes that were shortened to the maximum length take up too much space. Make room by making others longer.
			while (usedCodeSpace > codeSpace)
			{
				uint length = maximumLength - 1u;
				while (gLengthCounts[firstLengthCount + length] == 0u)
					--length;

				gLengthCounts[firstLengthCount + length] -= 1u;
				gLengthCounts[firstLengthCount + length + 1u] += 2u;
				gLengthCounts[firstLengthCount + maximumLength] -= 1u;
				--usedCodeSpace;
			}

			// The rarest symbols get the longest codes
			uint sortedIndex = 0u;
			for (uint codeLength = maximumLength; codeLength >= 1u; --codeLength)
			{
				const uint codeCount = gLengthCounts[firstLengthCount + codeLength];
				for (index = 0u; index < codeCount; ++index)
				{
					const uint symbol = GetSortKeySymbol(gSortedKeys[symbolOffset + sortedIndex]);
					gCodeLengths[symbolOffset + symbol] = codeLength;
					++sortedIndex;
				}
			}
		}

		uint PackCode(uint codeBits, uint codeLength)
		{
			return codeBits | (codeLength << 16u);
		}

		// Reverses the lowest @p bitCount bits: 0b0011 with 4 bits becomes 0b1100
		uint ReverseLowestBits(uint value, uint bitCount)
		{
			return reversebits(value) >> (32u - bitCount);
		}

		// Writes the canonical codes for the lengths in gCodeLengths. Codes of the same length are consecutive numbers, and the first one follows from
		// the shorter codes. Their bits are reversed, as a decoder reads them from the first bit on.
		void WriteCodes(uint codeIndex, uint symbolOffset, uint symbolCount, uint outputOffset)
		{
			const uint firstLengthCount = codeIndex * LENGTH_COUNT_STRIDE;
			uint nextCodes[LENGTH_COUNT_STRIDE]; // Next code of each length
			nextCodes[0] = 0u;
			nextCodes[1] = 0u;
			for (uint length = 2u; length < LENGTH_COUNT_STRIDE; ++length)
			{
				const uint shorterCodeCount = gLengthCounts[firstLengthCount + length - 1u];
				nextCodes[length] = (nextCodes[length - 1u] + shorterCodeCount) * 2u; // Continue after the shorter codes, with one more bit
			}

			for (uint symbol = 0u; symbol < symbolCount; ++symbol)
			{
				const uint codeLength = gCodeLengths[symbolOffset + symbol];
				uint code = 0u;
				if (codeLength != 0u)
				{
					code = PackCode(ReverseLowestBits(nextCodes[codeLength], codeLength), codeLength);
					nextCodes[codeLength] += 1u;
				}

				gCodes[outputOffset + symbol] = code;
			}
		}

		#if FINAL_PASS
			// Adds an item to gHeaderItems, and counts its symbol
			void AddHeaderItem(uint symbol, uint extraBits, inout uint itemCount)
			{
				gHeaderItems[itemCount] = symbol | (extraBits << HEADER_SYMBOL_BIT_COUNT);
				gSortKeys[HEADER_CODE_OFFSET + symbol] += 1u;
				++itemCount;
			}

			uint PackHeaderItem(uint bits, uint bitCount)
			{
				return bits | (bitCount << HEADER_ITEM_BIT_COUNT);
			}

			uint GetHeaderExtraBitCount(uint headerSymbol)
			{
				uint extraBitCount = 0u;
				if (headerSymbol == REPEAT_PREVIOUS_SYMBOL)
					extraBitCount = 2u;
				else if (headerSymbol == REPEAT_ZERO_SHORT_SYMBOL)
					extraBitCount = 3u;
				else if (headerSymbol == REPEAT_ZERO_LONG_SYMBOL)
					extraBitCount = 7u;

				return extraBitCount;
			}

			// Returns an entry of the list that has the first @p literalLengthCount code lengths of literals and lengths, followed by those of distances
			uint GetJoinedCodeLength(uint index, uint literalLengthCount)
			{
				return gCodeLengths[index < literalLengthCount ? index : DISTANCE_CODE_OFFSET + index - literalLengthCount];
			}

			// Writes everything in the block header, encoded with the header code
			void WriteHeader(uint codesOffset)
			{
				uint index;

				// Unused codes at the end aren't written
				uint literalLengthCount = LITERAL_LENGTHS_MAXIMUM;
				while (literalLengthCount > LITERAL_LENGTHS_MINIMUM && gCodeLengths[literalLengthCount - 1u] == 0u)
					--literalLengthCount;

				uint distanceLengthCount = DISTANCE_LENGTHS_MAXIMUM;
				while (distanceLengthCount > DISTANCE_LENGTHS_MINIMUM && gCodeLengths[DISTANCE_CODE_OFFSET + distanceLengthCount - 1u] == 0u)
					--distanceLengthCount;

				// Turn the lengths of both codes, as one list, into items
				for (index = 0u; index < HEADER_CODE_SYMBOL_COUNT; ++index)
					gSortKeys[HEADER_CODE_OFFSET + index] = 0u;

				const uint lengthCount = literalLengthCount + distanceLengthCount;
				uint itemCount = 0u;
				uint lengthIndex = 0u;
				while (lengthIndex < lengthCount)
				{
					const uint codeLength = GetJoinedCodeLength(lengthIndex, literalLengthCount);

					uint runLength = 1u;
					while (lengthIndex + runLength < lengthCount)
					{
						if (GetJoinedCodeLength(lengthIndex + runLength, literalLengthCount) != codeLength)
							break;

						++runLength;
					}

					lengthIndex += runLength;

					if (codeLength == 0u)
					{
						while (runLength >= REPEAT_ZERO_LONG_MINIMUM)
						{
							const uint repeatCount = min(runLength, REPEAT_ZERO_LONG_MAXIMUM);
							AddHeaderItem(REPEAT_ZERO_LONG_SYMBOL, repeatCount - REPEAT_ZERO_LONG_MINIMUM, itemCount);
							runLength -= repeatCount;
						}

						if (runLength >= REPEAT_ZERO_SHORT_MINIMUM)
						{
							AddHeaderItem(REPEAT_ZERO_SHORT_SYMBOL, runLength - REPEAT_ZERO_SHORT_MINIMUM, itemCount);
							runLength = 0u;
						}
					}
					else if (runLength > REPEAT_PREVIOUS_MINIMUM)
					{
						// The length is written once, and then repeated
						AddHeaderItem(codeLength, 0u, itemCount);
						--runLength;

						while (runLength >= REPEAT_PREVIOUS_MINIMUM)
						{
							const uint repeatCount = min(runLength, REPEAT_PREVIOUS_MAXIMUM);
							AddHeaderItem(REPEAT_PREVIOUS_SYMBOL, repeatCount - REPEAT_PREVIOUS_MINIMUM, itemCount);
							runLength -= repeatCount;
						}
					}

					while (runLength != 0u)
					{
						AddHeaderItem(codeLength, 0u, itemCount);
						--runLength;
					}
				}

				// Build the header code
				uint usedSymbolCount = 0u;
				for (index = 0u; index < HEADER_CODE_SYMBOL_COUNT; ++index)
				{
					const uint count = gSortKeys[HEADER_CODE_OFFSET + index];
					if (count != 0u)
					{
						gSortKeys[HEADER_CODE_OFFSET + index] = PackSortKey(count, index);
						++usedSymbolCount;
					}
				}

				for (index = 0u; index < HEADER_CODE_SYMBOL_COUNT; ++index)
				{
					const uint key = gSortKeys[HEADER_CODE_OFFSET + index];
					if (key != 0u)
					{
						const uint sortedIndex = GetSortedIndex(key, HEADER_CODE_OFFSET, HEADER_CODE_OFFSET + HEADER_CODE_SYMBOL_COUNT);
						gSortedKeys[HEADER_CODE_OFFSET + sortedIndex] = key;
					}
				}

				gUsedSymbolCounts[HEADER_CODE] = usedSymbolCount;
				BuildCodeLengths(HEADER_CODE, HEADER_CODE_OFFSET, HEADER_CODE_SYMBOL_COUNT, MAXIMUM_HEADER_CODE_LENGTH);
				WriteCodes(HEADER_CODE, HEADER_CODE_OFFSET, HEADER_CODE_SYMBOL_COUNT, codesOffset + CODES_HEADER_CODES);

				// The lengths of the header code come first, in an order that tends to put unused ones at the end
				static const uint kHeaderLengthOrder[HEADER_CODE_SYMBOL_COUNT] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
				uint headerLengthCount = HEADER_CODE_SYMBOL_COUNT;
				while (headerLengthCount > HEADER_LENGTHS_MINIMUM && gCodeLengths[HEADER_CODE_OFFSET + kHeaderLengthOrder[headerLengthCount - 1u]] == 0u)
					--headerLengthCount;

				// The first part has the number of lengths of each code, minus the smallest number that the format allows
				const uint literalLengthBits = literalLengthCount - LITERAL_LENGTHS_MINIMUM; // Bits 0 to 4
				const uint distanceLengthBits = distanceLengthCount - DISTANCE_LENGTHS_MINIMUM; // Bits 5 to 9
				const uint headerLengthBits = headerLengthCount - HEADER_LENGTHS_MINIMUM; // Bits 10 to 13
				gCodes[codesOffset + CODES_HEADER_BITS] = literalLengthBits | (distanceLengthBits << 5u) | (headerLengthBits << 10u);
				gCodes[codesOffset + CODES_HEADER_LENGTH_COUNT] = headerLengthCount;
				gCodes[codesOffset + CODES_HEADER_ITEM_COUNT] = itemCount;

				for (index = 0u; index < HEADER_CODE_SYMBOL_COUNT; ++index)
					gCodes[codesOffset + CODES_HEADER_LENGTHS + index] = gCodeLengths[HEADER_CODE_OFFSET + kHeaderLengthOrder[index]];

				for (index = 0u; index < itemCount; ++index)
				{
					const uint symbol = GetLowestBits(gHeaderItems[index], HEADER_SYMBOL_BIT_COUNT);
					const uint extraBits = gHeaderItems[index] >> HEADER_SYMBOL_BIT_COUNT;
					const uint code = gCodes[codesOffset + CODES_HEADER_CODES + symbol];
					const uint codeLength = GetCodeLength(code);

					// A decoder reads the code first, so it is in the lowest bits
					const uint itemBits = GetCodeBits(code) | (extraBits << codeLength);
					gCodes[codesOffset + CODES_HEADER_ITEMS + index] = PackHeaderItem(itemBits, codeLength + GetHeaderExtraBitCount(symbol));
				}
			}
		#endif

		[numthreads(64, 1, 1)]
		void csmain(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
		{
			const uint codesOffset = groupId.x * CODES_STRIDE;
			const uint threadIndex = groupThreadId.x;
			uint symbolIndex;

			for (symbolIndex = threadIndex; symbolIndex < SYMBOL_COUNT; symbolIndex += THREAD_COUNT)
			{
				const uint count = gCodes[codesOffset + CODES_HISTOGRAM + symbolIndex];
				const uint symbol = symbolIndex < DISTANCE_CODE_OFFSET ? symbolIndex : symbolIndex - DISTANCE_CODE_OFFSET;
				gSortKeys[symbolIndex] = count != 0u ? PackSortKey(count, symbol) : 0u;
			}

			GroupMemoryBarrierWithGroupSync();

			// Sort the used symbols of both codes, by counting for each how many come before it
			for (symbolIndex = threadIndex; symbolIndex < SYMBOL_COUNT; symbolIndex += THREAD_COUNT)
			{
				const uint key = gSortKeys[symbolIndex];
				if (key != 0u)
				{
					const uint rangeStart = symbolIndex < DISTANCE_CODE_OFFSET ? LITERAL_CODE_OFFSET : DISTANCE_CODE_OFFSET;
					const uint rangeEnd = symbolIndex < DISTANCE_CODE_OFFSET ? LITERAL_CODE_SYMBOL_COUNT : SYMBOL_COUNT;

					gSortedKeys[rangeStart + GetSortedIndex(key, rangeStart, rangeEnd)] = key;
				}
			}

			// The first two threads build one code each
			const uint codeIndex = threadIndex;
			const uint codeSymbolOffset = threadIndex == LITERAL_CODE ? LITERAL_CODE_OFFSET : DISTANCE_CODE_OFFSET;
			const uint codeSymbolCount = threadIndex == LITERAL_CODE ? LITERAL_CODE_SYMBOL_COUNT : DISTANCE_CODE_SYMBOL_COUNT;
			if (codeIndex <= DISTANCE_CODE)
			{
				uint usedSymbolCount = 0u;
				for (symbolIndex = 0u; symbolIndex < codeSymbolCount; ++symbolIndex)
					usedSymbolCount += gSortKeys[codeSymbolOffset + symbolIndex] != 0u ? 1u : 0u;

				gUsedSymbolCounts[codeIndex] = usedSymbolCount;
			}

			GroupMemoryBarrierWithGroupSync();

			if (codeIndex <= DISTANCE_CODE)
			{
				BuildCodeLengths(codeIndex, codeSymbolOffset, codeSymbolCount, MAXIMUM_CODE_LENGTH);

				// A tile without matches still needs a distance code
				if (codeIndex == DISTANCE_CODE && gUsedSymbolCounts[DISTANCE_CODE] == 0u)
				{
					gCodeLengths[DISTANCE_CODE_OFFSET] = 1u;
					gLengthCounts[DISTANCE_CODE * LENGTH_COUNT_STRIDE + 1u] = 1u;
				}

				WriteCodes(codeIndex, codeSymbolOffset, codeSymbolCount, codesOffset + CODES_SYMBOLS + codeSymbolOffset);
			}

			#if FINAL_PASS
				GroupMemoryBarrierWithGroupSync();

				if (threadIndex == 0u)
					WriteHeader(codesOffset);
			#endif
		}
	};
};
