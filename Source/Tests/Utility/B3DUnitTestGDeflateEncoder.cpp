//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Utility/B3DUnitTestGDeflateEncoder.h"

#include "FileSystem/B3DDataStream.h"
#include "Math/B3DMath.h"

using namespace b3d;

namespace
{
	constexpr u32 kTileSize = 64 * 1024;
	constexpr u32 kBitStreamCount = 32;
	constexpr u32 kEndOfBlockSymbol = 256;
	constexpr u32 kFirstLengthSymbol = 257;
	constexpr u32 kMinimumMatchLength = 3;

	/** Shortest match length of every length symbol. The last symbol has 16 extra bits, enough for every length. */
	constexpr u32 kLengthBases[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 3 };
	constexpr u32 kLengthExtraBitCounts[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 16 };

	/** Longest match length of the symbols before the last one. */
	constexpr u32 kMaximumShortMatchLength = 258;

	/** Shortest distance of every distance symbol, and the number of extra bits that are added to it. */
	constexpr u32 kDistanceBases[32] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577, 32769, 49153 };
	constexpr u32 kDistanceExtraBitCounts[32] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14 };

	/** Writes the 32 bit streams that a tile is made of. Their words are mixed in the order in which a decoder needs them. */
	class BitWriter
	{
	public:
		explicit BitWriter(Vector<u32>& words)
			: mWords(words)
		{
			for(BitStream& bitStream : mBitStreams)
				AddWord(bitStream);
		}

		/** Writes up to 16 bits. Call EndValue() after the last write of every value. */
		void Write(u32 bitStreamIndex, u32 bits, u32 bitCount)
		{
			BitStream& bitStream = mBitStreams[bitStreamIndex];
			for(u32 bitIndex = 0; bitIndex < bitCount; ++bitIndex)
			{
				const u32 position = bitStream.BitCount++;
				mWords[bitStream.WordIndices[position / 32]] |= ((bits >> bitIndex) & 1) << (position % 32);
			}
		}

		/** Writes a Huffman code, which starts with its highest bit. */
		void WriteCode(u32 bitStreamIndex, u32 code, u32 bitCount)
		{
			for(u32 bitIndex = bitCount; bitIndex-- > 0;)
				Write(bitStreamIndex, code >> bitIndex, 1);
		}

		/** Adds a word to a bit stream if a decoder has less than 32 bits of it left. */
		void EndValue(u32 bitStreamIndex)
		{
			BitStream& bitStream = mBitStreams[bitStreamIndex];
			if((u32)bitStream.WordIndices.size() * 32 - bitStream.BitCount < 32)
				AddWord(bitStream);
		}

	private:
		struct BitStream
		{
			Vector<u32> WordIndices; /**< Index in mWords of every word of the bit stream. */
			u32 BitCount = 0; /**< Number of bits written. */
		};

		void AddWord(BitStream& bitStream)
		{
			bitStream.WordIndices.push_back((u32)mWords.size());
			mWords.push_back(0);
		}

		Vector<u32>& mWords;
		BitStream mBitStreams[kBitStreamCount];
	};

	/** Writes a literal, a length symbol or the end of the block with its predefined code. */
	void WriteSymbol(BitWriter& writer, u32 bitStreamIndex, u32 symbol)
	{
		if(symbol < 144)
			writer.WriteCode(bitStreamIndex, 0x30 + symbol, 8);
		else if(symbol < 256)
			writer.WriteCode(bitStreamIndex, 0x190 + symbol - 144, 9);
		else if(symbol < 280)
			writer.WriteCode(bitStreamIndex, symbol - 256, 7);
		else
			writer.WriteCode(bitStreamIndex, 0xC0 + symbol - 280, 8);
	}

	/** Returns the last symbol in @p bases whose value is at most @p value. The values must be sorted. */
	u32 FindSymbol(TArrayView<const u32> bases, u32 value)
	{
		return (u32)(std::upper_bound(bases.begin(), bases.end(), value) - bases.begin()) - 1;
	}
} // namespace

