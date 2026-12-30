//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Utility/B3DUnitTestGDeflateDecoder.h"

#include "Math/B3DMath.h"

using namespace b3d;

namespace
{
	constexpr u32 kBitStreamCount = 32;
	constexpr u32 kEndOfBlockSymbol = 256;
	constexpr u32 kFirstLengthSymbol = 257;
	constexpr u32 kMaximumLiteralCodeCount = 288;
	constexpr u32 kMaximumDistanceCodeCount = 32;

	/** Shortest match length of every length symbol, and the number of extra bits that are added to it. */
	constexpr u32 kLengthBases[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 3 };
	constexpr u32 kLengthExtraBitCounts[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 16 };

	/** Shortest distance of every distance symbol, and the number of extra bits that are added to it. */
	constexpr u32 kDistanceBases[32] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577, 32769, 49153 };
	constexpr u32 kDistanceExtraBitCounts[32] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14 };

	/** Order in which a block header has the lengths of the code that compresses the other code lengths. */
	constexpr u32 kHeaderLengthOrder[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };

	u32 ReadU32(const u8* data)
	{
		u32 value;
		memcpy(&value, data, sizeof(value));
		return value;
	}
} // namespace

UnitTestGDeflateDecoder::BitReader::BitReader(TArrayView<const u8> tile)
	: mTile(tile)
{
	for(u32 bitStreamIndex = 0; bitStreamIndex < kBitStreamCount; ++bitStreamIndex)
		EndValue(bitStreamIndex);
}

u32 UnitTestGDeflateDecoder::BitReader::Read(u32 bitStreamIndex, u32 bitCount)
{
	const u32 value = (u32)(mBits[bitStreamIndex] & ((1ull << bitCount) - 1));
	mBits[bitStreamIndex] >>= bitCount;
	mBitCounts[bitStreamIndex] -= bitCount;
	return value;
}

void UnitTestGDeflateDecoder::BitReader::EndValue(u32 bitStreamIndex)
{
	if(mBitCounts[bitStreamIndex] >= 32)
		return;

	if(mNextWordOffset + sizeof(u32) <= mTile.size())
	{
		mBits[bitStreamIndex] |= (u64)ReadU32(mTile.data() + mNextWordOffset) << mBitCounts[bitStreamIndex];
		mNextWordOffset += sizeof(u32);
	}
	else
		mIsValid = false;

	mBitCounts[bitStreamIndex] += 32;
}

bool UnitTestGDeflateDecoder::HuffmanCode::TryBuild(TArrayView<const u8> codeLengths)
{
	mSortedSymbols.clear();
	mLengthCounts[0] = 0;

	u32 availableCodeCount = 1;
	for(u32 codeLength = 1; codeLength < 16; ++codeLength)
	{
		mLengthCounts[codeLength] = 0;
		for(u32 symbol = 0; symbol < (u32)codeLengths.size(); ++symbol)
		{
			if(codeLengths[symbol] == codeLength)
			{
				mSortedSymbols.push_back(symbol);
				++mLengthCounts[codeLength];
			}
		}

		availableCodeCount *= 2;
		if(mLengthCounts[codeLength] > availableCodeCount)
			return false;

		availableCodeCount -= mLengthCounts[codeLength];
	}

	return true;
}

u32 UnitTestGDeflateDecoder::HuffmanCode::ReadSymbol(BitReader& reader, u32 bitStreamIndex) const
{
	u32 code = 0;
	u32 firstCode = 0;
	u32 firstSymbolIndex = 0;
	for(u32 codeLength = 1; codeLength < 16; ++codeLength)
	{
		code = (code << 1) | reader.Read(bitStreamIndex, 1);
		firstCode <<= 1;

		if(code - firstCode < mLengthCounts[codeLength])
			return mSortedSymbols[firstSymbolIndex + code - firstCode];

		firstSymbolIndex += mLengthCounts[codeLength];
		firstCode += mLengthCounts[codeLength];
	}

	return kInvalidSymbol;
}

