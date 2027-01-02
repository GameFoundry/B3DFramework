//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Navigation/B3DNavigationChunk.h"
#include "Navigation/B3DNavigationTileBuilder.h"
#include "Resources/B3DResources.h"
#include "RTTI/B3DNavigationChunkRTTI.h"

using namespace b3d;

NavigationChunk::NavigationChunk()
	: Resource(false)
{ }

NavigationChunk::NavigationChunk(const NavigationSettings& settings, const NavigationGridCoordinates& coordinates, TArrayView<const NavigationTile> tiles)
	: Resource(false), mCoordinates(coordinates), mSettings(settings)
{
	B3D_ASSERT(tiles.Size() == GetTileCount());

	u64 dataSize = 0;
	for(const NavigationTile& tile : tiles)
	{
		for(const Vector<u8>& agentData : tile.AgentData)
			dataSize += agentData.size();
	}

	mTileInputHashes.reserve(tiles.Size());
	mTileDataEnds.reserve(tiles.Size() * settings.Agents.size());
	mData.reserve(dataSize);

	for(u32 tileIndex = 0; tileIndex < (u32)tiles.Size(); tileIndex++)
	{
		const NavigationTile& tile = tiles[tileIndex];
		B3D_ASSERT(tile.Coordinates == settings.Grid.GetTileInChunk(coordinates, tileIndex));

		mTileInputHashes.push_back(tile.InputHash);

		for(const Vector<u8>& agentData : tile.AgentData)
		{
			mData.insert(mData.end(), agentData.begin(), agentData.end());
			mTileDataEnds.push_back((u32)mData.size());
		}
	}
}

Vector<HNavigationChunk> NavigationChunk::Build(const NavigationSettings& settings, TArrayView<const NavigationShape> shapes, TArrayView<const NavigationGridCoordinates> chunks)
{
	if(!settings.Validate())
		return {};

	const u32 tileCountPerChunk = settings.Grid.ChunkTileCount * settings.Grid.ChunkTileCount;

	Vector<NavigationGridCoordinates> tileCoordinates;
	tileCoordinates.reserve(chunks.Size() * tileCountPerChunk);
	for(const NavigationGridCoordinates& chunk : chunks)
	{
		for(u32 tileIndex = 0; tileIndex < tileCountPerChunk; tileIndex++)
			tileCoordinates.push_back(settings.Grid.GetTileInChunk(chunk, tileIndex));
	}

	const Vector<NavigationTile> tiles = NavigationTileBuilder::BuildTiles(settings, shapes, tileCoordinates);

	Vector<HNavigationChunk> output;
	output.reserve(chunks.Size());
	for(u64 chunkIndex = 0; chunkIndex < chunks.Size(); chunkIndex++)
	{
		const TArrayView<const NavigationTile> chunkTiles(tiles.data() + chunkIndex * tileCountPerChunk, tileCountPerChunk);
		output.push_back(Create(settings, chunks[chunkIndex], chunkTiles));
	}

	return output;
}

TArrayView<const u8> NavigationChunk::GetTileData(u32 tileIndex, u32 agentIndex) const
{
	const u32 entryIndex = tileIndex * (u32)mSettings.Agents.size() + agentIndex;
	const u32 dataStart = entryIndex > 0 ? mTileDataEnds[entryIndex - 1] : 0;

	return TArrayView<const u8>(mData.data() + dataStart, mTileDataEnds[entryIndex] - dataStart);
}

HNavigationChunk NavigationChunk::Create(const NavigationSettings& settings, const NavigationGridCoordinates& coordinates, TArrayView<const NavigationTile> tiles)
{
	return B3DStaticResourceCast<NavigationChunk>(GetResources().CreateResourceHandle(CreateShared(settings, coordinates, tiles)));
}

TShared<NavigationChunk> NavigationChunk::CreateShared(const NavigationSettings& settings, const NavigationGridCoordinates& coordinates, TArrayView<const NavigationTile> tiles)
{
	TShared<NavigationChunk> chunk = B3DMakeShared<NavigationChunk>(settings, coordinates, tiles);
	chunk->SetShared(chunk);
	chunk->Initialize();

	return chunk;
}

TShared<NavigationChunk> NavigationChunk::CreateEmpty()
{
	TShared<NavigationChunk> chunk = B3DMakeShared<NavigationChunk>();
	chunk->SetShared(chunk);

	return chunk;
}

RTTIType* NavigationChunk::GetRttiStatic()
{
	return NavigationChunkRTTI::Instance();
}

RTTIType* NavigationChunk::GetRtti() const
{
	return GetRttiStatic();
}
