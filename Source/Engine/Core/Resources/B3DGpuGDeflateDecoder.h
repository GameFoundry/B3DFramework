//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Utility/B3DTArrayView.h"

namespace b3d
{
	class GpuWorkContext;

	namespace render
	{
		class GpuBuffer;
		class GpuCommandBuffer;
	}

	/** @addtogroup Resources-Internal
	 *  @{
	 */

	/** Location of a GDeflate stream, and of the memory it is decompressed to. */
	struct GDeflateDecodeRegion
	{
		GDeflateDecodeRegion() = default;

		GDeflateDecodeRegion(u32 streamOffset, u32 streamByteCount, u32 destinationOffset, u32 destinationByteCount)
			: StreamOffset(streamOffset), StreamByteCount(streamByteCount), DestinationOffset(destinationOffset), DestinationByteCount(destinationByteCount)
		{ }

		u32 StreamOffset = 0; /**< Offset in the source buffer, in bytes. Must be a multiple of 4. */
		u32 StreamByteCount = 0;
		u32 DestinationOffset = 0; /**< Offset in the destination buffer, in bytes. Must be a multiple of 4. */
		u32 DestinationByteCount = 0; /**< Size of the decompressed data. Memory up to the next multiple of 4 bytes is overwritten. */
	};

	/** Decompresses GDeflate streams with a compute shader. */
	class GpuGDeflateDecoder
	{
	public:
		/** Maximum number of tiles that can be recorded at once. */
		static constexpr u32 kMaximumTileCount = 0xFFFF;

		/**
		 * Records the decompression of GDeflate streams. Damaged streams never affect memory outside of their region.
		 *
		 * The caller issues all barriers: the compute shader reads @p source, reads and writes @p destination, and writes @p status. All three are
		 * structured storage buffers with elements of 4 bytes.
		 *
		 * @param gpuContext		Context owned by the calling thread. The command buffer must be submitted through it, before its next AdvanceFrame().
		 * @param commandBuffer		Command buffer for a queue that supports compute.
		 * @param source			Contains the streams.
		 * @param destination		Receives the decompressed data.
		 * @param status			Receives a u32 for each tile of 64 KiB of decompressed data, in the order of the regions. It is 0 if the tile was
		 *							decompressed, and 1 if it is damaged, or if its stream doesn't have the size of the region. The contents of a damaged tile
		 *							are undefined.
		 * @param regions			Streams to decompress, with at most kMaximumTileCount tiles. The GPU decompresses them at the same time, so
		 *							their destinations must not overlap.
		 * @return					False if nothing was recorded, which is logged.
		 *
		 * @note	The first call waits until the render thread has compiled the shader.
		 */
		B3D_EXPORT static bool Record(GpuWorkContext& gpuContext, render::GpuCommandBuffer& commandBuffer, const TShared<render::GpuBuffer>& source, const TShared<render::GpuBuffer>& destination, const TShared<render::GpuBuffer>& status, TArrayView<const GDeflateDecodeRegion> regions);

		/** Returns the number of tiles in the streams of @p regions. */
		B3D_EXPORT static u32 GetTileCount(TArrayView<const GDeflateDecodeRegion> regions);
	};

	/** @} */
} // namespace b3d
