//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Threading/B3DAsyncOp.h"
#include "Utility/B3DTArrayView.h"

namespace b3d
{
	/** @addtogroup Resources
	 *  @{
	 */

	/** Versions of all encoders, see IGDeflateEncoder::GetVersion(). They can be stored in files, so never change or reuse a number. */
	enum class GDeflateEncoderVersion : u32
	{
		Gpu1 = 1 /**< GpuGDeflateEncoder. */
	};

	/** Compresses memory into GDeflate streams, which GPUs can decompress. */
	class IGDeflateEncoder
	{
	public:
		virtual ~IGDeflateEncoder() = default;

		/**
		 * Returns a number that changes whenever the encoder would create other bytes from the same data. Two encoders that create different
		 * bytes never return the same number, see GDeflateEncoderVersion.
		 */
		virtual u32 GetVersion() const = 0;

		/**
		 * Starts compressing @p data into one whole GDeflate stream, and returns without waiting for the result.
		 *
		 * Several calls may be compressed together, so start as many as memory allows before waiting for the first. The operation can complete
		 * on any thread, or before this method returns. Don't wait for it on the render thread, as compressing may need it. 
		 *
		 * @param	data	Data to compress. Must hold at least one byte, and at most 65535 * 64 KiB, which is 64 KiB less than 4 GiB. Keep it
		 *					valid and unchanged until the operation completes.
		 * @return			Operation that completes with the stream, or with null if compression failed, which is logged.
		 *
		 * @note	Thread safe.
		 */
		virtual TAsyncOp<TShared<MemoryDataStream>> CompressAsync(TArrayView<const u8> data) = 0;
	};

	/** @} */
} // namespace b3d
