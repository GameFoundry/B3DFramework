//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DNavigationTestSuite.h"

#include "FileSystem/B3DDataStream.h"
#include "GpuBackend/B3DVertexDescription.h"
#include "Math/B3DAABox.h"
#include "Math/B3DMath.h"
#include "Mesh/B3DMeshData.h"
#include "Navigation/B3DNavigationChunk.h"
#include "Navigation/B3DNavigationMesh.h"
#include "Physics/B3DPhysicsMesh.h"
#include "Serialization/B3DBinarySerializer.h"
#include "Utility/B3DShapeMeshes3D.h"

#include <recastnavigation/DetourNavMesh.h>
#include <recastnavigation/DetourNavMeshQuery.h>

using namespace b3d;

/** Searches the data of navigation chunks with Detour. */
class NavigationTestQuery
{
public:
	NavigationTestQuery(const NavigationSettings& settings, const Vector<HNavigationChunk>& chunks, u32 agentIndex = 0)
	{
		dtNavMeshParams parameters = {};
		parameters.tileWidth = settings.Grid.GetTileSize();
		parameters.tileHeight = settings.Grid.GetTileSize();
		parameters.maxTiles = 4096;
		parameters.maxPolys = 65536;
		mMesh.init(&parameters);

		for(const HNavigationChunk& chunk : chunks)
		{
			for(u32 tileIndex = 0; tileIndex < chunk->GetTileCount(); tileIndex++)
			{
				const TArrayView<const u8> data = chunk->GetTileData(tileIndex, agentIndex);
				if(data.IsEmpty())
					continue;

				// Detour writes to the data
				Vector<u8>& dataCopy = mTileData.emplace_back(data.begin(), data.end());
				mIsValid &= dtStatusSucceed(mMesh.addTile(dataCopy.data(), (i32)dataCopy.size(), 0, 0, nullptr));
			}
		}

		mQuery.init(&mMesh, 65535);
	}

	/** Checks if all tiles were accepted by Detour. */
	bool IsValid() const { return mIsValid; }

	/** Returns the number of tiles that have a place to walk. */
	u64 GetTileCount() const { return mTileData.size(); }

	/** Checks if an agent can stand at a position. Heights are allowed to differ by @p heightTolerance. */
	bool IsWalkable(const Vector3& position, float heightTolerance = 0.21f) const
	{
		return FindPolygon(position, heightTolerance) != 0;
	}

	/** Checks if an agent can walk from one position to another. */
	bool IsConnected(const Vector3& start, const Vector3& end, float heightTolerance = 0.21f) const
	{
		const dtPolyRef startPolygon = FindPolygon(start, heightTolerance);
		const dtPolyRef endPolygon = FindPolygon(end, heightTolerance);
		if(startPolygon == 0 || endPolygon == 0)
			return false;

		dtPolyRef path[4096];
		i32 pathLength = 0;
		const dtStatus status = mQuery.findPath(startPolygon, endPolygon, &start.X, &end.X, &mFilter, path, &pathLength, 4096);

		return dtStatusSucceed(status) && !dtStatusDetail(status, DT_PARTIAL_RESULT);
	}

private:
	/** Returns the polygon at a position, or zero if there is none. */
	dtPolyRef FindPolygon(const Vector3& position, float heightTolerance) const
	{
		const Vector3 extents(0.01f, heightTolerance, 0.01f);

		dtPolyRef polygon = 0;
		Vector3 nearestPosition;
		mQuery.findNearestPoly(&position.X, &extents.X, &mFilter, &polygon, &nearestPosition.X);

		const bool isAtPosition = Math::Abs(nearestPosition.X - position.X) < 0.001f && Math::Abs(nearestPosition.Z - position.Z) < 0.001f &&
			Math::Abs(nearestPosition.Y - position.Y) <= heightTolerance;

		return isAtPosition ? polygon : 0;
	}

	dtNavMesh mMesh;
	dtNavMeshQuery mQuery;
	dtQueryFilter mFilter;
	Vector<Vector<u8>> mTileData;
	bool mIsValid = true;
};

/** Returns settings with one agent, and with chunks that are smaller than usual so that tests are quick. */
static NavigationSettings CreateSettings()
{
	NavigationSettings settings;
	settings.Grid.ChunkTileCount = 2;
	settings.Agents.push_back(NavigationAgentSettings());

	return settings;
}

/** Creates a box from its opposite corners. */
static NavigationShape CreateBox(const Vector3& minimum, const Vector3& maximum)
{
	return NavigationShape(BoxColliderShapeInformation((maximum - minimum) * 0.5f), Transform((minimum + maximum) * 0.5f, Quaternion::kIdentity, Vector3::kOne));
}

/** Creates a plane that faces the provided direction. */
static NavigationShape CreatePlane(const Vector3& origin, const Vector3& normal)
{
	return NavigationShape(PlaneColliderShapeInformation(), Transform(origin, Quaternion::GetRotationFromTo(Vector3::kUnitX, normal), Vector3::kOne));
}

/** Builds chunks around the world origin, from X: -1, Z: -1 to X: 0, Z: 0. */
static Vector<HNavigationChunk> BuildChunksAroundOrigin(const NavigationSettings& settings, const Vector<NavigationShape>& shapes)
{
	const NavigationGridCoordinates chunks[] = { { -1, -1 }, { 0, -1 }, { -1, 0 }, { 0, 0 } };
	return NavigationMesh::Create(settings)->BuildChunks(shapes, TArrayView<const NavigationGridCoordinates>(chunks, 4));
}

/** Checks if two chunks have the same tiles. */
static bool HaveSameTiles(const NavigationChunk& lhs, const NavigationChunk& rhs)
{
	if(lhs.GetCoordinates() != rhs.GetCoordinates() || lhs.GetSettingsHash() != rhs.GetSettingsHash() || lhs.GetTileCount() != rhs.GetTileCount() || lhs.GetAgentCount() != rhs.GetAgentCount())
		return false;

	for(u32 tileIndex = 0; tileIndex < lhs.GetTileCount(); tileIndex++)
	{
		if(lhs.GetTileInputHash(tileIndex) != rhs.GetTileInputHash(tileIndex))
			return false;

		for(u32 agentIndex = 0; agentIndex < lhs.GetAgentCount(); agentIndex++)
		{
			const TArrayView<const u8> lhsData = lhs.GetTileData(tileIndex, agentIndex);
			const TArrayView<const u8> rhsData = rhs.GetTileData(tileIndex, agentIndex);
			if(!std::equal(lhsData.begin(), lhsData.end(), rhsData.begin(), rhsData.end()))
				return false;
		}
	}

	return true;
}

