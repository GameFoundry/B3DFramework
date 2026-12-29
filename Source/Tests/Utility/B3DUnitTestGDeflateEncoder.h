//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "Resources/B3DGDeflateEncoder.h"

namespace b3d
{
	/**
	 * Compresses GDeflate streams on the CPU, so tests can use an encoder without a GPU. Favors simple code over speed and size: it uses the first
	 * match it finds, and the predefined Huffman codes.
	 *
	 * Streams have parts that those of GpuGDeflateEncoder never have, such as matches longer than 63 bytes and blocks with predefined codes.
	 */
	class UnitTestGDeflateEncoder final : public IGDeflateEncoder
	{
	public:
		/** Not in GDeflateEncoderVersion, as streams of this encoder are never stored. */
		u32 GetVersion() const override { return ~0u; }

		/** Compresses on the calling thread, and returns a completed operation. */
		TAsyncOp<TShared<MemoryDataStream>> CompressAsync(TArrayView<const u8> data) override;

	private:
		/** Compresses a tile, and adds its words to @p outWords. */
		static void CompressTile(TArrayView<const u8> data, Vector<u32>& outWords);
	};
} // namespace b3d