bool UnitTestGDeflateDecoder::TryGetTiles(TArrayView<const u8> stream, Vector<TArrayView<const u8>>& outTiles, u64& outUncompressedByteCount)
{
	constexpr u32 kHeaderByteCount = 8;
	if(stream.size() < kHeaderByteCount)
		return false;

	const u32 firstHeaderWord = ReadU32(stream.data());
	const u32 secondHeaderWord = ReadU32(stream.data() + 4);
	const u32 tileCount = firstHeaderWord >> 16;
	const u32 lastTileByteCount = (secondHeaderWord >> 2) & 0x3FFFF;

	const bool hasValidId = (firstHeaderWord & 0xFFFF) == 0xFB04;
	const bool hasValidTileSize = (secondHeaderWord & 3) == 1 && lastTileByteCount < kTileSize;
	const u64 dataOffset = kHeaderByteCount + (u64)tileCount * sizeof(u32);
	if(!hasValidId || !hasValidTileSize || (secondHeaderWord >> 20) != 0 || tileCount == 0 || stream.size() < dataOffset)
		return false;

	outUncompressedByteCount = (u64)tileCount * kTileSize - (lastTileByteCount != 0 ? kTileSize - lastTileByteCount : 0);
	outTiles.clear();

	// The first entry is the size of the last tile, and the others are the offsets of all tiles but the first
	u64 tileOffset = 0;
	for(u32 tileIndex = 0; tileIndex < tileCount; ++tileIndex)
	{
		const bool isLastTile = tileIndex + 1 == tileCount;
		const u64 tileEnd = isLastTile ? tileOffset + ReadU32(stream.data() + kHeaderByteCount) : ReadU32(stream.data() + kHeaderByteCount + (tileIndex + 1) * sizeof(u32));
		if(tileEnd <= tileOffset || dataOffset + tileEnd > stream.size())
			return false;

		outTiles.emplace_back(stream.data() + dataOffset + tileOffset, tileEnd - tileOffset);
		tileOffset = tileEnd;
	}

	return dataOffset + tileOffset == stream.size();
}

bool UnitTestGDeflateDecoder::TryDecompress(TArrayView<const u8> stream, Vector<u8>& outData)
{
	outData.clear();

	Vector<TArrayView<const u8>> tiles;
	u64 uncompressedByteCount = 0;
	if(!TryGetTiles(stream, tiles, uncompressedByteCount))
		return false;

	outData.reserve(uncompressedByteCount);
	for(const TArrayView<const u8>& tile : tiles)
	{
		const u32 tileByteCount = (u32)Math::Min(uncompressedByteCount - outData.size(), (u64)kTileSize);
		if(!TryDecompressTile(tile, tileByteCount, outData))
			return false;
	}

	return true;
}

bool UnitTestGDeflateDecoder::TryReadCodeLengths(BitReader& reader, Vector<u8>& outLiteralCodeLengths, Vector<u8>& outDistanceCodeLengths)
{
	const u32 literalCodeCount = reader.Read(0, 5) + 257;
	const u32 distanceCodeCount = reader.Read(0, 5) + 1;
	const u32 headerCodeCount = reader.Read(0, 4) + 4;
	reader.EndValue(0);

	u8 headerCodeLengths[19] = {};
	for(u32 index = 0; index < headerCodeCount; ++index)
	{
		headerCodeLengths[kHeaderLengthOrder[index]] = (u8)reader.Read(index % kBitStreamCount, 3);
		reader.EndValue(index % kBitStreamCount);
	}

	HuffmanCode headerCode;
	if(!headerCode.TryBuild(TArrayView<const u8>(headerCodeLengths, 19)))
		return false;

	u8 codeLengths[kMaximumLiteralCodeCount + kMaximumDistanceCodeCount] = {};
	const u32 codeLengthCount = literalCodeCount + distanceCodeCount;
	u32 codeLengthIndex = 0;
	for(u32 itemIndex = 0; codeLengthIndex < codeLengthCount; ++itemIndex)
	{
		const u32 bitStreamIndex = itemIndex % kBitStreamCount;
		const u32 symbol = headerCode.ReadSymbol(reader, bitStreamIndex);
		if(symbol == HuffmanCode::kInvalidSymbol || !reader.IsValid())
			return false;

		u32 repeatCount = 1;
		u8 codeLength = 0;
		if(symbol < 16)
			codeLength = (u8)symbol;
		else if(symbol == 16)
		{
			if(codeLengthIndex == 0)
				return false;

			repeatCount = 3 + reader.Read(bitStreamIndex, 2);
			codeLength = codeLengths[codeLengthIndex - 1];
		}
		else if(symbol == 17)
			repeatCount = 3 + reader.Read(bitStreamIndex, 3);
		else
			repeatCount = 11 + reader.Read(bitStreamIndex, 7);

		reader.EndValue(bitStreamIndex);

		if(codeLengthIndex + repeatCount > codeLengthCount)
			return false;

		for(u32 repeatIndex = 0; repeatIndex < repeatCount; ++repeatIndex)
			codeLengths[codeLengthIndex++] = codeLength;
	}

	outLiteralCodeLengths.assign(codeLengths, codeLengths + literalCodeCount);
	outDistanceCodeLengths.assign(codeLengths + literalCodeCount, codeLengths + codeLengthCount);
	return true;
}