/** Creates a physics mesh of a square grid of quads, that starts at the origin. The height of a vertex is provided by a function. */
static HPhysicsMesh CreateGridMesh(u32 quadCountPerSide, float quadSize, const Function<float(float x, float z)>& fnGetHeight)
{
	const u32 vertexCountPerSide = quadCountPerSide + 1;
	TInlineArray<VertexElement, 8> vertexElements = { VertexElement(VET_FLOAT3, VES_POSITION) };
	const TShared<MeshData> meshData = MeshData::Create(vertexCountPerSide * vertexCountPerSide, quadCountPerSide * quadCountPerSide * 6, B3DMakeShared<VertexDescription>(vertexElements));

	auto positions = meshData->GetVec3DataIter(VES_POSITION);
	for(u32 z = 0; z < vertexCountPerSide; z++)
	{
		for(u32 x = 0; x < vertexCountPerSide; x++)
			positions.AddValue(Vector3((float)x * quadSize, fnGetHeight((float)x * quadSize, (float)z * quadSize), (float)z * quadSize));
	}

	u32* indices = meshData->GetIndices32();
	for(u32 z = 0; z < quadCountPerSide; z++)
	{
		for(u32 x = 0; x < quadCountPerSide; x++)
		{
			const u32 corner = z * vertexCountPerSide + x;
			for(const u32 index : { corner, corner + 1, corner + vertexCountPerSide, corner + 1, corner + vertexCountPerSide + 1, corner + vertexCountPerSide })
				*indices++ = index;
		}
	}

	return PhysicsMesh::Create(meshData, PhysicsMeshType::Triangle);
}

/** Creates a physics mesh of a box. */
static HPhysicsMesh CreateBoxMesh(const AABox& box, PhysicsMeshType type)
{
	TInlineArray<VertexElement, 8> vertexElements = { VertexElement(VET_FLOAT3, VES_POSITION), VertexElement(VET_FLOAT3, VES_NORMAL) };

	u32 vertexCount = 0;
	u32 indexCount = 0;
	ShapeMeshes3D::GetNumElementsAaBox(vertexCount, indexCount);

	const TShared<MeshData> meshData = MeshData::Create(vertexCount, indexCount, B3DMakeShared<VertexDescription>(vertexElements));
	ShapeMeshes3D::SolidAaBox(box, meshData, 0, 0);

	return PhysicsMesh::Create(meshData, type);
}

/** Saves and loads an object. */
template<class T>
static TShared<T> SaveAndLoad(const T& object)
{
	const TShared<MemoryDataStream> stream = B3DMakeShared<MemoryDataStream>();
	BinarySerializer serializer;
	serializer.Encode(const_cast<T*>(&object), stream, BinarySerializerFlag::None);
	stream->Seek(0);

	return B3DRTTICast<T>(serializer.Decode(stream, (u32)stream->Size()));
}

NavigationTestSuite::NavigationTestSuite()
	: TestSuite("NavigationTestSuite")
{
	B3D_ADD_TEST(NavigationTestSuite::TestSettings)
	B3D_ADD_TEST(NavigationTestSuite::TestGridCoordinates)
	B3D_ADD_TEST(NavigationTestSuite::TestFlatGround)
	B3D_ADD_TEST(NavigationTestSuite::TestSlopeLimit)
	B3D_ADD_TEST(NavigationTestSuite::TestStepLimit)
	B3D_ADD_TEST(NavigationTestSuite::TestHeadroom)
	B3D_ADD_TEST(NavigationTestSuite::TestStackedFloors)
	B3D_ADD_TEST(NavigationTestSuite::TestStackedRooms)
	B3D_ADD_TEST(NavigationTestSuite::TestWalls)
	B3D_ADD_TEST(NavigationTestSuite::TestMultipleAgents)
	B3D_ADD_TEST(NavigationTestSuite::TestShapeTypes)
	B3D_ADD_TEST(NavigationTestSuite::TestChunkIndependence)
	B3D_ADD_TEST(NavigationTestSuite::TestInputHash)
	B3D_ADD_TEST(NavigationTestSuite::TestChunkConnections)
	B3D_ADD_TEST(NavigationTestSuite::TestTileHeightLimit)
	B3D_ADD_TEST(NavigationTestSuite::TestSerialization)
}

