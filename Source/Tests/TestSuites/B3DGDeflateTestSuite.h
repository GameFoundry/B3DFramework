//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "Testing/B3DTestSuite.h"

namespace b3d
{
	/** Tests for the GDeflate encoder that runs on the GPU. Its streams are decompressed on the CPU. Does nothing without a real GPU backend. */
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

		/** Destroys the encoder right after starting to compress. The operations are complete when the destructor returns. */
		void TestDestroyWithActiveRequests();

		/** Compresses no data, which fails, and then other data, which doesn't. */
		void TestEmptyData();

		/**
		 * Compresses every file in the folder passed with --test.gdeflateFolder. Every stream decompresses to the original. Logs the total size,
		 * the speed and the hash of the compressed bytes. Does nothing without the parameter.
		 */
		void TestFolder();
	};
} // namespace b3d
