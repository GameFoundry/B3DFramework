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
	: Resource(false), mCoordinates(coordinates), mSettingsHash(settings.GenerateHash()), mTileCountPerSide(settings.Grid.ChunkTileCount), mAgentCount((u32)settings.Agents.size())
{
	B3D_ASSERT(tiles.Size() == GetTileCount());

	u64 dataSize = 0;
	for(const NavigationTile& tile : tiles)
	{
		for(const Vector<u8>& agentData : tile.AgentData)
			dataSize += agentData.size();
	}

	mTileInputHashes.reserve(tiles.Size());
	mTileDataEnds.reserve(tiles.Size() * mAgentCount);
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

TArrayView<const u8> NavigationChunk::GetTileData(u32 tileIndex, u32 agentIndex) const
{
	const u32 entryIndex = tileIndex * mAgentCount + agentIndex;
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
