//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DNavigationTestSuite.h"

#include "B3DApplication.h"
#include "FileSystem/B3DDataStream.h"
#include "GpuBackend/B3DVertexDescription.h"
#include "Math/B3DAABox.h"
#include "Math/B3DMath.h"
#include "Mesh/B3DMeshData.h"
#include "Navigation/B3DNavigationChunk.h"
#include "Navigation/B3DNavigationScene.h"
#include "Navigation/B3DNavigationSceneSettings.h"
#include "Navigation/B3DNavigationTileBuilder.h"
#include "Physics/B3DPhysicsMesh.h"
#include "Physics/B3DPhysicsSceneSettings.h"
#include "Scene/B3DSceneInstance.h"
#include "Serialization/B3DBinarySerializer.h"
#include "Threading/B3DScheduler.h"
#include "Threading/B3DWaitGroup.h"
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
	return NavigationChunk::Build(settings, shapes, TArrayView<const NavigationGridCoordinates>(chunks, 4));
}

/** Checks if two chunks have the same tiles. */
static bool HaveSameTiles(const NavigationChunk& lhs, const NavigationChunk& rhs)
{
	if(lhs.GetCoordinates() != rhs.GetCoordinates() || lhs.GetSettings().GenerateHash() != rhs.GetSettings().GenerateHash() || lhs.GetTileCount() != rhs.GetTileCount())
		return false;

	for(u32 tileIndex = 0; tileIndex < lhs.GetTileCount(); tileIndex++)
	{
		if(lhs.GetTileInputHash(tileIndex) != rhs.GetTileInputHash(tileIndex))
			return false;

		for(u32 agentIndex = 0; agentIndex < (u32)lhs.GetSettings().Agents.size(); agentIndex++)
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
	B3D_ADD_TEST(NavigationTestSuite::TestFindPath)
	B3D_ADD_TEST(NavigationTestSuite::TestFindPathStatus)
	B3D_ADD_TEST(NavigationTestSuite::TestFindPathAsync)
	B3D_ADD_TEST(NavigationTestSuite::TestFindNearestPoint)
	B3D_ADD_TEST(NavigationTestSuite::TestRayCast)
	B3D_ADD_TEST(NavigationTestSuite::TestPathValidity)
	B3D_ADD_TEST(NavigationTestSuite::TestSceneChunks)
	B3D_ADD_TEST(NavigationTestSuite::TestDifferentSettings)
	B3D_ADD_TEST(NavigationTestSuite::TestDifferentSettingsDuringSearch)
	B3D_ADD_TEST(NavigationTestSuite::TestSceneGrowth)
	B3D_ADD_TEST(NavigationTestSuite::TestConcurrentQueries)
	B3D_ADD_TEST(NavigationTestSuite::TestContinuousQueries)
	B3D_ADD_TEST(NavigationTestSuite::TestDistantScene)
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
		B3D_TEST_ASSERT(NavigationChunk::Build(settings, {}, { NavigationGridCoordinates(0, 0) }).empty())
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

	B3D_TEST_ASSERT(NavigationChunk::Build(settings, {}, {}).empty())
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

	const NavigationTestQuery query(settings, NavigationChunk::Build(settings, shapes, { NavigationGridCoordinates(0, 0) }));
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
	B3D_TEST_ASSERT(chunks[0]->GetSettings().Agents.size() == 2)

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

	Vector<NavigationShape> shapes = CreateObstacleCourse();
	const Vector<HNavigationChunk> chunks = BuildChunksAroundOrigin(settings, shapes);
	B3D_TEST_ASSERT(NavigationTestQuery(settings, chunks).IsValid())

	for(const HNavigationChunk& chunk : chunks)
	{
		const Vector<HNavigationChunk> chunksBuiltAlone = NavigationChunk::Build(settings, shapes, { chunk->GetCoordinates() });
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
	B3D_TEST_ASSERT(HaveSameTiles(*chunks[3], *NavigationChunk::Build(settings, closeShapes, { NavigationGridCoordinates(0, 0) })[0]))

	std::reverse(shapes.begin(), shapes.end());
	B3D_TEST_ASSERT(HaveSameTiles(*chunks[3], *NavigationChunk::Build(settings, shapes, { NavigationGridCoordinates(0, 0) })[0]))

	// A shape that exactly touches the border of a tile is treated the same, no matter which chunks are built
	const NavigationShape touchingBox = CreateBox(Vector3(chunkSize + borderSize, 0.0f, 0.0f), Vector3(chunkSize + borderSize + 1.0f, 1.0f, 5.0f));
	const Vector<NavigationShape> touchingShapes = { CreatePlane(Vector3::kZero, Vector3::kUnitY), touchingBox };
	const NavigationGridCoordinates neighbors[] = { NavigationGridCoordinates(0, 0), NavigationGridCoordinates(1, 0) };
	const HNavigationChunk chunkBuiltAlone = NavigationChunk::Build(settings, touchingShapes, { neighbors[0] })[0];
	B3D_TEST_ASSERT(HaveSameTiles(*chunkBuiltAlone, *NavigationChunk::Build(settings, touchingShapes, TArrayView<const NavigationGridCoordinates>(neighbors, 2))[0]))

	// Chunks that are far apart can be built together
	const Vector<HNavigationChunk> distantChunks = NavigationChunk::Build(settings, shapes, { NavigationGridCoordinates(1000, -1000), NavigationGridCoordinates(0, 0), NavigationGridCoordinates(-2000, 500) });
	B3D_TEST_ASSERT(distantChunks.size() == 3)
	B3D_TEST_ASSERT(distantChunks[0]->GetCoordinates() == NavigationGridCoordinates(1000, -1000))
	B3D_TEST_ASSERT(!distantChunks[0]->GetTileData(0, 0).IsEmpty())
	B3D_TEST_ASSERT(HaveSameTiles(*chunks[3], *distantChunks[1]))
}

void NavigationTestSuite::TestInputHash()
{
	const NavigationSettings settings = CreateSettings();
	const NavigationGridCoordinates chunk(0, 0);

	// Chunk goes from 0 to 32 meters, and its first tile from 0 to 16
	const auto fnGetHashes = [&settings, &chunk](const Vector<NavigationShape>& shapes)
	{
		const HNavigationChunk builtChunk = NavigationChunk::Build(settings, shapes, { chunk })[0];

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
	const Vector<HNavigationChunk> changedChunks = NavigationChunk::Build(changedSettings, fnCreateShapes(boxMesh, position), { chunk });
	B3D_TEST_ASSERT(changedChunks[0]->GetTileInputHash(0) != hashes[0])
}

void NavigationTestSuite::TestChunkConnections()
{
	const NavigationSettings settings = CreateSettings();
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
				chunks.push_back(NavigationChunk::Build(settings, shapes, { NavigationGridCoordinates(firstChunk.X + x, firstChunk.Z + z) })[0]);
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

/** Creates a navigation scene with the provided settings and adds chunks to it. */
static TShared<NavigationScene> CreateScene(const NavigationSettings& settings, const Vector<HNavigationChunk>& chunks = {})
{
	const TShared<NavigationScene> scene = NavigationScene::Create();
	scene->SetSettings(settings);
	scene->AddChunksAsync(chunks).BlockUntilComplete();

	return scene;
}

/** Returns the length of a path. */
static float GetLength(const NavigationPath& path)
{
	float length = 0.0f;
	for(u64 pointIndex = 1; pointIndex < path.Points.size(); pointIndex++)
		length += (path.Points[pointIndex].Position - path.Points[pointIndex - 1].Position).Length();

	return length;
}

/** Checks if a path is complete, starts and ends at the provided positions, and doesn't go through any obstacle. */
static bool IsPathWalkable(const NavigationScene& scene, const NavigationPath& path, const Vector3& start, const Vector3& end)
{
	if(path.Status != NavigationPathStatus::Complete || path.Points.size() < 2 || path.Polygons.empty())
		return false;

	const float tolerance = 0.21f;
	if((path.Points.front().Position - start).Length() > tolerance || (path.Points.back().Position - end).Length() > tolerance)
		return false;

	NavigationRayHit hit;
	for(u64 pointIndex = 1; pointIndex < path.Points.size(); pointIndex++)
	{
		// Points in the middle are right at the edge of an obstacle, so the ray can touch it at either end
		const Vector3& from = path.Points[pointIndex - 1].Position;
		const Vector3& to = path.Points[pointIndex].Position;
		if(scene.RayCast(from, to, hit) && (hit.Point - to).Length() > tolerance && (hit.Point - from).Length() > tolerance)
			return false;
	}

	return true;
}

void NavigationTestSuite::TestFindPath()
{
	const NavigationSettings settings = CreateSettings();
	const Vector<NavigationShape> shapes = {
		CreatePlane(Vector3::kZero, Vector3::kUnitY),

		// Wall with an opening at one end
		CreateBox(Vector3(-1.0f, -1.0f, -20.0f), Vector3(1.0f, 3.0f, 50.0f))
	};

	const TShared<NavigationScene> scene = CreateScene(settings, BuildChunksAroundOrigin(settings, shapes));
	const Vector3 left(-10.0f, 0.0f, 10.0f);
	const Vector3 right(10.0f, 0.0f, 10.0f);

	// Straight line
	NavigationPath path;
	B3D_TEST_ASSERT(scene->FindPath(left, Vector3(-10.0f, 0.0f, -25.0f), path))
	B3D_TEST_ASSERT(IsPathWalkable(*scene, path, left, Vector3(-10.0f, 0.0f, -25.0f)))
	B3D_TEST_ASSERT(Math::ApproxEquals(GetLength(path), 35.0f, 0.1f))

	// Around the wall. The corners are at the distance of the agent radius, which is rounded up to 0.4.
	B3D_TEST_ASSERT(scene->FindPath(left, right, path))
	B3D_TEST_ASSERT(IsPathWalkable(*scene, path, left, right))

	const float shortestLength = 2.0f * (Vector2(-10.0f, 10.0f) - Vector2(-1.4f, -20.4f)).Length() + 2.8f;
	B3D_TEST_ASSERT(GetLength(path) > shortestLength - 0.5f && GetLength(path) < shortestLength * 1.05f)

	// Same path in the other direction, using the same object
	const float length = GetLength(path);
	B3D_TEST_ASSERT(scene->FindPath(right, left, path))
	B3D_TEST_ASSERT(IsPathWalkable(*scene, path, right, left))
	B3D_TEST_ASSERT(Math::ApproxEquals(GetLength(path), length, 1.0f))

	// Same position
	B3D_TEST_ASSERT(scene->FindPath(left, left, path))
	B3D_TEST_ASSERT(path.Status == NavigationPathStatus::Complete && !path.Points.empty() && GetLength(path) < 0.01f)

	// Start above the ground, and closer to the wall than the agent can be
	B3D_TEST_ASSERT(scene->FindPath(Vector3(-1.1f, 1.0f, 10.0f), right, path))
	B3D_TEST_ASSERT(IsPathWalkable(*scene, path, Vector3(-1.4f, 0.0f, 10.0f), right))

	// Scenes that belong to the engine
	const TShared<SceneInstance> sceneInstance = SceneInstance::Create("NavigationTestSuite");
	B3D_TEST_ASSERT(sceneInstance->GetNavigationScene() != nullptr)
	B3D_TEST_ASSERT(!sceneInstance->GetNavigationScene()->FindPath(left, right, path))
	B3D_TEST_ASSERT(path.Status == NavigationPathStatus::NotFound && path.Points.empty())
	sceneInstance->Destroy();
}

void NavigationTestSuite::TestFindPathStatus()
{
	const Vector<NavigationShape> shapes = {
		// Two parts of the ground that aren't connected
		CreateBox(Vector3(-30.0f, -1.0f, -30.0f), Vector3(-2.0f, 0.0f, 30.0f)),
		CreateBox(Vector3(2.0f, -1.0f, -30.0f), Vector3(30.0f, 0.0f, 30.0f)),

		// Obstacles, so that a path across needs many nodes
		CreateBox(Vector3(-30.0f, 0.0f, -15.5f), Vector3(-5.0f, 3.0f, -15.0f)),
		CreateBox(Vector3(-27.0f, 0.0f, -10.5f), Vector3(-2.0f, 3.0f, -10.0f)),
		CreateBox(Vector3(-30.0f, 0.0f, -5.5f), Vector3(-5.0f, 3.0f, -5.0f)),
		CreateBox(Vector3(-27.0f, 0.0f, 0.0f), Vector3(-2.0f, 3.0f, 0.5f))
	};

	// More and smaller tiles than usual, for more polygons
	NavigationSettings settings = CreateSettings();
	settings.Grid.TileCellCount = 20;
	settings.Grid.ChunkTileCount = 8;
	const TShared<NavigationScene> scene = CreateScene(settings, BuildChunksAroundOrigin(settings, shapes));

	const Vector3 start(-20.0f, 0.0f, -25.0f);
	const Vector3 end(-20.0f, 0.0f, 25.0f);

	NavigationPath path;
	B3D_TEST_ASSERT(scene->FindPath(start, end, path))
	B3D_TEST_ASSERT(IsPathWalkable(*scene, path, start, end))
	B3D_TEST_ASSERT(path.Polygons.size() > 32)

	// The path leads to the edge that is closest to the end
	B3D_TEST_ASSERT(!scene->FindPath(start, Vector3(20.0f, 0.0f, 20.0f), path))
	B3D_TEST_ASSERT(path.Status == NavigationPathStatus::Partial)
	B3D_TEST_ASSERT(path.Points.size() >= 2 && Math::ApproxEquals(path.Points.back().Position.X, -2.4f, 0.21f) && scene->IsPathValid(path))

	NavigationPathOptions options;
	options.MaximumNodeCount = 1;
	B3D_TEST_ASSERT(!scene->FindPath(start, end, path, options))
	B3D_TEST_ASSERT(path.Status == NavigationPathStatus::SearchLimitReached)
	B3D_TEST_ASSERT(!path.Points.empty() && scene->IsPathValid(path))

	// Limits are exact, also when a search with a higher limit was done before
	options.MaximumNodeCount = std::numeric_limits<u32>::max();
	B3D_TEST_ASSERT(scene->FindPath(start, end, path, options))
	options.MaximumNodeCount = 64;
	B3D_TEST_ASSERT(!scene->FindPath(start, end, path, options))
	B3D_TEST_ASSERT(path.Status == NavigationPathStatus::SearchLimitReached)

	const float invalidNumber = std::numeric_limits<float>::quiet_NaN();
	for(const Vector3& position : { Vector3(0.0f, 0.0f, 0.0f), Vector3(-20.0f, 5.0f, -25.0f), Vector3(1000.0f, 0.0f, 0.0f), Vector3(invalidNumber, 0.0f, 0.0f) })
	{
		B3D_TEST_ASSERT(!scene->FindPath(position, end, path))
		B3D_TEST_ASSERT(path.Status == NavigationPathStatus::NotFound && path.Points.empty() && path.Polygons.empty() && !scene->IsPathValid(path))
		B3D_TEST_ASSERT(!scene->FindPath(end, position, path))
		B3D_TEST_ASSERT(path.Status == NavigationPathStatus::NotFound && path.Points.empty())
	}

	LoggingScope loggingScope(*this);
	loggingScope.ExpectError("Cannot search for agent 1, as navigation was built for only 1 agents.");
	options.AgentIndex = 1;
	B3D_TEST_ASSERT(!scene->FindPath(start, end, path, options))
	B3D_TEST_ASSERT(path.Status == NavigationPathStatus::NotFound && path.Points.empty())
}

void NavigationTestSuite::TestFindPathAsync()
{
	const NavigationSettings settings = CreateSettings();
	const Vector3 start(-25.0f, 0.0f, 25.0f);
	const Vector3 end(25.0f, 0.0f, 25.0f);
	const Vector<NavigationShape> shapes = { CreatePlane(Vector3::kZero, Vector3::kUnitY), CreateBox(Vector3(-1.0f, -1.0f, -20.0f), Vector3(1.0f, 3.0f, 50.0f)) };

	Vector<TAsyncOp<NavigationPath>> operations;
	NavigationPath expectedPath;
	{
		const TShared<NavigationScene> scene = CreateScene(settings, BuildChunksAroundOrigin(settings, shapes));
		B3D_TEST_ASSERT(scene->FindPath(start, end, expectedPath))

		// Wait without giving the scheduler of this thread a chance to run, so this only ends if another thread does the search
		const TAsyncOp<NavigationPath> operation = scene->FindPathAsync(start, end);
		while(!operation.HasCompleted())
			B3D_THREAD_SLEEP(1)

		B3D_TEST_ASSERT(scene->IsPathValid(operation.GetReturnValue()))

		for(u32 searchIndex = 0; searchIndex < 64; searchIndex++)
			operations.push_back(scene->FindPathAsync(start, end));
	}

	// Searches complete even though the scene no longer exists
	for(const TAsyncOp<NavigationPath>& operation : operations)
	{
		operation.BlockUntilComplete();

		const NavigationPath path = operation.GetReturnValue();
		B3D_TEST_ASSERT(path.Status == NavigationPathStatus::Complete && path.Polygons == expectedPath.Polygons && GetLength(path) == GetLength(expectedPath))
	}

	const TAsyncOp<NavigationPath> operation = NavigationScene::Create()->FindPathAsync(start, end);
	operation.BlockUntilComplete();
	B3D_TEST_ASSERT(operation.GetReturnValue().Status == NavigationPathStatus::NotFound)
}

void NavigationTestSuite::TestFindNearestPoint()
{
	const NavigationSettings settings = CreateSettings();
	const Vector<NavigationShape> shapes = {
		CreateBox(Vector3(-20.0f, -1.0f, -20.0f), Vector3(0.4f, 0.0f, 20.0f)),
		CreateBox(Vector3(-20.0f, 2.8f, -20.0f), Vector3(-10.0f, 3.0f, 20.0f))
	};

	const TShared<NavigationScene> scene = CreateScene(settings, BuildChunksAroundOrigin(settings, shapes));

	// The edge is at X = 0
	Vector3 point;
	B3D_TEST_ASSERT(scene->FindNearestPoint(Vector3(-5.0f, 0.5f, 3.0f), point) && (point - Vector3(-5.0f, 0.0f, 3.0f)).Length() < 0.11f)
	B3D_TEST_ASSERT(scene->FindNearestPoint(Vector3(0.7f, 0.5f, 3.0f), point) && (point - Vector3(0.0f, 0.0f, 3.0f)).Length() < 0.21f)
	B3D_TEST_ASSERT(!scene->FindNearestPoint(Vector3(1.3f, 0.5f, 3.0f), point))
	B3D_TEST_ASSERT(!scene->FindNearestPoint(Vector3(-5.0f, 2.3f, 3.0f), point))
	B3D_TEST_ASSERT(!scene->FindNearestPoint(Vector3(-5.0f, -2.3f, 3.0f), point))

	NavigationQueryOptions options;
	options.SearchRadius = 6.0f;
	options.SearchHeight = 4.0f;
	B3D_TEST_ASSERT(scene->FindNearestPoint(Vector3(5.0f, 3.5f, 3.0f), point, options) && (point - Vector3(0.0f, 0.0f, 3.0f)).Length() < 0.21f)

	// Floors
	B3D_TEST_ASSERT(scene->FindNearestPoint(Vector3(-15.0f, 0.9f, 3.0f), point) && Math::Abs(point.Y) < 0.11f)
	B3D_TEST_ASSERT(scene->FindNearestPoint(Vector3(-15.0f, 3.9f, 3.0f), point) && Math::Abs(point.Y - 3.0f) < 0.11f)

	B3D_TEST_ASSERT(!NavigationScene::Create()->FindNearestPoint(Vector3::kZero, point))
}

void NavigationTestSuite::TestRayCast()
{
	NavigationSettings settings = CreateSettings();
	settings.Grid.TileCellCount = 10;
	settings.Grid.ChunkTileCount = 16;

	const Vector3 slopeNormal = Vector3::Normalize(Vector3(-0.2f, 1.0f, 0.0f));
	const Vector<NavigationShape> shapes = {
		CreatePlane(Vector3::kZero, slopeNormal),
		CreateBox(Vector3(20.0f, -10.0f, -10.0f), Vector3(22.0f, 10.0f, 10.0f))
	};

	const TShared<NavigationScene> scene = CreateScene(settings, BuildChunksAroundOrigin(settings, shapes));
	const auto fnGetPosition = [](float x, float z) { return Vector3(x, x * 0.2f, z); };

	// Rays with more than 64 polygons, as each tile is only 2 meters wide
	NavigationRayHit hit;
	B3D_TEST_ASSERT(!scene->RayCast(fnGetPosition(-31.0f, 20.0f), fnGetPosition(31.0f, 25.0f), hit))
	B3D_TEST_ASSERT(!scene->RayCast(fnGetPosition(-31.0f, -31.0f), fnGetPosition(31.0f, 30.0f) + Vector3(0.0f, 5.0f, 0.0f), hit))
	B3D_TEST_ASSERT(!scene->RayCast(fnGetPosition(5.0f, 5.0f), fnGetPosition(5.0f, 5.0f), hit))

	B3D_TEST_ASSERT(scene->RayCast(fnGetPosition(-31.0f, -4.0f), fnGetPosition(30.0f, 5.0f), hit))
	B3D_TEST_ASSERT(Math::ApproxEquals(hit.Point.X, 19.6f, 0.21f) && Math::ApproxEquals(hit.Point.Y, 3.92f, 0.3f))
	B3D_TEST_ASSERT(hit.Normal.X < -0.99f && Math::ApproxEquals(hit.Distance, (hit.Point - fnGetPosition(-31.0f, -4.0f)).Length(), 0.3f))

	// Start on the other side, and at the edge of the navigation mesh
	B3D_TEST_ASSERT(scene->RayCast(fnGetPosition(30.0f, 0.0f), fnGetPosition(0.0f, 0.0f), hit) && hit.Normal.X > 0.99f && Math::ApproxEquals(hit.Point.X, 22.4f, 0.21f))
	B3D_TEST_ASSERT(scene->RayCast(fnGetPosition(0.0f, 0.0f), fnGetPosition(0.0f, 100.0f), hit) && Math::ApproxEquals(hit.Point.Z, 32.0f, 0.01f) && hit.Normal.Z < -0.99f)

	// Start at the edge of the obstacle or in it, and walk along it or away from it. The rotation makes the edge fall between representable positions.
	const Quaternion rotation(Vector3::kUnitY, Degree(33.0f));
	const Transform obstacleTransform(Vector3(3.0f, 0.0f, 2.0f), rotation, Vector3::kOne);
	const Vector<NavigationShape> edgeShapes = { CreatePlane(Vector3::kZero, Vector3::kUnitY), NavigationShape(BoxColliderShapeInformation(Vector3(0.5f, 1.5f, 10.0f)), obstacleTransform) };
	const TShared<NavigationScene> edgeScene = CreateScene(settings, BuildChunksAroundOrigin(settings, edgeShapes));

	for(u32 rayIndex = 0; rayIndex < 1000; rayIndex++)
	{
		const Vector3 start = obstacleTransform.GetPosition() + rotation.Rotate(Vector3(0.6f, 0.0f, (float)rayIndex * 0.016f - 8.0f));
		B3D_TEST_ASSERT(!edgeScene->RayCast(start, start + rotation.Rotate(Vector3(5.0f, 0.0f, 0.0f)), hit))
		B3D_TEST_ASSERT(!edgeScene->RayCast(start, start + rotation.Rotate(Vector3(0.0f, 0.0f, 5.0f)), hit) || hit.Normal != Vector3::kZero)
		B3D_TEST_ASSERT(edgeScene->RayCast(start, start - rotation.Rotate(Vector3(5.0f, 0.0f, 0.0f)), hit) && hit.Normal != Vector3::kZero)
	}

	// Start outside of the navigation mesh
	B3D_TEST_ASSERT(scene->RayCast(fnGetPosition(40.0f, 0.0f), fnGetPosition(0.0f, 0.0f), hit) && hit.Distance == 0.0f && hit.Point == fnGetPosition(40.0f, 0.0f) && hit.Normal == Vector3::kZero)
	B3D_TEST_ASSERT(NavigationScene::Create()->RayCast(fnGetPosition(0.0f, 0.0f), fnGetPosition(1.0f, 0.0f), hit) && hit.Distance == 0.0f)
}

void NavigationTestSuite::TestPathValidity()
{
	const NavigationSettings settings = CreateSettings();
	const NavigationGridCoordinates chunkCoordinates(0, 0);

	const Vector<NavigationShape> emptyShapes = { CreatePlane(Vector3::kZero, Vector3::kUnitY) };
	const auto fnBuildWithObstacle = [&](const Vector3& position)
	{
		Vector<NavigationShape> shapes = emptyShapes;
		shapes.push_back(CreateBox(position - Vector3(1.0f, 1.0f, 1.0f), position + Vector3(1.0f, 2.0f, 1.0f)));

		return NavigationChunk::Build(settings, shapes, { chunkCoordinates });
	};

	const TShared<NavigationScene> scene = CreateScene(settings, BuildChunksAroundOrigin(settings, emptyShapes));

	// A chunk has 2x2 tiles of 16 meters. The path only goes through the first one of this chunk, and through the chunk to the left.
	NavigationPath path;
	const Vector3 start(-8.0f, 0.0f, 5.0f);
	const Vector3 end(8.0f, 0.0f, 5.0f);
	B3D_TEST_ASSERT(scene->FindPath(start, end, path))
	B3D_TEST_ASSERT(scene->IsPathValid(path))

	// Chunk that is the same as before, and one where another tile has changed
	scene->AddChunksAsync(NavigationChunk::Build(settings, emptyShapes, { chunkCoordinates })).BlockUntilComplete();
	B3D_TEST_ASSERT(scene->IsPathValid(path))
	scene->AddChunksAsync(fnBuildWithObstacle(Vector3(24.0f, 0.0f, 24.0f))).BlockUntilComplete();
	B3D_TEST_ASSERT(scene->IsPathValid(path))

	NavigationRayHit hit;
	B3D_TEST_ASSERT(scene->RayCast(Vector3(24.0f, 0.0f, 18.0f), Vector3(24.0f, 0.0f, 30.0f), hit))

	// Paths of one scene aren't valid in another
	const TShared<NavigationScene> otherScene = CreateScene(settings, BuildChunksAroundOrigin(settings, emptyShapes));
	B3D_TEST_ASSERT(!otherScene->IsPathValid(path))

	// The path goes through the tile that has changed
	scene->AddChunksAsync(fnBuildWithObstacle(Vector3(8.0f, 0.0f, 5.0f) - Vector3(4.0f, 0.0f, 0.0f))).BlockUntilComplete();
	B3D_TEST_ASSERT(!scene->IsPathValid(path))
	B3D_TEST_ASSERT(scene->FindPath(start, end, path) && path.Points.size() > 2)
	B3D_TEST_ASSERT(scene->IsPathValid(path))

	scene->RemoveChunksAsync({ NavigationGridCoordinates(-1, 0) }).BlockUntilComplete();
	B3D_TEST_ASSERT(!scene->IsPathValid(path))

	// The same chunk again, but removed in the meantime
	B3D_TEST_ASSERT(scene->FindPath(Vector3(10.0f, 0.0f, 10.0f), Vector3(12.0f, 0.0f, 10.0f), path) && scene->IsPathValid(path))
	scene->RemoveChunksAsync({ chunkCoordinates });
	scene->AddChunksAsync(BuildChunksAroundOrigin(settings, emptyShapes)).BlockUntilComplete();
	B3D_TEST_ASSERT(!scene->IsPathValid(path))

	B3D_TEST_ASSERT(!scene->IsPathValid(NavigationPath()))
	B3D_TEST_ASSERT(!NavigationScene::Create()->IsPathValid(path))
}

void NavigationTestSuite::TestSceneChunks()
{
	const NavigationSettings settings = CreateSettings();
	const Vector<NavigationShape> shapes = { CreatePlane(Vector3::kZero, Vector3::kUnitY) };
	const Vector<HNavigationChunk> chunks = BuildChunksAroundOrigin(settings, shapes);

	const TShared<NavigationScene> scene = CreateScene(settings);

	const Vector3 left(-8.0f, 0.0f, 8.0f);
	const Vector3 right(8.0f, 0.0f, 8.0f);
	NavigationPath path;
	B3D_TEST_ASSERT(!scene->FindPath(left, right, path))

	// Only one of the two chunks the path goes through
	scene->AddChunksAsync({ chunks[2] }).BlockUntilComplete();
	B3D_TEST_ASSERT(!scene->FindPath(left, right, path) && path.Status == NavigationPathStatus::NotFound)
	scene->AddChunksAsync({ chunks[3] }).BlockUntilComplete();
	B3D_TEST_ASSERT(scene->FindPath(left, right, path))

	// The scene doesn't need the chunks, and changes to the scene don't affect them
	const Vector<HNavigationChunk> originalChunks = BuildChunksAroundOrigin(settings, shapes);
	B3D_TEST_ASSERT(HaveSameTiles(*chunks[3], *originalChunks[3]))

	// Changes are applied in order
	for(u32 changeIndex = 0; changeIndex < 10; changeIndex++)
	{
		scene->RemoveChunksAsync({ chunks[2]->GetCoordinates(), chunks[3]->GetCoordinates(), NavigationGridCoordinates(100, 100) });
		scene->AddChunksAsync({ chunks[3], chunks[2] });
	}
	scene->RemoveChunksAsync({ chunks[2]->GetCoordinates() }).BlockUntilComplete();

	Vector3 point;
	B3D_TEST_ASSERT(!scene->FindNearestPoint(left, point) && scene->FindNearestPoint(right, point))

	// Changes that are queued when the scene is destroyed still complete
	const TAsyncOp<void> droppedOperation = CreateScene(settings)->AddChunksAsync(chunks);
	droppedOperation.BlockUntilComplete();

	// Chunks can be destroyed while they are being added
	Vector<HNavigationChunk> destroyedChunks = BuildChunksAroundOrigin(settings, shapes);
	const TShared<NavigationScene> destroyedChunkScene = CreateScene(settings);
	const TAsyncOp<void> destroyedChunkOperation = destroyedChunkScene->AddChunksAsync(destroyedChunks);
	for(HNavigationChunk& chunk : destroyedChunks)
		chunk.Destroy();

	destroyedChunkOperation.BlockUntilComplete();
	B3D_TEST_ASSERT(destroyedChunkScene->FindPath(left, right, path))

	// Each agent has its own tiles
	NavigationSettings otherSettings = settings;
	otherSettings.Agents.push_back(NavigationAgentSettings());
	otherSettings.Agents[1].Radius = 1.5f;
	const Vector<NavigationShape> gapShapes = { shapes[0], CreateBox(Vector3(-1.0f, -1.0f, -50.0f), Vector3(1.0f, 3.0f, 7.0f)), CreateBox(Vector3(-1.0f, -1.0f, 9.0f), Vector3(1.0f, 3.0f, 50.0f)) };
	const TShared<NavigationScene> agentScene = CreateScene(otherSettings, BuildChunksAroundOrigin(otherSettings, gapShapes));

	NavigationPathOptions options;
	B3D_TEST_ASSERT(agentScene->FindPath(left, right, path, options))
	options.AgentIndex = 1;
	NavigationPath largeAgentPath;
	B3D_TEST_ASSERT(!agentScene->FindPath(left, right, largeAgentPath, options) && largeAgentPath.Status == NavigationPathStatus::Partial)
	B3D_TEST_ASSERT(agentScene->IsPathValid(path) && agentScene->IsPathValid(largeAgentPath))

	LoggingScope loggingScope(*this);

	// A tile with damaged data is replaced by the same tile once its data is right
	const NavigationChunk& validChunk = *chunks[3];
	const Vector<u8> damagedData(256, 0);
	Vector<NavigationTile> damagedTiles(validChunk.GetTileCount());
	for(u32 tileIndex = 0; tileIndex < validChunk.GetTileCount(); tileIndex++)
	{
		damagedTiles[tileIndex].Coordinates = settings.Grid.GetTileInChunk(validChunk.GetCoordinates(), tileIndex);
		damagedTiles[tileIndex].InputHash = validChunk.GetTileInputHash(tileIndex);
		damagedTiles[tileIndex].AgentData.Resize(1);

		const TArrayView<const u8> data = tileIndex == 0 ? TArrayView<const u8>(damagedData) : validChunk.GetTileData(tileIndex, 0);
		damagedTiles[tileIndex].AgentData[0].assign(data.begin(), data.end());
	}

	const TShared<NavigationScene> damagedScene = CreateScene(settings);
	loggingScope.ExpectError("Tile 0 of the navigation chunk at X: 0, Z: 0 isn't valid for agent 0. Build the chunk again.");
	damagedScene->AddChunksAsync({ NavigationChunk::Create(settings, validChunk.GetCoordinates(), damagedTiles) }).BlockUntilComplete();
	B3D_TEST_ASSERT(!damagedScene->FindNearestPoint(right, point))
	damagedScene->AddChunksAsync({ chunks[3] }).BlockUntilComplete();
	B3D_TEST_ASSERT(damagedScene->FindNearestPoint(right, point))

	loggingScope.ExpectError("Cannot add a navigation chunk that isn't loaded.");
	agentScene->AddChunksAsync({ HNavigationChunk() }).BlockUntilComplete();
}

void NavigationTestSuite::TestDifferentSettings()
{
	// The height of the ground tells which of the two chunks are in the scene
	NavigationSettings lowSettings = CreateSettings();
	NavigationSettings highSettings = lowSettings;
	highSettings.Agents[0].Radius = 0.8f;
	highSettings.Agents.push_back(NavigationAgentSettings());

	const Vector3 low(8.0f, 0.0f, 8.0f);
	const Vector3 high(8.0f, 20.0f, 8.0f);
	const NavigationGridCoordinates coordinates[] = { { 0, 0 }, { 1, 0 } };
	const Vector<HNavigationChunk> lowChunks = NavigationChunk::Build(lowSettings, { CreatePlane(low, Vector3::kUnitY) }, TArrayView<const NavigationGridCoordinates>(coordinates, 2));
	const Vector<HNavigationChunk> highChunks = NavigationChunk::Build(highSettings, { CreatePlane(high, Vector3::kUnitY) }, TArrayView<const NavigationGridCoordinates>(coordinates, 2));

	const auto fnHasOnly = [](const NavigationScene& scene, const Vector3& existing, const Vector3& missing)
	{
		// Neighboring chunks are included, as all of them must have the same settings
		const Vector3 nextChunkOffset(32.0f, 0.0f, 0.0f);

		Vector3 point;
		return scene.FindNearestPoint(existing, point) && scene.FindNearestPoint(existing + nextChunkOffset, point) && !scene.FindNearestPoint(missing, point) && !scene.FindNearestPoint(missing + nextChunkOffset, point);
	};

	LoggingScope loggingScope(*this);
	loggingScope.ExpectError("Cannot add the navigation chunk at X: 0, Z: 0, as it was built with different settings than those of the scene. Build it again.");
	loggingScope.ExpectError("Cannot add the navigation chunk at X: 1, Z: 0, as it was built with different settings than those of the scene. Build it again.");

	const TShared<SceneInstance> sceneInstance = SceneInstance::Create("Navigation test");
	const TShared<NavigationScene>& scene = sceneInstance->GetNavigationScene();
	Vector3 point;

	// Settings that were never changed have default values
	scene->AddChunksAsync(lowChunks).BlockUntilComplete();
	B3D_TEST_ASSERT(!scene->FindNearestPoint(low, point))
	scene->AddChunksAsync(NavigationChunk::Build(NavigationSceneSettings().BuildSettings, { CreatePlane(low, Vector3::kUnitY) }, { coordinates[0] })).BlockUntilComplete();
	B3D_TEST_ASSERT(scene->FindNearestPoint(low, point))

	// Only chunks that match are added, regardless of the order. They can be added right after the settings change.
	NavigationSceneSettings sceneSettings;
	sceneSettings.BuildSettings = lowSettings;
	sceneInstance->SetSettings(sceneSettings);
	scene->AddChunksAsync(highChunks);
	scene->AddChunksAsync(lowChunks);
	scene->AddChunksAsync(highChunks).BlockUntilComplete();
	B3D_TEST_ASSERT(fnHasOnly(*scene, low, high))

	NavigationPath path;
	B3D_TEST_ASSERT(scene->FindPath(low, low + Vector3(32.0f, 0.0f, 0.0f), path))

	// Nothing is removed if other settings change, or if they stay the same
	sceneInstance->SetSettings(PhysicsSceneSettings());
	sceneInstance->SetSettings(sceneSettings);
	scene->RemoveChunksAsync({ NavigationGridCoordinates(100, 100) }).BlockUntilComplete();
	B3D_TEST_ASSERT(fnHasOnly(*scene, low, high) && scene->IsPathValid(path))

	// Changing the settings removes all chunks
	sceneSettings.BuildSettings = highSettings;
	sceneInstance->SetSettings(sceneSettings);
	scene->AddChunksAsync(lowChunks).BlockUntilComplete();
	B3D_TEST_ASSERT(!scene->FindNearestPoint(low, point) && !scene->IsPathValid(path))
	scene->AddChunksAsync(highChunks).BlockUntilComplete();
	B3D_TEST_ASSERT(fnHasOnly(*scene, high, low))

	// The same chunks can be added again once the settings are changed back
	sceneSettings.BuildSettings = lowSettings;
	sceneInstance->SetSettings(sceneSettings);
	scene->AddChunksAsync(lowChunks).BlockUntilComplete();
	B3D_TEST_ASSERT(fnHasOnly(*scene, low, high) && !scene->IsPathValid(path))
}

/**
 * Keeps running a query on a worker thread, until @p isDone is set. Every query is a separate task, as a task that only ends once navigation has changed would block the change if both were queued on the
 * same worker thread.
 */
static void PostRepeatedQuery(const Function<void()>& fnQuery, const std::atomic<bool>& isDone, WaitGroup& waitGroup)
{
	GetApplication().GetTaskScheduler().Post(SchedulerTask([fnQuery, &isDone, &waitGroup]
	{
		fnQuery();

		if(isDone)
			waitGroup.NotifyDone();
		else
			PostRepeatedQuery(fnQuery, isDone, waitGroup);
	}, "Navigation test queries"));
}

void NavigationTestSuite::TestDifferentSettingsDuringSearch()
{
	NavigationSettings settings = CreateSettings();
	settings.Grid.CellSize = 0.5f;
	settings.Grid.TileCellCount = 8;
	settings.Grid.ChunkTileCount = 16;
	NavigationSettings multipleAgentSettings = settings;
	multipleAgentSettings.Agents.push_back(NavigationAgentSettings());

	const Vector<NavigationShape> shapes = CreateObstacleCourse();
	const Vector<HNavigationChunk> chunks = BuildChunksAroundOrigin(settings, shapes);
	const Vector<HNavigationChunk> multipleAgentChunks = BuildChunksAroundOrigin(multipleAgentSettings, shapes);
	const TShared<NavigationScene> scene = CreateScene(multipleAgentSettings, multipleAgentChunks);

	// The second agent only exists some of the time
	LoggingScope loggingScope(*this);
	loggingScope.IgnoreError("Cannot search for agent 1, as navigation was built for only 1 agents.");

	std::atomic<bool> isDone = false;
	std::atomic<u32> queryCount = 0;
	WaitGroup waitGroup;
	for(u32 taskIndex = 0; taskIndex < 4; taskIndex++)
	{
		waitGroup.Increment();
		PostRepeatedQuery([&scene, &queryCount]
		{
			NavigationPathOptions options;
			options.AgentIndex = 1;
			options.MaximumNodeCount = 65535;

			NavigationPath path;
			scene->FindPath(Vector3(-60.0f, 0.0f, -10.0f), Vector3(60.0f, 0.0f, 60.0f), path, options);
			queryCount++;
		}, isDone, waitGroup);
	}

	for(u32 changeIndex = 0; changeIndex < 20 || queryCount < 100; changeIndex++)
	{
		scene->SetSettings(changeIndex % 2 == 0 ? settings : multipleAgentSettings);
		scene->AddChunksAsync(changeIndex % 2 == 0 ? chunks : multipleAgentChunks).BlockUntilComplete();
	}

	isDone = true;
	waitGroup.Wait();
}

void NavigationTestSuite::TestSceneGrowth()
{
	// Very small tiles, so that there are 1024 in each chunk
	NavigationSettings settings = CreateSettings();
	settings.Grid.CellSize = 0.5f;
	settings.Grid.TileCellCount = 8;
	settings.Grid.ChunkTileCount = 32;

	const Vector<HNavigationChunk> chunks = BuildChunksAroundOrigin(settings, { CreatePlane(Vector3::kZero, Vector3::kUnitY) });
	const TShared<NavigationScene> scene = CreateScene(settings, { chunks[0] });

	// Replace some tiles, so that not all have been added only once
	const Vector<NavigationShape> obstacleShapes = { CreatePlane(Vector3::kZero, Vector3::kUnitY), CreateBox(Vector3(-52.0f, -1.0f, -52.0f), Vector3(-50.0f, 2.0f, -50.0f)) };
	scene->AddChunksAsync(NavigationChunk::Build(settings, obstacleShapes, { chunks[0]->GetCoordinates() })).BlockUntilComplete();

	NavigationPathOptions options;
	options.MaximumNodeCount = 65535;

	NavigationPath firstPath;
	const Vector3 corner(-126.0f, 0.0f, -126.0f);
	B3D_TEST_ASSERT(scene->FindPath(corner, Vector3(-2.0f, 0.0f, -2.0f), firstPath, options))

	for(u64 chunkIndex = 1; chunkIndex < chunks.size(); chunkIndex++)
	{
		scene->AddChunksAsync({ chunks[chunkIndex] }).BlockUntilComplete();
		B3D_TEST_ASSERT(scene->IsPathValid(firstPath))
	}

	NavigationPath path;
	B3D_TEST_ASSERT(scene->FindPath(corner, Vector3(126.0f, 0.0f, 126.0f), path, options))
	B3D_TEST_ASSERT(IsPathWalkable(*scene, path, corner, Vector3(126.0f, 0.0f, 126.0f)))
	B3D_TEST_ASSERT(scene->FindPath(corner, Vector3(-2.0f, 0.0f, -2.0f), path, options) && path.Polygons == firstPath.Polygons)

	scene->RemoveChunksAsync({ chunks[0]->GetCoordinates() }).BlockUntilComplete();
	B3D_TEST_ASSERT(!scene->IsPathValid(firstPath))
}

void NavigationTestSuite::TestConcurrentQueries()
{
	NavigationSettings settings = CreateSettings();
	settings.Grid.CellSize = 0.5f;
	settings.Grid.TileCellCount = 8;
	settings.Grid.ChunkTileCount = 16;

	const Vector<HNavigationChunk> chunks = BuildChunksAroundOrigin(settings, { CreatePlane(Vector3::kZero, Vector3::kUnitY) });
	const Vector<HNavigationChunk> obstacleChunks = BuildChunksAroundOrigin(settings, CreateObstacleCourse());
	const TShared<NavigationScene> scene = CreateScene(settings, chunks);

	// The last two chunks change all the time, and cause the scene to grow. The first two stay the same.
	std::atomic<bool> isDone = false;
	std::atomic<u32> failureCount = 0;
	std::atomic<u32> queryCount = 0;
	WaitGroup waitGroup;
	for(u32 taskIndex = 0; taskIndex < 6; taskIndex++)
	{
		waitGroup.Increment();
		PostRepeatedQuery([&scene, &failureCount, &queryCount, taskIndex]
		{
			NavigationPath stablePath;
			const Vector3 stableStart(-60.0f, 0.0f, -10.0f - (float)taskIndex);
			if(!scene->FindPath(stableStart, Vector3(60.0f, 0.0f, -10.0f), stablePath) || GetLength(stablePath) > 125.0f)
				failureCount++;

			// The result depends on which tiles exist at the time, but if there is a path its points are consistent
			NavigationPath path;
			scene->FindPath(stableStart, Vector3(10.0f, 0.0f, 50.0f), path);
			if(path.Status != NavigationPathStatus::NotFound && (path.Points.empty() || (path.Points[0].Position - stableStart).Length() > 0.21f))
				failureCount++;

			NavigationRayHit hit;
			scene->RayCast(Vector3(10.0f, 0.0f, -10.0f), Vector3(10.0f, 0.0f, 60.0f), hit);

			Vector3 point;
			scene->FindNearestPoint(Vector3(10.0f, 0.0f, 10.0f), point);
			queryCount++;
		}, isDone, waitGroup);
	}

	for(u32 changeIndex = 0; changeIndex < 40 || queryCount < 100; changeIndex++)
	{
		const Vector<HNavigationChunk>& addedChunks = changeIndex % 2 == 0 ? obstacleChunks : chunks;
		scene->AddChunksAsync({ addedChunks[2], addedChunks[3] });
		scene->RemoveChunksAsync({ addedChunks[2]->GetCoordinates() }).BlockUntilComplete();
	}

	isDone = true;
	waitGroup.Wait();
	B3D_TEST_ASSERT(failureCount == 0)
}

void NavigationTestSuite::TestContinuousQueries()
{
	NavigationSettings settings = CreateSettings();
	settings.Grid.CellSize = 0.5f;
	settings.Grid.TileCellCount = 8;
	settings.Grid.ChunkTileCount = 16;

	const Vector<HNavigationChunk> chunks = BuildChunksAroundOrigin(settings, { CreatePlane(Vector3::kZero, Vector3::kUnitY) });
	const Vector<HNavigationChunk> obstacleChunks = BuildChunksAroundOrigin(settings, CreateObstacleCourse());
	const TShared<NavigationScene> scene = CreateScene(settings, chunks);

	// Far more than needed, but the change would take even longer if it only got the lock by chance
	const TimePoint timeout = Clock::now() + std::chrono::seconds(5);

	NavigationPath path;
	const TAsyncOp<void> operation = scene->AddChunksAsync(obstacleChunks);
	while(!operation.HasCompleted() && Clock::now() < timeout)
		scene->FindPath(Vector3(-60.0f, 0.0f, -10.0f), Vector3(60.0f, 0.0f, -10.0f), path);

	B3D_TEST_ASSERT(operation.HasCompleted())
	operation.BlockUntilComplete();
}

void NavigationTestSuite::TestDistantScene()
{
	const NavigationSettings settings = CreateSettings();
	const float chunkSize = settings.Grid.GetChunkSize();

	for(const Vector3& center : { Vector3(10000.0f, 200.0f, 10000.0f), Vector3(-10000.0f, 200.0f, 10000.0f), Vector3(-10000.0f, -50.0f, -10000.0f) })
	{
		const Vector<NavigationShape> shapes = {
			CreatePlane(center, Vector3::kUnitY),
			CreateBox(center + Vector3(-1.0f, -1.0f, -60.0f), center + Vector3(1.0f, 3.0f, 5.0f))
		};

		Vector<HNavigationChunk> chunks;
		for(const float x : { -chunkSize, 0.0f, chunkSize })
		{
			for(const float z : { -chunkSize, 0.0f, chunkSize })
				chunks.push_back(NavigationChunk::Build(settings, shapes, { settings.Grid.GetChunkAtPosition(center + Vector3(x, 0.0f, z)) })[0]);
		}

		const TShared<NavigationScene> scene = CreateScene(settings, chunks);
		const Vector3 start = center + Vector3(-20.0f, 0.0f, -20.0f);
		const Vector3 end = center + Vector3(20.0f, 0.0f, -20.0f);

		NavigationPath path;
		B3D_TEST_ASSERT(scene->FindPath(start, end, path))
		B3D_TEST_ASSERT(IsPathWalkable(*scene, path, start, end))
		B3D_TEST_ASSERT(GetLength(path) > 64.0f && GetLength(path) < 70.0f)

		NavigationRayHit hit;
		B3D_TEST_ASSERT(scene->RayCast(start, end, hit) && Math::ApproxEquals(hit.Point.X, center.X - 1.4f, 0.21f) && Math::ApproxEquals(hit.Point.Y, center.Y, 0.11f))
	}
}

void NavigationTestSuite::TestSerialization()
{
	NavigationSettings settings = CreateSettings();
	settings.Grid.CellHeight = 0.15f;
	settings.Grid.CellSize = 0.25f;
	settings.Agents.push_back(NavigationAgentSettings());
	settings.Agents[1].Radius = 0.8f;
	settings.Agents[1].SlopeLimit = Degree(20.0f);

	const Vector<HNavigationChunk> chunks = BuildChunksAroundOrigin(settings, CreateObstacleCourse());
	for(const HNavigationChunk& chunk : chunks)
	{
		B3D_TEST_ASSERT(!chunk->GetTileData(0, 0).IsEmpty())
		B3D_TEST_ASSERT(HaveSameTiles(*chunk, *SaveAndLoad(*chunk)))
	}

	const HNavigationChunk emptyChunk = NavigationChunk::Build(settings, {}, { NavigationGridCoordinates(-3, 7) })[0];
	B3D_TEST_ASSERT(HaveSameTiles(*emptyChunk, *SaveAndLoad(*emptyChunk)))
}