TAsyncOp<TShared<MemoryDataStream>> UnitTestGDeflateEncoder::CompressAsync(TArrayView<const u8> data)
{
	const u32 tileCount = (u32)Math::DivideAndRoundUp((u64)data.size(), (u64)kTileSize);
	B3D_ASSERT(tileCount > 0 && tileCount <= 0xFFFF);

	Vector<u32> words;
	Vector<u32> tileOffsets;
	for(u32 tileIndex = 0; tileIndex < tileCount; ++tileIndex)
	{
		const u64 tileStart = (u64)tileIndex * kTileSize;
		tileOffsets.push_back((u32)(words.size() * sizeof(u32)));

		Vector<u32> tileWords;
		CompressTile(TArrayView<const u8>(data.data() + tileStart, Math::Min((u64)data.size() - tileStart, (u64)kTileSize)), tileWords);
		words.insert(words.end(), tileWords.begin(), tileWords.end());
	}

	// The first entry holds the size of the last tile instead, as the offset of the first tile is always zero
	tileOffsets[0] = (u32)(words.size() * sizeof(u32)) - tileOffsets.back();

	const u32 lastTileByteCount = (u32)(data.size() % kTileSize);
	const u32 header[2] = { 0xFB04u | (tileCount << 16), 1u | (lastTileByteCount << 2) };

	const TShared<MemoryDataStream> stream = B3DMakeShared<MemoryDataStream>();
	stream->Write(header, sizeof(header));
	stream->Write(tileOffsets.data(), tileOffsets.size() * sizeof(u32));
	stream->Write(words.data(), words.size() * sizeof(u32));
	stream->Seek(0);

	TAsyncOp<TShared<MemoryDataStream>> operation;
	operation.CompleteOperation(stream);
	return operation;
}

void UnitTestGDeflateEncoder::CompressTile(TArrayView<const u8> data, Vector<u32>& outWords)
{
	/** Literal if the distance is 0, otherwise a match. */
	struct Token
	{
		Token(u32 value, u32 distance)
			: Value(value), Distance(distance)
		{ }

		u32 Value; /**< Symbol of a literal, or length of a match. */
		u32 Distance;
	};

	// Greedy search: take the longest match with the last position that had the same three bytes, and continue after it
	Vector<Token> tokens;
	UnorderedMap<u32, u32> lastPositions;
	const u32 byteCount = (u32)data.size();
	for(u32 position = 0; position < byteCount;)
	{
		u32 matchLength = 0;
		u32 matchDistance = 0;
		if(position + kMinimumMatchLength <= byteCount)
		{
			const u32 key = data[position] | (data[position + 1] << 8) | (data[position + 2] << 16);
			if(const auto found = lastPositions.find(key); found != lastPositions.end())
			{
				matchDistance = position - found->second;
				while(position + matchLength < byteCount && data[position + matchLength] == data[position + matchLength - matchDistance])
					++matchLength;
			}

			lastPositions[key] = position;
		}

		if(matchLength > 0)
		{
			tokens.emplace_back(matchLength, matchDistance);
			position += matchLength;
		}
		else
		{
			tokens.emplace_back(data[position], 0);
			++position;
		}
	}

	tokens.emplace_back(kEndOfBlockSymbol, 0);

	BitWriter writer(outWords);
	writer.Write(0, 1, 1); // Last block
	writer.Write(0, 1, 2); // Predefined codes
	writer.EndValue(0);

	// The bit streams take turns. One that wrote a match's length writes its distance on its next turn.
	u32 pendingDistances[kBitStreamCount] = {};
	u32 pendingDistanceCount = 0;
	for(u32 tokenIndex = 0, bitStreamIndex = 0; tokenIndex < (u32)tokens.size() || pendingDistanceCount > 0; bitStreamIndex = (bitStreamIndex + 1) % kBitStreamCount)
	{
		if(u32& distance = pendingDistances[bitStreamIndex]; distance > 0)
		{
			const u32 symbol = FindSymbol(TArrayView<const u32>(kDistanceBases, std::size(kDistanceBases)), distance);
			writer.WriteCode(bitStreamIndex, symbol, 5);
			writer.Write(bitStreamIndex, distance - kDistanceBases[symbol], kDistanceExtraBitCounts[symbol]);
			writer.EndValue(bitStreamIndex);

			distance = 0;
			--pendingDistanceCount;
		}
		else if(tokenIndex < (u32)tokens.size())
		{
			const Token& token = tokens[tokenIndex++];
			if(token.Distance == 0)
				WriteSymbol(writer, bitStreamIndex, token.Value);
			else
			{
				constexpr u32 kLongLengthIndex = (u32)std::size(kLengthBases) - 1;
				const u32 lengthIndex = token.Value <= kMaximumShortMatchLength ? FindSymbol(TArrayView<const u32>(kLengthBases, kLongLengthIndex), token.Value) : kLongLengthIndex;
				WriteSymbol(writer, bitStreamIndex, kFirstLengthSymbol + lengthIndex);
				writer.Write(bitStreamIndex, token.Value - kLengthBases[lengthIndex], kLengthExtraBitCounts[lengthIndex]);

				pendingDistances[bitStreamIndex] = token.Distance;
				++pendingDistanceCount;
			}

			writer.EndValue(bitStreamIndex);
		}
	}
}
