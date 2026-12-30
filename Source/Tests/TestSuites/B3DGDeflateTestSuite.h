//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "Testing/B3DTestSuite.h"

namespace b3d
{
	/**
	 * Tests for GDeflate encoders and decoders. Streams of the encoders are also decompressed on the CPU. Tests of the encoder and the decoder that run
	 * on the GPU do nothing without a real GPU backend.
	 */
	class GDeflateTestSuite : public TestSuite
	{
	public:
		GDeflateTestSuite();

	private:
		/**
		 * Compresses text, repeated and constant data, and sizes around those of a word, a tile and a batch. Every stream decompresses to the
		 * original. The compressed bytes have a known hash, so they are the same on every GPU and backend.
		 */
		void TestCompress();

		/** Compresses random data, alone and between tiles that do get smaller. The streams are at most slightly larger than the data. */
		void TestIncompressibleData();

		/** Compresses data from several threads at once. Each stream has the same bytes as when the data is compressed alone. */
		void TestConcurrentRequests();

		/** Compresses the same few blocks many times at once, so batches grow to hundreds of tiles. Batches of every size create the same bytes. */
		void TestManyRequests();

		/** Destroys the encoder right after starting to compress. The operations are complete when the destructor returns. */
		void TestDestroyWithActiveRequests();

		/** Compresses no data, which fails, and then other data, which doesn't. */
		void TestEmptyData();

		/** Compresses with the encoder that tests use without a GPU. Its streams decompress to the original, and text gets at least 10% smaller. */
		void TestCpuEncoder();

		/**
		 * Decompresses streams of several encoders on the GPU at once: with own, predefined and no Huffman codes, short and long matches, and sizes
		 * around those of a word and a tile. The results are the same as the original, and memory between them is unchanged.
		 */
		void TestGpuDecoder();

		/**
		 * Decompresses damaged streams on the GPU: with changed bytes, cut off, and with other sizes. Memory outside of their regions is unchanged.
		 * The GPU accepts every tile that the decoder of the tests accepts, with the same result.
		 */
		void TestGpuDecoderDamagedStreams();

		/** Records decompression with invalid regions and buffers, which fails without recording anything. */
		void TestGpuDecoderInvalidArguments();

		/**
		 * Compresses every file in the folder passed with --test.gdeflateFolder. Every stream decompresses to the original, on the CPU and the GPU.
		 * Logs the total size, the speed and the hash of the compressed bytes. Does nothing without the parameter.
		 */
		void TestFolder();

		/**
		 * Decompresses every stream in the folder passed with --test.gdeflateStreamFolder on the GPU. The results are the same as on the CPU. Logs the
		 * speed. Does nothing without the parameter.
		 */
		void TestStreamFolder();
	};
} // namespace b3d
