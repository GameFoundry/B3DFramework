//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Utility/B3DTArrayView.h"

namespace b3d
{
	/** Decompresses GDeflate streams on the CPU. Favors simple code over speed, and shares none of it with encoders. */
	class UnitTestGDeflateDecoder
	{
	public:
		/** Uncompressed size of every tile of a stream but the last, in bytes. */
		static constexpr u32 kTileSize = 64 * 1024;

		/** Finds the tiles of a stream. Returns false if its header or tile offsets are invalid. */
		static bool TryGetTiles(TArrayView<const u8> stream, Vector<TArrayView<const u8>>& outTiles, u64& outUncompressedByteCount);

		/** Decompresses a stream. Returns false if it is invalid. */
		static bool TryDecompress(TArrayView<const u8> stream, Vector<u8>& outData);

	private:
		/** Reads the 32 bit streams that a tile is made of. Their words are mixed in the order in which they are needed. */
		class BitReader
		{
		public:
			explicit BitReader(TArrayView<const u8> tile);

			/** Reads up to 16 bits. Call EndValue() after the last read of every value. */
			u32 Read(u32 bitStreamIndex, u32 bitCount);

			/** Refills a bit stream that has less than 32 bits left. */
			void EndValue(u32 bitStreamIndex);

			/** Returns false if more words were needed than the tile has. */
			bool IsValid() const { return mIsValid; }

			/** Returns true if every word of the tile was used. */
			bool IsAtEnd() const { return mNextWordOffset == mTile.size(); }

		private:
			TArrayView<const u8> mTile;
			u64 mNextWordOffset = 0;
			u64 mBits[32] = {};
			u32 mBitCounts[32] = {};
			bool mIsValid = true;
		};

		/** Canonical Huffman code. */
		class HuffmanCode
		{
		public:
			static constexpr u32 kInvalidSymbol = ~0u;

			/** Builds the code from the length of every symbol's code. Returns false if the lengths need more codes than there are. */
			bool TryBuild(TArrayView<const u8> codeLengths);

			/** Reads a symbol. Returns kInvalidSymbol if the next bits aren't a code. */
			u32 ReadSymbol(BitReader& reader, u32 bitStreamIndex) const;

		private:
			u32 mLengthCounts[16] = {}; /**< Number of codes of each length. */
			Vector<u32> mSortedSymbols; /**< Symbols in the order of their codes. */
		};

		/** Reads the lengths of the Huffman codes of a block that doesn't use the predefined ones. Returns false if they are invalid. */
		static bool TryReadCodeLengths(BitReader& reader, Vector<u8>& outLiteralCodeLengths, Vector<u8>& outDistanceCodeLengths);

		/** Decompresses one tile, and adds its bytes to @p outData. */
		static bool TryDecompressTile(TArrayView<const u8> tile, u32 uncompressedByteCount, Vector<u8>& outData);
	};
} // namespace b3d