void NavigationTestSuite::TestSettings()
{
	const NavigationSettings validSettings = CreateSettings();
	B3D_TEST_ASSERT(validSettings.Validate())

	static constexpr float kNotANumber = std::numeric_limits<float>::quiet_NaN();
	const Function<void(NavigationSettings&)> invalidChanges[] = {
		[](NavigationSettings& settings) { settings.Grid.CellSize = 0.0f; },
		[](NavigationSettings& settings) { settings.Grid.CellHeight = -1.0f; },
		[](NavigationSettings& settings) { settings.Grid.TileCellCount = 1; },
		[](NavigationSettings& settings) { settings.Grid.TileCellCount = 100000; },
		[](NavigationSettings& settings) { settings.Grid.ChunkTileCount = 0; },
		[](NavigationSettings& settings) { settings.Agents.clear(); },
		[](NavigationSettings& settings) { settings.Agents[0].Radius = -1.0f; },
		[](NavigationSettings& settings) { settings.Agents[0].Radius = 30.0f; },
		[](NavigationSettings& settings) { settings.Agents[0].Height = 0.1f; },
		[](NavigationSettings& settings) { settings.Agents[0].Height = 30.0f; },
		[](NavigationSettings& settings) { settings.Agents[0].Height = 25.3f; }, // Too high together with the step height
		[](NavigationSettings& settings) { settings.Agents[0].StepHeight = -0.1f; },
		[](NavigationSettings& settings) { settings.Agents[0].StepHeight = 2.0f; },
		[](NavigationSettings& settings) { settings.Agents[0].SlopeLimit = Degree(90.0f); },
		[](NavigationSettings& settings) { settings.Grid.CellSize = kNotANumber; },
		[](NavigationSettings& settings) { settings.Grid.CellHeight = kNotANumber; },
		[](NavigationSettings& settings) { settings.Agents[0].Radius = kNotANumber; },
		[](NavigationSettings& settings) { settings.Agents[0].Height = kNotANumber; },
		[](NavigationSettings& settings) { settings.Agents[0].StepHeight = kNotANumber; },
		[](NavigationSettings& settings) { settings.Agents[0].SlopeLimit = Radian(kNotANumber); }
	};

	for(const Function<void(NavigationSettings&)>& fnChange : invalidChanges)
	{
		NavigationSettings settings = validSettings;
		fnChange(settings);

		LoggingScope loggingScope(*this);
		loggingScope.ExpectError("Navigation settings are not valid");
		B3D_TEST_ASSERT(NavigationMesh::Create(settings)->BuildChunks({}, { NavigationGridCoordinates(0, 0) }).empty())
	}

	const Function<void(NavigationSettings&)> validChanges[] = {
		[](NavigationSettings& settings) { settings.Grid.CellSize = 0.25f; },
		[](NavigationSettings& settings) { settings.Grid.CellHeight = 0.2f; },
		[](NavigationSettings& settings) { settings.Grid.TileCellCount = 64; },
		[](NavigationSettings& settings) { settings.Grid.ChunkTileCount = 4; },
		[](NavigationSettings& settings) { settings.Agents.push_back(NavigationAgentSettings()); },
		[](NavigationSettings& settings) { settings.Agents[0].Radius = 0.5f; },
		[](NavigationSettings& settings) { settings.Agents[0].Height = 2.0f; },
		[](NavigationSettings& settings) { settings.Agents[0].Height = 25.0f; },
		[](NavigationSettings& settings) { settings.Agents[0].StepHeight = 0.5f; },
		[](NavigationSettings& settings) { settings.Agents[0].SlopeLimit = Degree(30.0f); }
	};

	Set<u64> hashes = { validSettings.GenerateHash() };
	for(const Function<void(NavigationSettings&)>& fnChange : validChanges)
	{
		NavigationSettings settings = validSettings;
		fnChange(settings);

		B3D_TEST_ASSERT(settings.Validate())
		B3D_TEST_ASSERT(hashes.insert(settings.GenerateHash()).second)
	}

	// Sizes that are a multiple of the cell size aren't rounded to another multiple
	const NavigationGridSettings grid;
	NavigationAgentSettings agent;
	agent.Radius = 0.6f;
	agent.StepHeight = 0.7f;
	B3D_TEST_ASSERT(agent.GetRadiusCellCount(grid) == 3)
	B3D_TEST_ASSERT(agent.GetHeightCellCount(grid) == 18)
	B3D_TEST_ASSERT(agent.GetStepCellCount(grid) == 7)

	agent.Radius = 0.61f;
	agent.Height = 1.81f;
	agent.StepHeight = 0.69f;
	B3D_TEST_ASSERT(agent.GetRadiusCellCount(grid) == 4)
	B3D_TEST_ASSERT(agent.GetHeightCellCount(grid) == 19)
	B3D_TEST_ASSERT(agent.GetStepCellCount(grid) == 6)
}

void NavigationTestSuite::TestGridCoordinates()
{
	NavigationGridSettings grid;
	grid.CellSize = 0.25f;
	grid.TileCellCount = 64;
	grid.ChunkTileCount = 4;

	B3D_TEST_ASSERT(grid.GetTileSize() == 16.0f)
	B3D_TEST_ASSERT(grid.GetChunkSize() == 64.0f)
	B3D_TEST_ASSERT(grid.GetTileAtPosition(Vector3(0.0f, 100.0f, 0.0f)) == NavigationGridCoordinates(0, 0))
	B3D_TEST_ASSERT(grid.GetTileAtPosition(Vector3(15.9f, 0.0f, 16.0f)) == NavigationGridCoordinates(0, 1))
	B3D_TEST_ASSERT(grid.GetTileAtPosition(Vector3(-0.1f, 0.0f, -16.1f)) == NavigationGridCoordinates(-1, -2))
	B3D_TEST_ASSERT(grid.GetChunkAtPosition(Vector3(63.9f, 0.0f, 64.0f)) == NavigationGridCoordinates(0, 1))
	B3D_TEST_ASSERT(grid.GetChunkAtPosition(Vector3(-0.1f, 0.0f, -64.1f)) == NavigationGridCoordinates(-1, -2))

	// Tiles of a chunk are all within the chunk
	for(const NavigationGridCoordinates& chunk : { NavigationGridCoordinates(1, 2), NavigationGridCoordinates(-1, -3) })
	{
		Set<std::pair<i32, i32>> tiles;
		for(u32 tileIndex = 0; tileIndex < 16; tileIndex++)
		{
			const NavigationGridCoordinates tile = grid.GetTileInChunk(chunk, tileIndex);
			const Vector3 tileCenter(((float)tile.X + 0.5f) * grid.GetTileSize(), 0.0f, ((float)tile.Z + 0.5f) * grid.GetTileSize());

			B3D_TEST_ASSERT(grid.GetChunkAtPosition(tileCenter) == chunk)
			B3D_TEST_ASSERT(grid.GetTileAtPosition(tileCenter) == tile)
			tiles.insert(std::make_pair(tile.X, tile.Z));
		}

		B3D_TEST_ASSERT(tiles.size() == 16)
	}
}

void NavigationTestSuite::TestFlatGround()
{
	const NavigationSettings settings = CreateSettings();

	const NavigationTestQuery planeQuery(settings, BuildChunksAroundOrigin(settings, { CreatePlane(Vector3(0.0f, 2.0f, 0.0f), Vector3::kUnitY) }));
	B3D_TEST_ASSERT(planeQuery.IsValid())
	B3D_TEST_ASSERT(planeQuery.GetTileCount() == 16)
	for(float x = -31.5f; x < 32.0f; x += 7.0f)
	{
		for(float z = -31.5f; z < 32.0f; z += 7.0f)
			B3D_TEST_ASSERT(planeQuery.IsWalkable(Vector3(x, 2.0f, z)))
	}

	B3D_TEST_ASSERT(planeQuery.IsConnected(Vector3(-31.0f, 2.0f, -31.0f), Vector3(31.0f, 2.0f, 31.0f)))

	// The other side of a plane is solid
	const NavigationTestQuery ceilingQuery(settings, BuildChunksAroundOrigin(settings, { CreatePlane(Vector3(0.0f, 2.0f, 0.0f), -Vector3::kUnitY) }));
	B3D_TEST_ASSERT(ceilingQuery.GetTileCount() == 0)

	// Agents keep a distance from the edge of the ground
	const NavigationTestQuery boxQuery(settings, BuildChunksAroundOrigin(settings, { CreateBox(Vector3(-10.0f, -1.0f, -5.0f), Vector3(10.0f, 0.5f, 5.0f)) }));
	B3D_TEST_ASSERT(boxQuery.IsValid())
	B3D_TEST_ASSERT(boxQuery.IsWalkable(Vector3(9.4f, 0.5f, 4.4f)))
	B3D_TEST_ASSERT(boxQuery.IsWalkable(Vector3(-9.4f, 0.5f, -4.4f)))
	B3D_TEST_ASSERT(!boxQuery.IsWalkable(Vector3(9.8f, 0.5f, 0.0f)))
	B3D_TEST_ASSERT(!boxQuery.IsWalkable(Vector3(0.0f, 0.5f, -4.8f)))
	B3D_TEST_ASSERT(!boxQuery.IsWalkable(Vector3(12.0f, 0.5f, 0.0f)))
	B3D_TEST_ASSERT(!boxQuery.IsWalkable(Vector3(0.0f, -1.0f, 0.0f)))

	NavigationSettings flatSettings = settings;
	flatSettings.Agents[0].SlopeLimit = Radian(0.0f);
	const Vector<NavigationShape> flatShapes = { CreatePlane(Vector3::kZero, Vector3::kUnitY), CreateBox(Vector3(2.0f, 0.0f, 2.0f), Vector3(8.0f, 3.0f, 8.0f)) };
	const NavigationTestQuery flatQuery(flatSettings, BuildChunksAroundOrigin(flatSettings, flatShapes));
	B3D_TEST_ASSERT(flatQuery.IsWalkable(Vector3(-5.0f, 0.0f, -5.0f)))
	B3D_TEST_ASSERT(flatQuery.IsWalkable(Vector3(5.0f, 3.0f, 5.0f)))

	const NavigationTestQuery emptyQuery(settings, BuildChunksAroundOrigin(settings, {}));
	B3D_TEST_ASSERT(emptyQuery.GetTileCount() == 0)

	B3D_TEST_ASSERT(NavigationMesh::Create(settings)->BuildChunks({}, {}).empty())
}

