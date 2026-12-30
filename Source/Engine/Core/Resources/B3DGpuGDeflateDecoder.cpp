//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Resources/B3DGpuGDeflateDecoder.h"

#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/B3DGpuCommandBuffer.h"
#include "GpuBackend/B3DGpuParameterSet.h"
#include "GpuBackend/B3DGpuWorkContext.h"
#include "Math/B3DMath.h"
#include "Renderer/B3DRendererMaterial.h"

using namespace b3d;

namespace b3d::render
{
	namespace
	{
		class GDeflateDecodeMaterial : public RendererMaterial<GDeflateDecodeMaterial> { RMAT_DEF("GDeflate/GDeflateDecode.bsl") };
	} // namespace
} // namespace b3d::render

namespace
{
	/** Uncompressed size of every tile of a stream but the last, in bytes. Same as TILE_SIZE in GDeflateFormat.bslinc. */
	constexpr u32 kTileSize = 64 * 1024;

	/** Location of a tile. Same as Tile in GDeflateDecode.bsl. */
	struct TileInformation
	{
		TileInformation(const GDeflateDecodeRegion& region, u32 tileIndex)
			: Region(region), TileIndex(tileIndex)
		{ }

		GDeflateDecodeRegion Region; /**< Stream that has the tile. */
		u32 TileIndex; /**< In the stream. */
	};

	static_assert(sizeof(TileInformation) == 5 * sizeof(u32));
} // namespace

bool GpuGDeflateDecoder::Record(GpuWorkContext& gpuContext, render::GpuCommandBuffer& commandBuffer, const TShared<render::GpuBuffer>& source, const TShared<render::GpuBuffer>& destination, const TShared<render::GpuBuffer>& status, TArrayView<const GDeflateDecodeRegion> regions)
{
	const u32 tileCount = GetTileCount(regions);
	if(tileCount == 0 || tileCount > kMaximumTileCount)
	{
		B3D_LOG(Error, LogResources, "Cannot decompress {0} GDeflate tiles at once. The number must be between 1 and {1}.", tileCount, kMaximumTileCount);
		return false;
	}

	for(const GDeflateDecodeRegion& region : regions)
	{
		const bool isAligned = region.StreamOffset % sizeof(u32) == 0 && region.DestinationOffset % sizeof(u32) == 0;
		const bool isInSource = (u64)region.StreamOffset + region.StreamByteCount <= source->GetTotalSize();
		const bool isInDestination = (u64)region.DestinationOffset + region.DestinationByteCount <= destination->GetTotalSize();
		if(!isAligned || !isInSource || !isInDestination)
		{
			B3D_LOG(Error, LogResources, "Cannot decompress a GDeflate stream. Its region isn't aligned to 4 bytes, or not inside of the buffers.");
			return false;
		}
	}

	if((u64)tileCount * sizeof(u32) > status->GetTotalSize())
	{
		B3D_LOG(Error, LogResources, "Cannot decompress {0} GDeflate tiles. The status buffer is too small.", tileCount);
		return false;
	}

	const render::GDeflateDecodeMaterial* const material = render::GDeflateDecodeMaterial::Get(gpuContext);
	if(material == nullptr || material->GetComputePipeline() == nullptr)
	{
		B3D_LOG(Error, LogResources, "Cannot decompress with GDeflate. The shader is not available.");
		return false;
	}

	const TShared<render::GpuBuffer> tiles = gpuContext.CreateScratchGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(TileInformation), tileCount, GpuBufferFlag::None, GpuBufferMemory::Mapped));
	const TShared<render::GpuParameterSet> parameterSet = material->CreateGpuParameterSet();
	if(tiles == nullptr || tiles->GetGpuResource() == nullptr || parameterSet == nullptr)
	{
		B3D_LOG(Error, LogResources, "Cannot decompress with GDeflate. There is not enough memory for the parameters of {0} tiles.", tileCount);
		return false;
	}

	{
		const render::GpuBufferMappedScope mapping = tiles->Map(GpuMapOption::Write);
		TileInformation* nextTile = (TileInformation*)mapping.GetMappedMemory();

		for(const GDeflateDecodeRegion& region : regions)
		{
			const u32 regionTileCount = GetTileCount(TArrayView<const GDeflateDecodeRegion>(&region, 1));

			for(u32 tileIndex = 0; tileIndex < regionTileCount; ++tileIndex)
				new(nextTile++) TileInformation(region, tileIndex);
		}
	}

	parameterSet->SetStorageBuffer("gSource", source);
	parameterSet->SetStorageBuffer("gTiles", tiles);
	parameterSet->SetStorageBuffer("gDestination", destination);
	parameterSet->SetStorageBuffer("gStatus", status);

	material->Bind(commandBuffer, parameterSet);
	commandBuffer.DispatchCompute(tileCount);
	return true;
}

u32 GpuGDeflateDecoder::GetTileCount(TArrayView<const GDeflateDecodeRegion> regions)
{
	u32 tileCount = 0;
	for(const GDeflateDecodeRegion& region : regions)
		tileCount += (u32)Math::DivideAndRoundUp((u64)region.DestinationByteCount, (u64)kTileSize);

	return tileCount;
}
