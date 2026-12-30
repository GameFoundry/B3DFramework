#include "$ENGINE$\GDeflate\GDeflateFormat.bslinc"

// Decompresses GDeflate tiles. One group per tile, and one thread per bit stream.
//
// Every thread decodes a symbol of its bit stream, and then the threads share what the others need to know: who needs another word of input,
// and how many bytes each symbol adds to the output. A match takes two rounds. The first has its length, which gives it a place in the output, and
// the second has its distance, after which its bytes are copied.
//
// The input can be damaged. Every read, write and loop has a limit, so a damaged tile fails without affecting anything else.
//
// Loops with a barrier directly after them do the same number of passes on all threads, even if some threads have nothing to do in the last ones.
// Otherwise the barrier doesn't work on NVIDIA GPUs with D3D12 (driver 621.47): threads that leave the loop early don't wait for the others.
// Other loops aren't affected, and don't follow this rule. In CopyMatch() it would make the shader a quarter slower.
//
// Inputs:
//   gSource       GDeflate streams.
//   gTiles        Location of each tile.
//
// Outputs:
//   gDestination  Decompressed tiles.
//   gStatus       For each tile, 0 if it was decompressed, or 1 if it is damaged.
//
// Follows the approach of GDeflate.hlsl in Microsoft's DirectStorage repository, with parts of it such as the search for the length of a code:
//
// SPDX-FileCopyrightText: Copyright (c) 2020, 2021, 2022 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-FileCopyrightText: Copyright (c) Microsoft Corporation. All rights reserved.
// SPDX-License-Identifier: Apache-2.0
//
// Licensed under the Apache License, Version 2.0 (the "License"); you may not use this file except in compliance with the License. You may obtain a
// copy of the License at http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
// WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the License for the specific language governing permissions and limitations
// under the License.
//
// Changed for B3D: written in BSL, validates its input, decodes one tile per group, shares data between threads with fewer barriers, and copies the
// matches of a round at the same time.
shader GDeflateDecode
{
	featureset = HighEnd;

	mixin GDeflateFormat;

	code
	{
		// Same as TileInformation in B3DGpuGDeflateDecoder.cpp
		struct Tile
		{
			uint StreamOffset; // Of the stream that has the tile, in bytes
			uint StreamByteCount;
			uint DestinationOffset; // Of the stream's first tile, in bytes
			uint DestinationByteCount; // Of all tiles of the stream
			uint TileIndex; // In the stream
		};

		StructuredBuffer<uint> gSource;
		StructuredBuffer<Tile> gTiles;
		RWStructuredBuffer<uint> gDestination;
		RWStructuredBuffer<uint> gStatus;

		// Start of a stream: identifier and number of tiles, tile size and uncompressed size of the last tile, then one word for each tile
		#define STREAM_HEADER_BYTE_COUNT 8u
		#define STREAM_ID 0xFB04u
		#define STREAM_TILE_COUNT_SHIFT 16u
		#define STREAM_TILE_SIZE_64_KIB 1u
		#define STREAM_LAST_TILE_SIZE_SHIFT 2u
		#define STREAM_SECOND_WORD_BIT_COUNT 20u // The rest is reserved

		// Limits for damaged tiles, far above what any encoder writes. They keep a tile from taking too long.
		#define MAXIMUM_COMPRESSED_TILE_SIZE (TILE_SIZE * 2u)
		#define MAXIMUM_BLOCK_COUNT 1024u

		// Arrays with an element for each code length have this many for each code. The header code takes the place of the literal code while it is used.
		#define LENGTHS_PER_CODE (MAXIMUM_CODE_LENGTH + 1u)

		// Code lengths are stored with 4 bits each
		#define CODE_LENGTHS_PER_WORD 8u
		#define CODE_LENGTHS_WORD_COUNT (SYMBOL_COUNT / CODE_LENGTHS_PER_WORD)
		#define EVERY_CODE_LENGTH 0x11111111u // Multiplied by a code length, gives a word full of it

		// Matches of at least this many bytes are copied by all threads together, one match at a time
		#define LONG_MATCH_LENGTH 64u

		// Masks with a bit for each stream, which ShareStreamMasks() creates together
		#define REFILL_MASK 0u // Streams that need another word
		#define INVALID_MASK 1u // Streams that found something invalid
		#define END_MASK 2u // Streams that read the end of the block
		#define MATCH_MASK 3u // Streams that read the length of a match
		#define PENDING_MASK 4u // Streams with a match that can't be copied yet, because it repeats bytes of another one
		#define MASK_COUNT 5u

		groupshared uint gStreamMasks[3u * MASK_COUNT]; // See ShareStreamMasks()
		groupshared uint gSharedValue;

		// Bytes that each symbol of a round adds to the output. While code lengths are read, the lower 16 bits have the number of lengths that a symbol
		// adds instead, and the upper 16 bits the length. Rounds take turns with the two halves.
		groupshared uint gOutputByteCounts[2u * STREAM_COUNT];

		// Matches of the previous round, by stream
		groupshared uint gMatchPositions[STREAM_COUNT];
		groupshared uint gMatchLengths[STREAM_COUNT];
		groupshared uint gMatchDistances[STREAM_COUNT];

		// Codes of the current block. Codes of the same length are consecutive numbers, in the order of their symbols, and shorter codes come first. See
		// DecodeSymbol() for how these are used. Index N of a code is for the length N + 1.
		groupshared uint gFirstCodes[2u * LENGTHS_PER_CODE]; // First code of each length, starting at the highest bit
		groupshared uint gFirstSymbolIndices[2u * LENGTHS_PER_CODE]; // Index of that code's symbol in gSymbols. The last one is the number of symbols.
		groupshared uint gSymbols[SYMBOL_COUNT]; // Symbols of each code in the order of their codes. Those of the distance code start at FIRST_DISTANCE_SYMBOL.
		groupshared uint gCodeLengthCounts[2u * LENGTHS_PER_CODE]; // Number of codes of each length
		groupshared uint gCodeLengths[CODE_LENGTHS_WORD_COUNT + 2u]; // Lengths of the literal code, followed by those of the distance code

		// State of the thread's stream. The next bit is the lowest one of sBitsLow. There are always at least 32 between rounds.
		static uint sStream;
		static uint sBitsLow;
		static uint sBitsHigh;
		static uint sBitCount;

		// State shared by all streams, with the same values on all threads
		static uint sNextSourceWord;
		static uint sSourceWordEnd;
		static uint sFirstDestinationWord; // Of the tile
		static uint sOutputByteCount; // Of the tile
		static uint sOutputPosition; // Number of bytes that have a place in the output so far
		static uint sStreamMasksIndex;

		bool IsInStreamMask(uint mask)
		{
			return ((mask >> sStream) & 1u) != 0u;
		}

		// Adds the thread's stream to one of the masks that the next call of ShareStreamMasks() returns
		void AddToStreamMask(uint maskIndex, bool value)
		{
			if (value)
				InterlockedOr(gStreamMasks[sStreamMasksIndex * MASK_COUNT + maskIndex], 1u << sStream);
		}

		// One mask for each of the kinds above
		struct StreamMasks
		{
			uint Refill;
			uint Invalid;
			uint End;
			uint Match;
			uint Pending;
		};

		// Returns the masks of the streams for which the threads called AddToStreamMask(). Also makes all earlier writes visible to the other threads.
		// All threads must call this together.
		StreamMasks ShareStreamMasks()
		{
			AllMemoryBarrierWithGroupSync();

			const uint firstMask = sStreamMasksIndex * MASK_COUNT;
			StreamMasks masks;
			masks.Refill = gStreamMasks[firstMask + REFILL_MASK];
			masks.Invalid = gStreamMasks[firstMask + INVALID_MASK];
			masks.End = gStreamMasks[firstMask + END_MASK];
			masks.Match = gStreamMasks[firstMask + MATCH_MASK];
			masks.Pending = gStreamMasks[firstMask + PENDING_MASK];

			// The masks can still be read by other threads, so clear the ones after the next instead
			if (sStream < MASK_COUNT)
				gStreamMasks[((sStreamMasksIndex + 2u) % 3u) * MASK_COUNT + sStream] = 0u;

			sStreamMasksIndex = (sStreamMasksIndex + 1u) % 3u;
			return masks;
		}

		// Removes up to 31 bits from the thread's stream
		void SkipBits(uint bitCount)
		{
			// Shifts by 32 bits have no effect, so the upper word is shifted by 32 - bitCount in two steps
			sBitsLow = (sBitsLow >> bitCount) | ((sBitsHigh << 1u) << (31u - bitCount));
			sBitsHigh >>= bitCount;
			sBitCount -= bitCount;
		}

		// Reads another word for every stream in the mask, which must have less than 32 bits. Returns false if the tile has no more words. All threads
		// must call this together.
		bool RefillStreams(uint streams)
		{
			if (IsInStreamMask(streams))
			{
				const uint wordIndex = sNextSourceWord + CountStreamsBefore(streams, sStream);
				if (wordIndex < sSourceWordEnd)
				{
					const uint word = gSource[wordIndex];
					sBitsLow |= word << sBitCount;
					sBitsHigh = word >> (32u - sBitCount);
				}

				sBitCount += 32u;
			}

			sNextSourceWord += countbits(streams);
			return sNextSourceWord <= sSourceWordEnd;
		}

		// Reads another word for every stream that needs it, like RefillStreams()
		bool EndRound()
		{
			AddToStreamMask(REFILL_MASK, sBitCount < 32u);
			return RefillStreams(ShareStreamMasks().Refill);
		}

		// Writes up to 4 bytes of the tile, which must all be in the same word. The word must be 0 there.
		void WriteOutputBytes(uint position, uint bytes, uint byteCount)
		{
			const uint wordIndex = sFirstDestinationWord + position / 4u;
			if (byteCount == 4u)
				gDestination[wordIndex] = bytes;
			else
			{
				const uint writtenBytes = GetLowestBits(bytes, byteCount * 8u);
				InterlockedOr(gDestination[wordIndex], writtenBytes << ((position % 4u) * 8u)); // Other threads can write the other bytes of the word
			}
		}

		// Returns the 4 bytes of the tile at any position, with the first one in the lowest bits
		uint LoadOutputBytes(uint position)
		{
			const uint wordIndex = position / 4u;
			const uint nextWordIndex = min(wordIndex + 1u, (sOutputByteCount - 1u) / 4u);
			const uint word = gDestination[sFirstDestinationWord + wordIndex];
			const uint nextWord = gDestination[sFirstDestinationWord + nextWordIndex];

			const uint skippedBitCount = (position % 4u) * 8u;
			return (word >> skippedBitCount) | ((nextWord << 1u) << (31u - skippedBitCount));
		}

		// Copies a word of a match that isn't longer than its distance, given the position of the word
		void CopyMatchWord(uint wordStart, uint writeStart, uint writeEnd, uint distance)
		{
			// Bytes that start in the middle of a source word continue in the next one. It is only loaded then, which is rare: most data has elements of 4,
			// 8 or 16 bytes, so its distances are multiples of 4.
			uint bytes;
			if (wordStart >= distance)
			{
				const uint sourceStart = wordStart - distance;
				const uint sourceWordIndex = sFirstDestinationWord + sourceStart / 4u;
				const uint skippedBitCount = (sourceStart % 4u) * 8u;

				bytes = gDestination[sourceWordIndex] >> skippedBitCount;
				if (skippedBitCount != 0u)
					bytes |= gDestination[sourceWordIndex + 1u] << (32u - skippedBitCount);
			}
			else // The first bytes would come from before the tile. They are also before the match, and aren't written.
				bytes = gDestination[sFirstDestinationWord] << ((distance - wordStart) * 8u);

			WriteOutputBytes(writeStart, bytes >> ((writeStart - wordStart) * 8u), writeEnd - writeStart);
		}

		// Copies a word of a match that is longer than its distance, which repeats the bytes before the match. Those of the match itself may not be written
		// yet, so this only reads the ones before it.
		void CopyRepeatingMatchWord(uint writeStart, uint writeEnd, uint position, uint distance)
		{
			const uint sourcePosition = position - distance;
			const uint sourceOffset = (writeStart - position) % distance;

			uint bytes;
			if (distance >= 4u)
			{
				bytes = LoadOutputBytes(sourcePosition + sourceOffset);

				const uint byteCountToRepetition = distance - sourceOffset;
				if (byteCountToRepetition < 4u)
					bytes = GetLowestBits(bytes, byteCountToRepetition * 8u) | (LoadOutputBytes(sourcePosition) << (byteCountToRepetition * 8u));
			}
			else
			{
				// The bytes repeat within the word. 1 or 2 of them are doubled until they fill it, so rotating it moves to any offset. 3 don't fill it, so the
				// first ones are added after the last instead.
				uint repeatedBytes = GetLowestBits(LoadOutputBytes(sourcePosition), distance * 8u);
				if (distance == 1u)
					repeatedBytes |= repeatedBytes << 8u;

				if (distance != 3u)
					repeatedBytes |= repeatedBytes << 16u;

				const uint skippedBitCount = sourceOffset * 8u;
				const uint repeatedBitCount = distance == 3u ? 24u : 32u;
				bytes = repeatedBytes;
				if (skippedBitCount != 0u)
					bytes = (repeatedBytes >> skippedBitCount) | (repeatedBytes << (repeatedBitCount - skippedBitCount));
				else if (distance == 3u)
					bytes |= repeatedBytes << 24u;
			}

			WriteOutputBytes(writeStart, bytes, writeEnd - writeStart);
		}

		// Copies the words of a match, starting with the one at @p firstWord and then every @p wordStep-th one. All bytes before the match that it repeats must
		// be written.
		void CopyMatch(uint position, uint length, uint distance, uint firstWord, uint wordStep)
		{
			const uint end = position + length;
			const uint matchStartWord = position / 4u;
			const uint wordCount = (end + 3u) / 4u - matchStartWord;

			for (uint wordOffset = 0u; wordOffset < wordCount; wordOffset += wordStep)
			{
				// Threads that copy a match together all do the last pass, but not all have a word there
				const uint wordStart = (matchStartWord + wordOffset + firstWord) * 4u;
				if (wordStart < end)
				{
					const uint writeStart = max(wordStart, position);
					const uint writeEnd = min(wordStart + 4u, end);
					if (length <= distance)
						CopyMatchWord(wordStart, writeStart, writeEnd, distance);
					else
						CopyRepeatingMatchWord(writeStart, writeEnd, position, distance);
				}
			}
		}

		// Returns true if a match can be copied by its thread, because all bytes that it repeats are before the first match that isn't copied yet, and so are
		// written. Long matches always wait, as all threads copy them together.
		bool CanCopyMatch(uint position, uint length, uint distance, uint firstPosition)
		{
			const uint sourceEnd = position - distance + min(length, distance);
			return length < LONG_MATCH_LENGTH && sourceEnd <= firstPosition;
		}

		// Copies the matches that had to wait, given the one of the thread's stream. All threads must call this together.
		void CopyPendingMatches(uint streams, uint position, uint length, uint distance)
		{
			bool isPending = IsInStreamMask(streams);
			uint pendingStreams = streams;

			// Every pass copies at least the first match
			[loop]
			while (pendingStreams != 0u)
			{
				const uint firstStream = firstbitlow(pendingStreams);
				const uint firstPosition = gMatchPositions[firstStream];
				const uint firstLength = gMatchLengths[firstStream];
				const uint firstDistance = gMatchDistances[firstStream];
				const bool isFirstLong = firstLength >= LONG_MATCH_LENGTH;

				const bool canCopy = isPending && CanCopyMatch(position, length, distance, firstPosition);
				if (canCopy || (isFirstLong && sStream == firstStream))
					isPending = false;

				AddToStreamMask(PENDING_MASK, isPending);
				pendingStreams = ShareStreamMasks().Pending; // Also makes the matches copied so far visible

				if (isFirstLong)
					CopyMatch(firstPosition, firstLength, firstDistance, sStream, STREAM_COUNT);

				if (canCopy)
					CopyMatch(position, length, distance, 0u, 1u);
			}
		}

		// Returns 8 code lengths, starting with the one of any symbol
		uint LoadCodeLengths(uint firstSymbol)
		{
			const uint wordIndex = firstSymbol / CODE_LENGTHS_PER_WORD;
			const uint skippedBitCount = (firstSymbol % CODE_LENGTHS_PER_WORD) * 4u;
			return (gCodeLengths[wordIndex] >> skippedBitCount) | ((gCodeLengths[wordIndex + 1u] << 1u) << (31u - skippedBitCount));
		}

		// Compares 8 symbols, starting with @p symbol, with a code length. Returns 4 bits for each of them, of which the lowest is set if the symbol has that
		// length. @p firstSymbol and @p symbolCount are the range of the code's symbols in gCodeLengths, and symbols after its end never match.
		uint FindSymbolsWithLength(uint firstSymbol, uint symbolCount, uint symbol, uint codeLength)
		{
			const uint codeLengths = LoadCodeLengths(firstSymbol + symbol);
			const uint differences = codeLengths ^ (codeLength * EVERY_CODE_LENGTH); // All 4 bits are 0 where the length is the same
			const uint differencesInLowestBit = differences | (differences >> 1u) | (differences >> 2u) | (differences >> 3u);
			const uint symbols = ~differencesInLowestBit & EVERY_CODE_LENGTH;

			const uint remainingSymbolCount = symbolCount - symbol;
			return remainingSymbolCount < CODE_LENGTHS_PER_WORD ? GetLowestBits(symbols, remainingSymbolCount * 4u) : symbols;
		}

		// Builds the literal code and the distance code from gCodeLengths. Returns false if the lengths need more codes than there are. All threads must
		// call this together.
		bool BuildCodes(uint literalSymbolCount)
		{
			// One thread for each length of each code. The lengths 0, for symbols that aren't used, have no codes.
			const uint code = sStream / LENGTHS_PER_CODE;
			const uint codeLength = sStream % LENGTHS_PER_CODE;
			const uint firstSymbol = code == LITERAL_CODE ? 0u : literalSymbolCount;
			const uint symbolCount = code == LITERAL_CODE ? literalSymbolCount : DISTANCE_CODE_SYMBOL_COUNT;

			uint codeCount = 0u;
			const uint largestSymbolCount = max(literalSymbolCount, DISTANCE_CODE_SYMBOL_COUNT);
			for (uint symbol = 0u; symbol < largestSymbolCount; symbol += CODE_LENGTHS_PER_WORD)
			{
				if (codeLength != 0u && symbol < symbolCount)
					codeCount += countbits(FindSymbolsWithLength(firstSymbol, symbolCount, symbol, codeLength));
			}

			gCodeLengthCounts[sStream] = codeCount;
			GroupMemoryBarrierWithGroupSync();

			// A code of length N takes up the space of 2^(15 - N) codes of the maximum length
			uint usedCodeSpace = 0u;
			uint firstSymbolIndex = 0u;
			for (uint otherLength = 1u; otherLength <= codeLength; ++otherLength)
			{
				const uint otherCodeCount = gCodeLengthCounts[code * LENGTHS_PER_CODE + otherLength];
				usedCodeSpace += otherCodeCount << (MAXIMUM_CODE_LENGTH - otherLength);
				if (otherLength != codeLength)
					firstSymbolIndex += otherCodeCount;
			}

			// The codes of the next length follow. If no space is left there are none, and no code is larger than this.
			const uint codeSpace = 1u << MAXIMUM_CODE_LENGTH;
			gFirstCodes[sStream] = usedCodeSpace < codeSpace ? usedCodeSpace << (32u - MAXIMUM_CODE_LENGTH) : 0xFFFFFFFFu;
			gFirstSymbolIndices[sStream] = firstSymbolIndex + codeCount;

			if (codeLength != 0u)
			{
				uint symbolIndex = (code == LITERAL_CODE ? 0u : FIRST_DISTANCE_SYMBOL) + firstSymbolIndex;
				for (uint symbol = 0u; symbol < symbolCount; symbol += CODE_LENGTHS_PER_WORD)
				{
					uint symbols = FindSymbolsWithLength(firstSymbol, symbolCount, symbol, codeLength);
					for (; symbols != 0u; symbols &= symbols - 1u) // Removes the lowest bit
						gSymbols[symbolIndex++] = symbol + firstbitlow(symbols) / 4u;
				}
			}

			AddToStreamMask(INVALID_MASK, usedCodeSpace > codeSpace);
			return ShareStreamMasks().Invalid == 0u;
		}

		struct DecodedSymbol
		{
			uint Symbol;
			uint CodeLength;
			bool IsValid; // False if the bits aren't a code
		};

		// Decodes the symbol at the start of the thread's stream
		DecodedSymbol DecodeSymbol(uint code)
		{
			// Codes start with their highest bit. Bit 31 isn't needed, and without it no value is as large as a first code of 0xFFFFFFFF.
			const uint codeBits = reversebits(GetLowestBits(sBitsLow, 31u));

			// The length is that of the last first code that isn't larger. Finds it with a binary search.
			const uint firstLength = code * LENGTHS_PER_CODE;
			uint lengthIndex = codeBits >= gFirstCodes[firstLength + 7u] ? 7u : 0u;
			if (codeBits >= gFirstCodes[firstLength + lengthIndex + 4u])
				lengthIndex += 4u;
			if (codeBits >= gFirstCodes[firstLength + lengthIndex + 2u])
				lengthIndex += 2u;
			if (codeBits >= gFirstCodes[firstLength + lengthIndex + 1u])
				lengthIndex += 1u;

			// Codes of the same length are consecutive, so the difference to the first one is also the distance of their symbols
			const uint codesAfterFirst = (codeBits - gFirstCodes[firstLength + lengthIndex]) >> (31u - lengthIndex);
			const uint symbolIndex = gFirstSymbolIndices[firstLength + lengthIndex] + codesAfterFirst;

			DecodedSymbol output;
			output.CodeLength = lengthIndex + 1u;
			output.IsValid = symbolIndex < gFirstSymbolIndices[firstLength + MAXIMUM_CODE_LENGTH];
			output.Symbol = gSymbols[(code == LITERAL_CODE ? 0u : FIRST_DISTANCE_SYMBOL) + (output.IsValid ? symbolIndex : 0u)];
			return output;
		}

		// Lengths and distances are stored as the symbol of a range, followed by extra bits that select a value in it. The encoder has the reverse of these
		// functions, GetLengthSlot() and GetDistanceSlot(), which explain the ranges.
		struct ValueRange
		{
			uint First;
			uint ExtraBitCount;
		};

		#define LENGTH_SLOT_COUNT 29u

		// Returns the range of a length symbol, with @p slot counted from the first one
		ValueRange GetLengthRange(uint slot)
		{
			ValueRange output;
			if (slot < 4u)
			{
				output.First = slot + 3u;
				output.ExtraBitCount = 0u;
			}
			else if (slot < LENGTH_SLOT_COUNT - 1u)
			{
				output.ExtraBitCount = slot / 4u - 1u;
				output.First = ((4u + slot % 4u) << output.ExtraBitCount) + 3u;
			}
			else // The last one has every length
			{
				output.First = 3u;
				output.ExtraBitCount = 16u;
			}

			return output;
		}

		// Returns the range of a distance symbol
		ValueRange GetDistanceRange(uint slot)
		{
			ValueRange output;
			output.First = slot + 1u;
			output.ExtraBitCount = 0u;

			if (slot >= 2u)
			{
				output.ExtraBitCount = slot / 2u - 1u;
				output.First = ((2u + slot % 2u) << output.ExtraBitCount) + 1u;
			}

			return output;
		}

		// Sets the lengths of the predefined codes, which are 8 for the first 144 symbols, 9 for the other literals, 7 up to symbol 279, 8 for the rest, and 5
		// for all distances. All threads must call this together.
		void SetPredefinedCodeLengths()
		{
			for (uint firstWord = 0u; firstWord < CODE_LENGTHS_WORD_COUNT; firstWord += STREAM_COUNT)
			{
				const uint wordIndex = firstWord + sStream;
				const uint symbol = wordIndex * CODE_LENGTHS_PER_WORD;

				uint codeLength = 8u;
				if (symbol >= FIRST_DISTANCE_SYMBOL)
					codeLength = 5u;
				else if (symbol >= END_OF_BLOCK_SYMBOL && symbol < 280u)
					codeLength = 7u;
				else if (symbol >= 144u && symbol < END_OF_BLOCK_SYMBOL)
					codeLength = 9u;

				if (wordIndex < CODE_LENGTHS_WORD_COUNT)
					gCodeLengths[wordIndex] = codeLength * EVERY_CODE_LENGTH;
			}

			GroupMemoryBarrierWithGroupSync();
		}

		void ClearCodeLengths()
		{
			GroupMemoryBarrierWithGroupSync();

			const uint wordCount = CODE_LENGTHS_WORD_COUNT + 2u;
			for (uint firstWord = 0u; firstWord < wordCount; firstWord += STREAM_COUNT)
			{
				if (firstWord + sStream < wordCount)
					gCodeLengths[firstWord + sStream] = 0u;
			}

			GroupMemoryBarrierWithGroupSync();
		}

		// Reads the lengths of the block's own codes. Returns false if they are invalid. All threads must call this together.
		bool ReadCodeLengths(uint literalSymbolCount, uint distanceSymbolCount, uint headerLengthCount)
		{
			ClearCodeLengths();

			if (sStream < headerLengthCount)
			{
				const uint symbol = kHeaderLengthOrder[sStream];
				const uint codeLength = GetLowestBits(sBitsLow, HEADER_CODE_LENGTH_BIT_COUNT);
				InterlockedOr(gCodeLengths[symbol / CODE_LENGTHS_PER_WORD], codeLength << ((symbol % CODE_LENGTHS_PER_WORD) * 4u));
				SkipBits(HEADER_CODE_LENGTH_BIT_COUNT);
			}

			if (!EndRound())
				return false;

			if (!BuildCodes(HEADER_CODE_SYMBOL_COUNT))
				return false;

			ClearCodeLengths();

			const uint codeLengthCount = literalSymbolCount + distanceSymbolCount;
			uint position = 0u; // Number of code lengths read
			uint lastCodeLength = 0u;
			uint roundIndex = 0u;

			[loop]
			while (position < codeLengthCount)
			{
				const DecodedSymbol decodedSymbol = DecodeSymbol(LITERAL_CODE);
				const uint symbol = decodedSymbol.Symbol;

				uint repeatCount = 1u;
				uint extraBitCount = 0u;
				if (symbol == REPEAT_PREVIOUS_SYMBOL)
				{
					repeatCount = REPEAT_PREVIOUS_MINIMUM;
					extraBitCount = 2u;
				}
				else if (symbol == REPEAT_ZERO_SHORT_SYMBOL)
				{
					repeatCount = REPEAT_ZERO_SHORT_MINIMUM;
					extraBitCount = 3u;
				}
				else if (symbol == REPEAT_ZERO_LONG_SYMBOL)
				{
					repeatCount = REPEAT_ZERO_LONG_MINIMUM;
					extraBitCount = 7u;
				}

				repeatCount += GetLowestBits(sBitsLow >> decodedSymbol.CodeLength, extraBitCount);
				const uint bitCount = decodedSymbol.CodeLength + extraBitCount;

				// Share the number of lengths, and the length above it. Threads that repeat the previous length don't know it yet.
				const uint firstSharedLength = (roundIndex % 2u) * STREAM_COUNT;
				const uint ownCodeLength = symbol < REPEAT_PREVIOUS_SYMBOL ? symbol : 0u;
				gOutputByteCounts[firstSharedLength + sStream] = repeatCount | (ownCodeLength << 16u);

				AddToStreamMask(REFILL_MASK, sBitCount - bitCount < 32u);
				AddToStreamMask(INVALID_MASK, !decodedSymbol.IsValid);
				AddToStreamMask(MATCH_MASK, symbol == REPEAT_PREVIOUS_SYMBOL);
				const StreamMasks masks = ShareStreamMasks();

				// Streams only read a symbol if those before them didn't already have the last code length
				uint activeStreams = 0u;
				uint streamPosition = 0u;
				uint nextPosition = position;
				uint streamCodeLength = 0u;
				[loop]
				for (uint otherStream = 0u; otherStream < STREAM_COUNT && nextPosition < codeLengthCount; ++otherStream)
				{
					const uint sharedLength = gOutputByteCounts[firstSharedLength + otherStream];
					const bool isRepeatingPrevious = ((masks.Match >> otherStream) & 1u) != 0u;
					if (!isRepeatingPrevious)
						lastCodeLength = sharedLength >> 16u;
					else if (nextPosition == 0u)
						return false;

					if (otherStream == sStream)
					{
						streamPosition = nextPosition;
						streamCodeLength = lastCodeLength;
					}

					activeStreams |= 1u << otherStream;
					nextPosition += sharedLength & 0xFFFFu;
				}

				if ((masks.Invalid & activeStreams) != 0u || nextPosition > codeLengthCount)
					return false;

				if (IsInStreamMask(activeStreams))
				{
					SkipBits(bitCount);

					// Only lengths of 0 repeat more than 6 times, and those are already set. So the others are in at most two words.
					if (streamCodeLength != 0u)
					{
						const uint wordIndex = streamPosition / CODE_LENGTHS_PER_WORD;
						const uint firstLengthInWord = streamPosition % CODE_LENGTHS_PER_WORD;
						const uint repeatedLengths = GetLowestBits(streamCodeLength * EVERY_CODE_LENGTH, repeatCount * 4u);

						InterlockedOr(gCodeLengths[wordIndex], repeatedLengths << (firstLengthInWord * 4u));
						if (firstLengthInWord + repeatCount > CODE_LENGTHS_PER_WORD)
							InterlockedOr(gCodeLengths[wordIndex + 1u], repeatedLengths >> ((CODE_LENGTHS_PER_WORD - firstLengthInWord) * 4u));
					}
				}

				if (!RefillStreams(masks.Refill & activeStreams))
					return false;

				position = nextPosition;
				++roundIndex;
			}

			GroupMemoryBarrierWithGroupSync();
			return true;
		}

		// Decompresses the symbols of a block. Returns false if they are invalid. All threads must call this together.
		bool DecodeSymbols()
		{
			uint matchStreams = 0u; // Streams that read the length of a match in the previous round
			uint firstMatchPosition = 0u; // Position of the first of those matches
			uint matchPosition = 0u;
			uint matchLength = 0u;
			uint roundIndex = 0u;
			bool isBlockDone = false;

			// Every round adds a byte, ends the block, or reads the distances of a round before it that added bytes. So the size of the tile limits
			// their number.
			[loop]
			while (!isBlockDone || matchStreams != 0u)
			{
				const bool isReadingDistance = IsInStreamMask(matchStreams);
				const DecodedSymbol decodedSymbol = DecodeSymbol(isReadingDistance ? DISTANCE_CODE : LITERAL_CODE);
				const uint symbol = decodedSymbol.Symbol;
				const bool isLiteral = !isReadingDistance && symbol < END_OF_BLOCK_SYMBOL;
				const bool isMatch = !isReadingDistance && symbol >= FIRST_LENGTH_SYMBOL;

				// The distance, or the number of bytes that the symbol adds to the output
				ValueRange range;
				range.First = isLiteral ? 1u : 0u;
				range.ExtraBitCount = 0u;
				if (isReadingDistance)
					range = GetDistanceRange(symbol);
				else if (isMatch)
					range = GetLengthRange(symbol - FIRST_LENGTH_SYMBOL);

				const uint value = range.First + GetLowestBits(sBitsLow >> decodedSymbol.CodeLength, range.ExtraBitCount);
				const uint bitCount = decodedSymbol.CodeLength + range.ExtraBitCount;

				const uint firstByteCount = (roundIndex % 2u) * STREAM_COUNT;
				bool isInvalid = !decodedSymbol.IsValid;
				if (isReadingDistance)
				{
					gMatchDistances[sStream] = value;
					isInvalid = isInvalid || value > matchPosition; // Starts before the tile
					AddToStreamMask(PENDING_MASK, !CanCopyMatch(matchPosition, matchLength, value, firstMatchPosition));
				}
				else
				{
					gOutputByteCounts[firstByteCount + sStream] = value;
					isInvalid = isInvalid || symbol >= FIRST_LENGTH_SYMBOL + LENGTH_SLOT_COUNT;
				}

				AddToStreamMask(REFILL_MASK, sBitCount - bitCount < 32u);
				AddToStreamMask(INVALID_MASK, isInvalid);
				AddToStreamMask(END_MASK, !isReadingDistance && symbol == END_OF_BLOCK_SYMBOL);
				AddToStreamMask(MATCH_MASK, isMatch);
				const StreamMasks masks = ShareStreamMasks();

				// Streams after the one with the end of the block haven't read a symbol, except for distances
				uint symbolStreams = 0u;
				if (!isBlockDone)
				{
					const uint endStreams = masks.End;
					const uint streamsUpToEnd = endStreams ^ (endStreams - 1u); // The lowest set bit and all below, or all bits if none is set
					symbolStreams = streamsUpToEnd & ~matchStreams;
					isBlockDone = endStreams != 0u;
				}

				const uint activeStreams = symbolStreams | matchStreams;
				if ((masks.Invalid & activeStreams) != 0u)
					return false;

				if (IsInStreamMask(activeStreams))
					SkipBits(bitCount);

				if (!RefillStreams(masks.Refill & activeStreams))
					return false;

				// Find the place of the symbol in the output. Literals add one byte.
				const uint newMatchStreams = symbolStreams & masks.Match;
				const uint literalStreams = symbolStreams & ~masks.Match & ~masks.End;
				uint position = sOutputPosition + CountStreamsBefore(literalStreams, sStream);
				uint nextOutputPosition = sOutputPosition + countbits(literalStreams);
				[loop]
				for (uint remainingStreams = newMatchStreams; remainingStreams != 0u; remainingStreams &= remainingStreams - 1u) // Removes the lowest bit
				{
					const uint otherStream = firstbitlow(remainingStreams);
					const uint otherLength = gOutputByteCounts[firstByteCount + otherStream];
					nextOutputPosition += otherLength;
					if (otherStream < sStream)
						position += otherLength;
				}

				if (nextOutputPosition > sOutputByteCount)
					return false;

				// Copy the matches of the previous round, now that all have their distance
				if (isReadingDistance && !IsInStreamMask(masks.Pending))
					CopyMatch(matchPosition, matchLength, value, 0u, 1u);

				CopyPendingMatches(masks.Pending, matchPosition, matchLength, value);

				if (IsInStreamMask(literalStreams))
					WriteOutputBytes(position, symbol, 1u);

				if (IsInStreamMask(newMatchStreams))
				{
					matchPosition = position;
					matchLength = value;
					gMatchPositions[sStream] = position;
					gMatchLengths[sStream] = value;
				}

				// Other threads can't read this from gMatchPositions before the next barrier. Only literals can come before the first match.
				if (newMatchStreams != 0u)
					firstMatchPosition = sOutputPosition + CountStreamsBefore(literalStreams, firstbitlow(newMatchStreams));

				matchStreams = newMatchStreams;
				sOutputPosition = nextOutputPosition;
				++roundIndex;
			}

			return true;
		}

		// Copies the bytes of a block that isn't compressed. Returns false if they don't fit. All threads must call this together.
		bool CopyUncompressedBytes(uint byteCount)
		{
			if (byteCount > sOutputByteCount - sOutputPosition)
				return false;

			[loop]
			for (uint firstByte = 0u; firstByte < byteCount; firstByte += STREAM_COUNT)
			{
				if (firstByte + sStream < byteCount)
				{
					WriteOutputBytes(sOutputPosition + firstByte + sStream, sBitsLow, 1u);
					SkipBits(8u);
				}

				if (!EndRound())
					return false;
			}

			sOutputPosition += byteCount;
			return true;
		}

		// Decompresses a tile. Returns false if it is damaged. All threads must call this together.
		bool DecodeTile(Tile tile)
		{
			// The stream must have the size that the caller expects
			const uint tileCount = (tile.DestinationByteCount + TILE_SIZE - 1u) / TILE_SIZE;
			const uint lastTileByteCount = tile.DestinationByteCount % TILE_SIZE; // Also stored as 0 if the tile has the full size
			const uint tilesOffset = STREAM_HEADER_BYTE_COUNT + tileCount * 4u;
			if (tile.StreamByteCount < tilesOffset)
				return false;

			const uint firstStreamWord = tile.StreamOffset / 4u;
			const uint expectedFirstWord = STREAM_ID | (tileCount << STREAM_TILE_COUNT_SHIFT);
			const uint expectedSecondWord = STREAM_TILE_SIZE_64_KIB | (lastTileByteCount << STREAM_LAST_TILE_SIZE_SHIFT);
			if (gSource[firstStreamWord] != expectedFirstWord || GetLowestBits(gSource[firstStreamWord + 1u], STREAM_SECOND_WORD_BIT_COUNT) != expectedSecondWord)
				return false;

			// The first entry of the tile table is the size of the last tile, and the others are the offsets of all tiles but the first
			const uint firstTableWord = firstStreamWord + STREAM_HEADER_BYTE_COUNT / 4u;
			const bool isLastTile = tile.TileIndex + 1u == tileCount;
			uint tileStart = 0u;
			if (tile.TileIndex != 0u)
				tileStart = gSource[firstTableWord + tile.TileIndex];

			uint tileEnd;
			if (isLastTile)
				tileEnd = tileStart + gSource[firstTableWord];
			else
				tileEnd = gSource[firstTableWord + tile.TileIndex + 1u];

			const uint minimumByteCount = STREAM_COUNT * 4u; // Each stream has a word to start with
			if (tileEnd < tileStart || tileEnd > tile.StreamByteCount - tilesOffset || (tileStart | tileEnd) % 4u != 0u)
				return false;

			if (tileEnd - tileStart < minimumByteCount || tileEnd - tileStart > MAXIMUM_COMPRESSED_TILE_SIZE)
				return false;

			const uint firstSourceWord = firstStreamWord + (tilesOffset + tileStart) / 4u;
			sSourceWordEnd = firstStreamWord + (tilesOffset + tileEnd) / 4u;
			sNextSourceWord = firstSourceWord + STREAM_COUNT;
			sBitsLow = gSource[firstSourceWord + sStream];
			sBitsHigh = 0u;
			sBitCount = 32u;

			sFirstDestinationWord = (tile.DestinationOffset + tile.TileIndex * TILE_SIZE) / 4u;
			sOutputByteCount = isLastTile && lastTileByteCount != 0u ? lastTileByteCount : TILE_SIZE;
			sOutputPosition = 0u;

			// Bytes are added to their word, so it must start with 0
			const uint outputWordCount = (sOutputByteCount + 3u) / 4u;
			for (uint firstWord = 0u; firstWord < outputWordCount; firstWord += STREAM_COUNT)
			{
				if (firstWord + sStream < outputWordCount)
					gDestination[sFirstDestinationWord + firstWord + sStream] = 0u;
			}

			bool isLastBlock = false;
			[loop]
			for (uint blockIndex = 0u; blockIndex < MAXIMUM_BLOCK_COUNT && !isLastBlock; ++blockIndex)
			{
				// The first stream has the start of the block
				if (sStream == 0u)
					gSharedValue = sBitsLow;

				AllMemoryBarrierWithGroupSync();
				const uint blockStart = gSharedValue;
				const uint blockType = (blockStart >> BLOCK_TYPE_SHIFT) & 3u;
				const uint blockBits = blockStart >> BLOCK_START_BIT_COUNT;
				isLastBlock = (blockStart & LAST_BLOCK_BIT) != 0u;

				if (sStream == 0u)
				{
					uint bitCount = BLOCK_START_BIT_COUNT;
					if (blockType == CUSTOM_CODES_BLOCK_TYPE)
						bitCount += HEADER_BITS_BIT_COUNT;
					else if (blockType == UNCOMPRESSED_BLOCK_TYPE)
						bitCount += UNCOMPRESSED_SIZE_BIT_COUNT;

					SkipBits(bitCount);
				}

				if (!EndRound())
					return false;

				bool isValid = false;
				if (blockType == UNCOMPRESSED_BLOCK_TYPE)
					isValid = CopyUncompressedBytes(GetLowestBits(blockBits, UNCOMPRESSED_SIZE_BIT_COUNT));
				else if (blockType == CUSTOM_CODES_BLOCK_TYPE || blockType == PREDEFINED_CODES_BLOCK_TYPE)
				{
					uint literalSymbolCount = FIRST_DISTANCE_SYMBOL;
					if (blockType == CUSTOM_CODES_BLOCK_TYPE)
					{
						literalSymbolCount = GetLowestBits(blockBits, LITERAL_LENGTHS_BIT_COUNT) + LITERAL_LENGTHS_MINIMUM;
						const uint distanceSymbolCount = GetLowestBits(blockBits >> DISTANCE_LENGTHS_SHIFT, DISTANCE_LENGTHS_BIT_COUNT) + DISTANCE_LENGTHS_MINIMUM;
						const uint headerLengthCount = GetLowestBits(blockBits >> HEADER_LENGTHS_SHIFT, HEADER_LENGTHS_BIT_COUNT) + HEADER_LENGTHS_MINIMUM;
						isValid = ReadCodeLengths(literalSymbolCount, distanceSymbolCount, headerLengthCount);
					}
					else
					{
						SetPredefinedCodeLengths();
						isValid = true;
					}

					// && would call the functions even for invalid codes
					if (isValid)
						isValid = BuildCodes(literalSymbolCount);

					if (isValid)
						isValid = DecodeSymbols();
				}

				if (!isValid)
					return false;
			}

			return isLastBlock && sOutputPosition == sOutputByteCount;
		}

		[numthreads(32, 1, 1)]
		void csmain(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
		{
			sStream = groupThreadId.x;
			sStreamMasksIndex = 0u;
			if (sStream < 3u * MASK_COUNT)
				gStreamMasks[sStream] = 0u;

			GroupMemoryBarrierWithGroupSync();

			const bool isDecoded = DecodeTile(gTiles[groupId.x]);
			if (sStream == 0u)
				gStatus[groupId.x] = isDecoded ? 0u : 1u;
		}
	};
};