void NavigationTestSuite::TestSlopeLimit()
{
	const NavigationSettings settings = CreateSettings();

	for(const float angle : { 0.0f, 20.0f, 40.0f, 44.0f, 46.0f, 50.0f, 70.0f })
	{
		// Ramp that rises along the X axis and passes through the origin, made from a box and from a plane
		const Quaternion rotation(Vector3::kUnitZ, Degree(angle));
		const Vector3 normal = rotation.Rotate(Vector3::kUnitY);
		const NavigationShape box(BoxColliderShapeInformation(Vector3(10.0f, 0.5f, 5.0f)), Transform(normal * -0.5f, rotation, Vector3::kOne));

		for(const NavigationShape& ramp : { box, CreatePlane(Vector3::kZero, normal) })
		{
			const NavigationTestQuery query(settings, BuildChunksAroundOrigin(settings, { ramp }));
			const bool isWalkable = angle < 45.0f;

			B3D_TEST_ASSERT(query.IsValid())
			B3D_TEST_ASSERT(query.IsWalkable(Vector3::kZero, 0.4f) == isWalkable)
		}
	}
}

void NavigationTestSuite::TestStepLimit()
{
	const NavigationSettings settings = CreateSettings();

	for(const float stepHeight : { 0.1f, 0.25f, 0.45f, 1.0f })
	{
		const Vector<NavigationShape> shapes = {
			CreateBox(Vector3(-10.0f, -1.0f, -5.0f), Vector3(0.0f, 0.0f, 5.0f)),
			CreateBox(Vector3(0.0f, -1.0f, -5.0f), Vector3(10.0f, stepHeight, 5.0f))
		};

		const NavigationTestQuery query(settings, BuildChunksAroundOrigin(settings, shapes));
		const Vector3 bottom(-5.0f, 0.0f, 0.0f);
		const Vector3 top(5.0f, stepHeight, 0.0f);

		B3D_TEST_ASSERT(query.IsWalkable(bottom) && query.IsWalkable(top))
		B3D_TEST_ASSERT(query.IsConnected(bottom, top) == (stepHeight < settings.Agents[0].StepHeight))
		B3D_TEST_ASSERT(query.IsConnected(top, bottom) == (stepHeight < settings.Agents[0].StepHeight))
	}

	// Steps also work for the highest agents
	NavigationSettings highAgentSettings = settings;
	highAgentSettings.Agents[0].Height = 25.0f;
	highAgentSettings.Agents[0].StepHeight = 0.5f;
	const Vector<NavigationShape> shapes = { CreatePlane(Vector3::kZero, Vector3::kUnitY), CreateBox(Vector3(0.0f, -1.0f, -5.0f), Vector3(10.0f, 0.5f, 5.0f)) };
	const NavigationTestQuery highAgentQuery(highAgentSettings, BuildChunksAroundOrigin(highAgentSettings, shapes));
	B3D_TEST_ASSERT(highAgentQuery.IsConnected(Vector3(-5.0f, 0.0f, 0.0f), Vector3(5.0f, 0.5f, 0.0f)))
}

void NavigationTestSuite::TestHeadroom()
{
	const NavigationSettings settings = CreateSettings();

	for(const float ceilingHeight : { 1.0f, 1.6f, 2.1f, 4.0f })
	{
		const Vector<NavigationShape> shapes = {
			CreatePlane(Vector3::kZero, Vector3::kUnitY),
			CreateBox(Vector3(-5.0f, ceilingHeight, -5.0f), Vector3(5.0f, ceilingHeight + 0.5f, 5.0f))
		};

		const NavigationTestQuery query(settings, BuildChunksAroundOrigin(settings, shapes));
		B3D_TEST_ASSERT(query.IsWalkable(Vector3::kZero) == (ceilingHeight > settings.Agents[0].Height))
		B3D_TEST_ASSERT(query.IsWalkable(Vector3(8.0f, 0.0f, 0.0f)))
		B3D_TEST_ASSERT(query.IsWalkable(Vector3(0.0f, ceilingHeight + 0.5f, 0.0f)))
	}
}

