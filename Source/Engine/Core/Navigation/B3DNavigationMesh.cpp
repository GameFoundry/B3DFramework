//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Navigation/B3DNavigationMesh.h"
#include "Navigation/B3DNavigationChunk.h"
#include "Navigation/B3DNavigationTileBuilder.h"
#include "Resources/B3DResources.h"
#include "RTTI/B3DNavigationMeshRTTI.h"

using namespace b3d;

NavigationMesh::NavigationMesh(const NavigationSettings& settings)
	: Resource(false), mSettings(settings)
{ }

Vector<HNavigationChunk> NavigationMesh::BuildChunks(TArrayView<const NavigationShape> shapes, TArrayView<const NavigationGridCoordinates> chunks) const
{
	if(!mSettings.Validate())
		return {};

	const u32 tileCountPerChunk = mSettings.Grid.ChunkTileCount * mSettings.Grid.ChunkTileCount;

	Vector<NavigationGridCoordinates> tileCoordinates;
	tileCoordinates.reserve(chunks.Size() * tileCountPerChunk);
	for(const NavigationGridCoordinates& chunk : chunks)
	{
		for(u32 tileIndex = 0; tileIndex < tileCountPerChunk; tileIndex++)
			tileCoordinates.push_back(mSettings.Grid.GetTileInChunk(chunk, tileIndex));
	}

	const Vector<NavigationTile> tiles = NavigationTileBuilder::BuildTiles(mSettings, shapes, tileCoordinates);

	Vector<HNavigationChunk> output;
	output.reserve(chunks.Size());
	for(u64 chunkIndex = 0; chunkIndex < chunks.Size(); chunkIndex++)
	{
		const TArrayView<const NavigationTile> chunkTiles(tiles.data() + chunkIndex * tileCountPerChunk, tileCountPerChunk);
		output.push_back(NavigationChunk::Create(mSettings, chunks[chunkIndex], chunkTiles));
	}

	return output;
}

HNavigationMesh NavigationMesh::Create(const NavigationSettings& settings)
{
	return B3DStaticResourceCast<NavigationMesh>(GetResources().CreateResourceHandle(CreateShared(settings)));
}

TShared<NavigationMesh> NavigationMesh::CreateShared(const NavigationSettings& settings)
{
	TShared<NavigationMesh> mesh = B3DMakeShared<NavigationMesh>(settings);
	mesh->SetShared(mesh);
	mesh->Initialize();

	return mesh;
}

TShared<NavigationMesh> NavigationMesh::CreateEmpty()
{
	TShared<NavigationMesh> mesh = B3DMakeShared<NavigationMesh>(NavigationSettings());
	mesh->SetShared(mesh);

	return mesh;
}

RTTIType* NavigationMesh::GetRttiStatic()
{
	return NavigationMeshRTTI::Instance();
}

RTTIType* NavigationMesh::GetRtti() const
{
	return GetRttiStatic();
}