bool UnitTestGDeflateDecoder::TryDecompressTile(TArrayView<const u8> tile, u32 uncompressedByteCount, Vector<u8>& outData)
{
	const u64 tileStart = outData.size();
	const u64 tileEnd = tileStart + uncompressedByteCount;
	BitReader reader(tile);

	bool isLastBlock = false;
	while(!isLastBlock)
	{
		// Without this, a tile that ends too early never has a last block, as the missing words are read as empty blocks
		if(!reader.IsValid())
			return false;

		isLastBlock = reader.Read(0, 1) != 0;
		const u32 blockType = reader.Read(0, 2);
		reader.EndValue(0);

		if(blockType == 0) // Not compressed
		{
			const u32 blockByteCount = reader.Read(0, 16);
			reader.EndValue(0);

			if(outData.size() + blockByteCount > tileEnd)
				return false;

			for(u32 byteIndex = 0; byteIndex < blockByteCount; ++byteIndex)
			{
				outData.push_back((u8)reader.Read(byteIndex % kBitStreamCount, 8));
				reader.EndValue(byteIndex % kBitStreamCount);
			}

			continue;
		}

		Vector<u8> literalCodeLengths;
		Vector<u8> distanceCodeLengths;
		if(blockType == 1) // Predefined codes
		{
			literalCodeLengths.assign(kMaximumLiteralCodeCount, 8);
			std::fill(literalCodeLengths.begin() + 144, literalCodeLengths.begin() + 256, (u8)9);
			std::fill(literalCodeLengths.begin() + 256, literalCodeLengths.begin() + 280, (u8)7);
			distanceCodeLengths.assign(kMaximumDistanceCodeCount, 5);
		}
		else if(blockType != 2 || !TryReadCodeLengths(reader, literalCodeLengths, distanceCodeLengths))
			return false;

		HuffmanCode literalCode;
		HuffmanCode distanceCode;
		if(!literalCode.TryBuild(TArrayView<const u8>(literalCodeLengths.data(), literalCodeLengths.size())) || !distanceCode.TryBuild(TArrayView<const u8>(distanceCodeLengths.data(), distanceCodeLengths.size())))
			return false;

		// The bit streams take turns. One that read a match's length reads its distance on its next turn, and the match is copied then. Bytes of
		// matches that aren't copied yet can't be used by other matches, but they already have their place in the output.
		struct PendingMatch
		{
			u64 Offset = 0;
			u32 Length = 0; /**< 0 if there is none. */
		};

		PendingMatch pendingMatches[kBitStreamCount];
		u32 pendingMatchCount = 0;
		bool isBlockDone = false;
		while(!isBlockDone || pendingMatchCount > 0)
		{
			for(u32 bitStreamIndex = 0; bitStreamIndex < kBitStreamCount; ++bitStreamIndex)
			{
				PendingMatch& pendingMatch = pendingMatches[bitStreamIndex];
				if(pendingMatch.Length > 0)
				{
					const u32 symbol = distanceCode.ReadSymbol(reader, bitStreamIndex);
					if(symbol == HuffmanCode::kInvalidSymbol)
						return false;

					const u32 distance = kDistanceBases[symbol] + reader.Read(bitStreamIndex, kDistanceExtraBitCounts[symbol]);
					reader.EndValue(bitStreamIndex);

					if(distance > pendingMatch.Offset - tileStart)
						return false;

					for(u32 byteIndex = 0; byteIndex < pendingMatch.Length; ++byteIndex)
						outData[pendingMatch.Offset + byteIndex] = outData[pendingMatch.Offset + byteIndex - distance];

					pendingMatch.Length = 0;
					--pendingMatchCount;
				}
				else if(!isBlockDone)
				{
					const u32 symbol = literalCode.ReadSymbol(reader, bitStreamIndex);
					if(symbol < kEndOfBlockSymbol)
						outData.push_back((u8)symbol);
					else if(symbol == kEndOfBlockSymbol)
						isBlockDone = true;
					else if(symbol - kFirstLengthSymbol < 29)
					{
						const u32 lengthIndex = symbol - kFirstLengthSymbol;
						pendingMatch.Offset = outData.size();
						pendingMatch.Length = kLengthBases[lengthIndex] + reader.Read(bitStreamIndex, kLengthExtraBitCounts[lengthIndex]);
						++pendingMatchCount;

						outData.resize(outData.size() + pendingMatch.Length);
					}
					else
						return false;

					reader.EndValue(bitStreamIndex);

					if(outData.size() > tileEnd)
						return false;
				}
			}

			if(!reader.IsValid())
				return false;
		}
	}

	return reader.IsValid() && reader.IsAtEnd() && outData.size() == tileEnd;
}