void NavigationTestSuite::TestStackedFloors()
{
	const NavigationSettings settings = CreateSettings();

	// Three floors. The first two are connected by a ramp next to them.
	const float rampLength = std::sqrt(8.0f * 8.0f + 3.0f * 3.0f);
	const Quaternion rampRotation(Vector3::kUnitZ, Radian(std::atan2(3.0f, 8.0f)));
	const Vector3 rampCenter = Vector3(6.0f, 1.5f, 6.0f) - rampRotation.Rotate(Vector3::kUnitY) * 0.1f;

	const Vector<NavigationShape> shapes = {
		CreatePlane(Vector3::kZero, Vector3::kUnitY),
		CreateBox(Vector3(0.0f, 2.7f, -5.0f), Vector3(10.0f, 3.0f, 5.0f)),
		CreateBox(Vector3(10.0f, 2.7f, -5.0f), Vector3(13.0f, 3.0f, 7.0f)),
		CreateBox(Vector3(0.0f, 5.7f, -5.0f), Vector3(10.0f, 6.0f, 5.0f)),
		NavigationShape(BoxColliderShapeInformation(Vector3(rampLength * 0.5f, 0.1f, 1.0f)), Transform(rampCenter, rampRotation, Vector3::kOne))
	};

	const NavigationTestQuery query(settings, BuildChunksAroundOrigin(settings, shapes));
	const Vector3 groundFloor(5.0f, 0.0f, 0.0f);
	const Vector3 firstFloor(5.0f, 3.0f, 0.0f);
	const Vector3 secondFloor(5.0f, 6.0f, 0.0f);

	B3D_TEST_ASSERT(query.IsValid())
	B3D_TEST_ASSERT(query.IsWalkable(groundFloor) && query.IsWalkable(firstFloor) && query.IsWalkable(secondFloor))
	B3D_TEST_ASSERT(query.IsConnected(groundFloor, firstFloor))
	B3D_TEST_ASSERT(!query.IsConnected(firstFloor, secondFloor))
}

void NavigationTestSuite::TestStackedRooms()
{
	const NavigationSettings settings = CreateSettings();

	constexpr u32 kFloorCount = 40;
	constexpr u32 kRoomCount = 8;
	constexpr float kFloorHeight = 2.5f;
	constexpr float kRoomSize = 2.0f;

	Vector<NavigationShape> shapes;
	for(u32 floorIndex = 0; floorIndex < kFloorCount; floorIndex++)
		shapes.push_back(CreateBox(Vector3(0.0f, (float)floorIndex * kFloorHeight - 0.2f, 0.0f), Vector3((float)kRoomCount * kRoomSize, (float)floorIndex * kFloorHeight, 16.0f)));

	for(u32 wallIndex = 0; wallIndex <= kRoomCount; wallIndex++)
		shapes.push_back(CreateBox(Vector3((float)wallIndex * kRoomSize - 0.1f, 0.0f, 0.0f), Vector3((float)wallIndex * kRoomSize + 0.1f, (float)kFloorCount * kFloorHeight, 16.0f)));

	const NavigationTestQuery query(settings, NavigationMesh::Create(settings)->BuildChunks(shapes, { NavigationGridCoordinates(0, 0) }));
	B3D_TEST_ASSERT(query.IsValid())

	for(u32 floorIndex = 0; floorIndex < kFloorCount; floorIndex++)
	{
		for(u32 roomIndex = 0; roomIndex < kRoomCount; roomIndex++)
		{
			const Vector3 room(((float)roomIndex + 0.5f) * kRoomSize, (float)floorIndex * kFloorHeight, 8.0f);
			B3D_TEST_ASSERT(query.IsWalkable(room))

			if(roomIndex > 0)
				B3D_TEST_ASSERT(!query.IsConnected(room - Vector3(kRoomSize, 0.0f, 0.0f), room))
		}
	}
}

void NavigationTestSuite::TestWalls()
{
	const NavigationSettings settings = CreateSettings();
	const Vector3 left(-5.0f, 0.0f, 3.0f);
	const Vector3 right(5.0f, 0.0f, 3.0f);

	// An infinite wall made from two planes, which cuts the world in half
	const Vector<NavigationShape> planeShapes = {
		CreatePlane(Vector3::kZero, Vector3::kUnitY),
		CreatePlane(Vector3(-0.5f, 0.0f, 0.0f), -Vector3::kUnitX),
		CreatePlane(Vector3(0.5f, 0.0f, 0.0f), Vector3::kUnitX)
	};

	const NavigationTestQuery planeQuery(settings, BuildChunksAroundOrigin(settings, planeShapes));
	B3D_TEST_ASSERT(planeQuery.IsValid())
	B3D_TEST_ASSERT(planeQuery.IsWalkable(left) && planeQuery.IsWalkable(right))
	B3D_TEST_ASSERT(!planeQuery.IsConnected(left, right))

	// Agents fit through a door in the wall, if it's wide enough
	for(const float doorWidth : { 0.5f, 1.5f })
	{
		const Vector<NavigationShape> doorShapes = {
			CreatePlane(Vector3::kZero, Vector3::kUnitY),
			CreateBox(Vector3(-0.5f, -1.0f, -50.0f), Vector3(0.5f, 3.0f, doorWidth * -0.5f)),
			CreateBox(Vector3(-0.5f, -1.0f, doorWidth * 0.5f), Vector3(0.5f, 3.0f, 50.0f))
		};

		const NavigationTestQuery doorQuery(settings, BuildChunksAroundOrigin(settings, doorShapes));
		B3D_TEST_ASSERT(doorQuery.IsWalkable(left) && doorQuery.IsWalkable(right))
		B3D_TEST_ASSERT(!doorQuery.IsWalkable(Vector3(0.7f, 0.0f, 5.0f)))
		B3D_TEST_ASSERT(doorQuery.IsConnected(left, right) == (doorWidth > settings.Agents[0].Radius * 2.0f))
	}
}

void NavigationTestSuite::TestMultipleAgents()
{
	NavigationSettings settings = CreateSettings();

	NavigationAgentSettings largeAgent;
	largeAgent.Radius = 1.5f;
	largeAgent.Height = 4.0f;
	largeAgent.StepHeight = 1.2f;
	settings.Agents.push_back(largeAgent);

	const Vector<NavigationShape> shapes = {
		CreatePlane(Vector3::kZero, Vector3::kUnitY),

		// Gap that only the small agent fits through
		CreateBox(Vector3(-1.0f, -1.0f, -50.0f), Vector3(1.0f, 1.0f, -1.0f)),
		CreateBox(Vector3(-1.0f, 1.0f, -50.0f), Vector3(1.0f, 5.0f, -1.0f)),
		CreateBox(Vector3(-1.0f, -1.0f, 1.0f), Vector3(1.0f, 5.0f, 50.0f)),

		// Step that only the large agent can take
		CreateBox(Vector3(10.0f, -1.0f, -50.0f), Vector3(50.0f, 1.0f, 50.0f))
	};

	const Vector<HNavigationChunk> chunks = BuildChunksAroundOrigin(settings, shapes);
	B3D_TEST_ASSERT(chunks[0]->GetAgentCount() == 2)

	const NavigationTestQuery smallQuery(settings, chunks, 0);
	const NavigationTestQuery largeQuery(settings, chunks, 1);
	const Vector3 left(-5.0f, 0.0f, 0.0f);
	const Vector3 right(5.0f, 0.0f, 0.0f);
	const Vector3 top(20.0f, 1.0f, 0.0f);

	B3D_TEST_ASSERT(smallQuery.IsValid() && largeQuery.IsValid())
	B3D_TEST_ASSERT(smallQuery.IsWalkable(left) && smallQuery.IsWalkable(right) && smallQuery.IsWalkable(top))
	B3D_TEST_ASSERT(largeQuery.IsWalkable(left) && largeQuery.IsWalkable(right) && largeQuery.IsWalkable(top))
	B3D_TEST_ASSERT(smallQuery.IsConnected(left, right) && !largeQuery.IsConnected(left, right))
	B3D_TEST_ASSERT(!smallQuery.IsConnected(right, top) && largeQuery.IsConnected(right, top))

	// Other agents only affect the bounds in the header, as these contain the space above the tallest agent
	NavigationSettings smallSettings = settings;
	smallSettings.Agents.pop_back();
	const Vector<HNavigationChunk> smallChunks = BuildChunksAroundOrigin(smallSettings, shapes);
	const TArrayView<const u8> expectedData = smallChunks[3]->GetTileData(0, 0);
	const TArrayView<const u8> data = chunks[3]->GetTileData(0, 0);
	B3D_TEST_ASSERT(data.Size() == expectedData.Size() && data.Size() > sizeof(dtMeshHeader))
	B3D_TEST_ASSERT(std::equal(data.begin() + sizeof(dtMeshHeader), data.end(), expectedData.begin() + sizeof(dtMeshHeader)))
}

void NavigationTestSuite::TestShapeTypes()
{
	const NavigationSettings settings = CreateSettings();
	const NavigationShape ground = CreatePlane(Vector3::kZero, Vector3::kUnitY);

	// Obstacles around the X: 5, Z: 5 position, about two meters in each direction and three meters high
	const HPhysicsMesh convexMesh = CreateBoxMesh(AABox(Vector3(-1.0f, -1.0f, -1.0f), Vector3(1.0f, 1.0f, 1.0f)), PhysicsMeshType::Convex);
	const HPhysicsMesh triangleMesh = CreateBoxMesh(AABox(Vector3(-1.0f, -1.0f, -1.0f), Vector3(1.0f, 1.0f, 1.0f)), PhysicsMeshType::Triangle);
	const Vector3 obstaclePosition(5.0f, 1.0f, 5.0f);
	const Quaternion upright(Vector3::kUnitZ, Degree(90.0f));

	const NavigationShape obstacles[] = {
		NavigationShape(BoxColliderShapeInformation(Vector3(1.0f, 1.0f, 1.0f)), Transform(obstaclePosition, Quaternion::kIdentity, Vector3(2.0f, 2.0f, 2.0f))),
		NavigationShape(SphereColliderShapeInformation(2.0f), Transform(obstaclePosition, Quaternion::kIdentity, Vector3::kOne)),
		NavigationShape(CapsuleColliderShapeInformation(2.0f, 1.0f), Transform(obstaclePosition, upright, Vector3::kOne)),
		NavigationShape(MeshColliderShapeInformation(convexMesh), Transform(obstaclePosition, Quaternion::kIdentity, Vector3(2.0f, 2.0f, 2.0f))),
		NavigationShape(MeshColliderShapeInformation(triangleMesh), Transform(obstaclePosition, Quaternion::kIdentity, Vector3(2.0f, 2.0f, 2.0f))),
		NavigationShape(MeshColliderShapeInformation(triangleMesh), Transform(obstaclePosition, Quaternion::kIdentity, Vector3(-2.0f, 2.0f, 2.0f)))
	};

	for(const NavigationShape& obstacle : obstacles)
	{
		const NavigationTestQuery query(settings, BuildChunksAroundOrigin(settings, { ground, obstacle }));
		B3D_TEST_ASSERT(query.IsValid())
		B3D_TEST_ASSERT(!query.IsWalkable(Vector3(3.2f, 0.0f, 5.0f)))
		B3D_TEST_ASSERT(!query.IsWalkable(Vector3(5.0f, 0.0f, 6.8f)))
		B3D_TEST_ASSERT(query.IsWalkable(Vector3(2.0f, 0.0f, 5.0f)))
		B3D_TEST_ASSERT(query.IsConnected(Vector3(2.0f, 0.0f, 5.0f), Vector3(8.0f, 0.0f, 5.0f)))
	}

	// A mesh that spans all chunks and has enough triangles for many blocks. Used twice, the second time mirrored and above the first.
	const auto fnGetHeight = [](float x, float z) { return Math::Sin(x * 0.2f) * 2.0f + Math::Cos(z * 0.15f) * 2.0f; };
	const HPhysicsMesh terrainMesh = CreateGridMesh(64, 1.0f, fnGetHeight);
	const Vector<NavigationShape> terrainShapes = {
		NavigationShape(MeshColliderShapeInformation(terrainMesh), Transform(Vector3(-32.0f, 0.0f, -32.0f), Quaternion::kIdentity, Vector3::kOne)),
		NavigationShape(MeshColliderShapeInformation(terrainMesh), Transform(Vector3(32.0f, 20.0f, -32.0f), Quaternion::kIdentity, Vector3(-1.0f, 1.0f, 1.0f))),
		NavigationShape(MeshColliderShapeInformation(HPhysicsMesh()), Transform::kIdentity)
	};

	const NavigationTestQuery terrainQuery(settings, BuildChunksAroundOrigin(settings, terrainShapes));
	B3D_TEST_ASSERT(terrainQuery.IsValid())
	for(float x = -30.5f; x < 31.0f; x += 3.1f)
	{
		for(float z = -30.5f; z < 31.0f; z += 3.1f)
		{
			B3D_TEST_ASSERT(terrainQuery.IsWalkable(Vector3(x, fnGetHeight(x + 32.0f, z + 32.0f), z), 0.45f))
			B3D_TEST_ASSERT(terrainQuery.IsWalkable(Vector3(x, 20.0f + fnGetHeight(32.0f - x, z + 32.0f), z), 0.45f))
		}
	}
}

/** Returns ground with obstacles of different types spread over an area of about 100 meters. */
static Vector<NavigationShape> CreateObstacleCourse()
{
	Vector<NavigationShape> shapes = { CreatePlane(Vector3::kZero, Vector3::kUnitY) };
	const HPhysicsMesh mesh = CreateBoxMesh(AABox(Vector3(-1.0f, -1.0f, -1.0f), Vector3(1.0f, 1.0f, 1.0f)), PhysicsMeshType::Convex);

	for(i32 obstacleIndex = 0; obstacleIndex < 200; obstacleIndex++)
	{
		const Vector3 position((float)(obstacleIndex * 37 % 101) - 50.3f, (float)(obstacleIndex % 5) * 0.4f, (float)(obstacleIndex * 53 % 97) - 48.7f);
		const Quaternion rotation(Vector3::Normalize(Vector3(0.2f, 1.0f, 0.1f)), Degree((float)(obstacleIndex * 29)));
		const Transform transform(position, rotation, Vector3::kOne);

		switch(obstacleIndex % 4)
		{
		case 0: shapes.push_back(NavigationShape(BoxColliderShapeInformation(Vector3(1.5f, 0.7f, 1.0f)), transform)); break;
		case 1: shapes.push_back(NavigationShape(SphereColliderShapeInformation(1.2f), transform)); break;
		case 2: shapes.push_back(NavigationShape(CapsuleColliderShapeInformation(0.8f, 1.5f), transform)); break;
		default: shapes.push_back(NavigationShape(MeshColliderShapeInformation(mesh), transform)); break;
		}
	}

	return shapes;
}

void NavigationTestSuite::TestChunkIndependence()
{
	const NavigationSettings settings = CreateSettings();
	const HNavigationMesh mesh = NavigationMesh::Create(settings);

	Vector<NavigationShape> shapes = CreateObstacleCourse();
	const Vector<HNavigationChunk> chunks = BuildChunksAroundOrigin(settings, shapes);
	B3D_TEST_ASSERT(NavigationTestQuery(settings, chunks).IsValid())

	for(const HNavigationChunk& chunk : chunks)
	{
		const Vector<HNavigationChunk> chunksBuiltAlone = mesh->BuildChunks(shapes, { chunk->GetCoordinates() });
		B3D_TEST_ASSERT(chunksBuiltAlone.size() == 1)
		B3D_TEST_ASSERT(HaveSameTiles(*chunk, *chunksBuiltAlone[0]))
	}

	// Chunks need only the shapes that are close to them
	const float chunkSize = settings.Grid.GetChunkSize();
	const float borderSize = settings.GetBorderSize();
	const AABox chunkBounds(Vector3(-borderSize, -1000.0f, -borderSize), Vector3(chunkSize + borderSize, 1000.0f, chunkSize + borderSize));
	Vector<NavigationShape> closeShapes;
	for(const NavigationShape& shape : shapes)
	{
		if(shape.Shape.CalculateBounds(shape.WorldTransform).Intersects(chunkBounds))
			closeShapes.push_back(shape);
	}

	B3D_TEST_ASSERT(closeShapes.size() < shapes.size() / 2)
	B3D_TEST_ASSERT(HaveSameTiles(*chunks[3], *mesh->BuildChunks(closeShapes, { NavigationGridCoordinates(0, 0) })[0]))

	std::reverse(shapes.begin(), shapes.end());
	B3D_TEST_ASSERT(HaveSameTiles(*chunks[3], *mesh->BuildChunks(shapes, { NavigationGridCoordinates(0, 0) })[0]))

	// A shape that exactly touches the border of a tile is treated the same, no matter which chunks are built
	const NavigationShape touchingBox = CreateBox(Vector3(chunkSize + borderSize, 0.0f, 0.0f), Vector3(chunkSize + borderSize + 1.0f, 1.0f, 5.0f));
	const Vector<NavigationShape> touchingShapes = { CreatePlane(Vector3::kZero, Vector3::kUnitY), touchingBox };
	const NavigationGridCoordinates neighbors[] = { NavigationGridCoordinates(0, 0), NavigationGridCoordinates(1, 0) };
	const HNavigationChunk chunkBuiltAlone = mesh->BuildChunks(touchingShapes, { neighbors[0] })[0];
	B3D_TEST_ASSERT(HaveSameTiles(*chunkBuiltAlone, *mesh->BuildChunks(touchingShapes, TArrayView<const NavigationGridCoordinates>(neighbors, 2))[0]))

	// Chunks that are far apart can be built together
	const Vector<HNavigationChunk> distantChunks = mesh->BuildChunks(shapes, { NavigationGridCoordinates(1000, -1000), NavigationGridCoordinates(0, 0), NavigationGridCoordinates(-2000, 500) });
	B3D_TEST_ASSERT(distantChunks.size() == 3)
	B3D_TEST_ASSERT(distantChunks[0]->GetCoordinates() == NavigationGridCoordinates(1000, -1000))
	B3D_TEST_ASSERT(!distantChunks[0]->GetTileData(0, 0).IsEmpty())
	B3D_TEST_ASSERT(HaveSameTiles(*chunks[3], *distantChunks[1]))
}

void NavigationTestSuite::TestInputHash()
{
	const NavigationSettings settings = CreateSettings();
	const HNavigationMesh mesh = NavigationMesh::Create(settings);
	const NavigationGridCoordinates chunk(0, 0);

	// Chunk goes from 0 to 32 meters, and its first tile from 0 to 16
	const auto fnGetHashes = [&mesh, &chunk](const Vector<NavigationShape>& shapes)
	{
		const HNavigationChunk builtChunk = mesh->BuildChunks(shapes, { chunk })[0];

		Vector<u64> hashes;
		for(u32 tileIndex = 0; tileIndex < builtChunk->GetTileCount(); tileIndex++)
			hashes.push_back(builtChunk->GetTileInputHash(tileIndex));

		return hashes;
	};

	const HPhysicsMesh boxMesh = CreateBoxMesh(AABox(Vector3(-1.0f, -1.0f, -1.0f), Vector3(1.0f, 1.0f, 1.0f)), PhysicsMeshType::Triangle);
	const HPhysicsMesh sameBoxMesh = CreateBoxMesh(AABox(Vector3(-1.0f, -1.0f, -1.0f), Vector3(1.0f, 1.0f, 1.0f)), PhysicsMeshType::Triangle);
	const HPhysicsMesh tallerBoxMesh = CreateBoxMesh(AABox(Vector3(-1.0f, -1.0f, -1.0f), Vector3(1.0f, 1.1f, 1.0f)), PhysicsMeshType::Triangle);
	const auto fnCreateShapes = [](const HPhysicsMesh& obstacleMesh, const Vector3& position, const Quaternion& rotation = Quaternion::kIdentity, const Vector3& scale = Vector3::kOne)
	{
		return Vector<NavigationShape>{ CreatePlane(Vector3::kZero, Vector3::kUnitY), NavigationShape(MeshColliderShapeInformation(obstacleMesh), Transform(position, rotation, scale)) };
	};

	const Vector3 position(5.0f, 0.0f, 5.0f);
	const Vector<u64> hashes = fnGetHashes(fnCreateShapes(boxMesh, position));

	B3D_TEST_ASSERT(hashes == fnGetHashes(fnCreateShapes(boxMesh, position)))
	B3D_TEST_ASSERT(hashes == fnGetHashes(fnCreateShapes(sameBoxMesh, position)))
	B3D_TEST_ASSERT(hashes == fnGetHashes(fnCreateShapes(boxMesh, position + Vector3(0.0001f, 0.0f, 0.0f))))

	const Vector<Vector<NavigationShape>> changedShapes = {
		fnCreateShapes(tallerBoxMesh, position),
		fnCreateShapes(boxMesh, position + Vector3(0.01f, 0.0f, 0.0f)),
		fnCreateShapes(boxMesh, position, Quaternion(Vector3::kUnitY, Degree(1.0f))),
		fnCreateShapes(boxMesh, position, Quaternion::kIdentity, Vector3(1.0f, 1.01f, 1.0f)),
		{ CreatePlane(Vector3::kZero, Vector3::kUnitY) }
	};

	for(const Vector<NavigationShape>& shapes : changedShapes)
	{
		const Vector<u64> changedHashes = fnGetHashes(shapes);
		B3D_TEST_ASSERT(changedHashes[0] != hashes[0])
		B3D_TEST_ASSERT(std::equal(changedHashes.begin() + 1, changedHashes.end(), hashes.begin() + 1))
	}

	NavigationSettings changedSettings = settings;
	changedSettings.Agents[0].Height = 1.9f;
	const Vector<HNavigationChunk> changedChunks = NavigationMesh::Create(changedSettings)->BuildChunks(fnCreateShapes(boxMesh, position), { chunk });
	B3D_TEST_ASSERT(changedChunks[0]->GetTileInputHash(0) != hashes[0])
}

void NavigationTestSuite::TestChunkConnections()
{
	const NavigationSettings settings = CreateSettings();
	const HNavigationMesh mesh = NavigationMesh::Create(settings);
	const float chunkSize = settings.Grid.GetChunkSize();

	for(const NavigationGridCoordinates& firstChunk : { NavigationGridCoordinates(0, 0), NavigationGridCoordinates(-1, -1), NavigationGridCoordinates(311, -312) })
	{
		// Ground that slopes across all chunks, so that heights must match at the edges
		const Vector3 origin((float)firstChunk.X * chunkSize, 0.0f, (float)firstChunk.Z * chunkSize);
		const Vector3 normal = Vector3::Normalize(Vector3(0.3f, 1.0f, -0.2f));
		const Vector<NavigationShape> shapes = { CreatePlane(origin, normal) };

		Vector<HNavigationChunk> chunks;
		for(i32 z = 0; z < 2; z++)
		{
			for(i32 x = 0; x < 2; x++)
				chunks.push_back(mesh->BuildChunks(shapes, { NavigationGridCoordinates(firstChunk.X + x, firstChunk.Z + z) })[0]);
		}

		const auto fnGetPosition = [&origin, &normal](float x, float z)
		{
			return origin + Vector3(x, -(x * normal.X + z * normal.Z) / normal.Y, z);
		};

		const NavigationTestQuery query(settings, chunks);
		const Vector3 start = fnGetPosition(1.0f, 1.0f);
		B3D_TEST_ASSERT(query.IsValid())
		B3D_TEST_ASSERT(query.IsConnected(start, fnGetPosition(chunkSize * 2.0f - 1.0f, chunkSize * 2.0f - 1.0f), 0.35f))
		B3D_TEST_ASSERT(query.IsConnected(start, fnGetPosition(chunkSize * 2.0f - 1.0f, 1.0f), 0.35f))
		B3D_TEST_ASSERT(query.IsConnected(start, fnGetPosition(1.0f, chunkSize * 2.0f - 1.0f), 0.35f))

		// There is no gap between the tiles
		for(const float offset : { 15.95f, 16.0f, 16.05f, 31.95f, 32.0f, 32.05f })
			B3D_TEST_ASSERT(query.IsWalkable(fnGetPosition(offset, 5.0f), 0.35f))
	}
}

void NavigationTestSuite::TestTileHeightLimit()
{
	const NavigationSettings settings = CreateSettings();
	const Vector<NavigationShape> shapes = {
		CreatePlane(Vector3::kZero, Vector3::kUnitY),
		CreateBox(Vector3(4.0f, 999.0f, 4.0f), Vector3(8.0f, 1000.0f, 8.0f))
	};

	LoggingScope loggingScope(*this);
	loggingScope.ExpectError("Problem in the navigation tile around X: 8, Z: 8, for agent 0.");
	const NavigationTestQuery query(settings, BuildChunksAroundOrigin(settings, shapes));

	B3D_TEST_ASSERT(query.GetTileCount() == 15)
	B3D_TEST_ASSERT(!query.IsWalkable(Vector3(8.0f, 0.0f, 8.0f)))
	B3D_TEST_ASSERT(query.IsWalkable(Vector3(-8.0f, 0.0f, 8.0f)))
}

void NavigationTestSuite::TestSerialization()
{
	NavigationSettings settings = CreateSettings();
	settings.Grid.CellHeight = 0.15f;
	settings.Grid.CellSize = 0.25f;
	settings.Agents.push_back(NavigationAgentSettings());
	settings.Agents[1].Radius = 0.8f;
	settings.Agents[1].SlopeLimit = Degree(20.0f);

	const TShared<NavigationMesh> mesh = SaveAndLoad(*NavigationMesh::Create(settings));
	B3D_TEST_ASSERT(mesh->GetSettings().Agents.size() == 2)
	B3D_TEST_ASSERT(mesh->GetSettings().GenerateHash() == settings.GenerateHash())

	const Vector<HNavigationChunk> chunks = BuildChunksAroundOrigin(settings, CreateObstacleCourse());
	for(const HNavigationChunk& chunk : chunks)
	{
		B3D_TEST_ASSERT(!chunk->GetTileData(0, 0).IsEmpty())
		B3D_TEST_ASSERT(HaveSameTiles(*chunk, *SaveAndLoad(*chunk)))
	}

	const HNavigationChunk emptyChunk = NavigationMesh::Create(settings)->BuildChunks({}, { NavigationGridCoordinates(-3, 7) })[0];
	B3D_TEST_ASSERT(HaveSameTiles(*emptyChunk, *SaveAndLoad(*emptyChunk)))
}
