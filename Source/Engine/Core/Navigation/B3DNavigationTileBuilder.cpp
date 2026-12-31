//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Navigation/B3DNavigationTileBuilder.h"
#include "Allocators/B3DFrameAllocator.h"
#include "B3DApplication.h"
#include "Math/B3DAABox.h"
#include "Math/B3DMath.h"
#include "Mesh/B3DMeshData.h"
#include "Physics/B3DColliderTriangles.h"
#include "Physics/B3DPhysicsMesh.h"
#include "Threading/B3DScheduler.h"
#include "Threading/B3DWaitGroup.h"
#include "ThirdParty/CityHash/city.h"
#include "Utility/B3DBoundingVolumeHierarchy.h"
#include "Utility/B3DScopeGuard.h"

#include <recastnavigation/DetourAlloc.h>
#include <recastnavigation/DetourNavMesh.h>
#include <recastnavigation/DetourNavMeshBuilder.h>
#include <recastnavigation/Recast.h>
#include <recastnavigation/RecastAlloc.h>

using namespace b3d;

// Tiles are built in these stages:
//  - The calling thread finds the shapes that affect each tile.
//  - Tasks decode the collision meshes used by those shapes, one task per mesh.
//  - Tasks build the tiles, one task per tile. A task collects the triangles in the tile once, then builds the tile for each agent.

namespace
{
	/** Part of the input hash of a tile. Increase after a change that makes the builder return different tiles for the same input, such as an update of Recast. */
	constexpr u64 kBuilderVersion = 3;

	/** Largest distance between the outline of a walkable area and its simplified version, in cells. */
	constexpr float kMaximumOutlineError = 1.3f;

	/** Distance between the points at which the height of the ground is sampled, in cells. */
	constexpr float kHeightSampleDistance = 6.0f;

	/** Largest difference between the sampled height of the ground and that of a polygon, in multiples of the cell height. */
	constexpr float kMaximumHeightError = 1.0f;

	/** Area and flag of all polygons. Detour ignores polygons without a flag. */
	constexpr u8 kWalkableArea = 0;
	constexpr u16 kWalkableFlag = 1;

	/** Returns the value that the Y component of the normal of a surface must exceed, so that the agent can walk on it. */
	float GetMinimumWalkableNormalY(const NavigationAgentSettings& agent)
	{
		// Flat ground is walkable even if the limit is zero, but walls never are
		constexpr float kTolerance = 1e-6f;
		return Math::Max(Math::Cos(agent.SlopeLimit) - kTolerance, 0.0f);
	}

	/** Makes Recast and Detour allocate memory through the engine. */
	struct NavigationAllocatorSetup
	{
		NavigationAllocatorSetup()
		{
			rcAllocSetCustom([](size_t size, rcAllocHint) { return B3DAllocate(size); }, [](void* data) { B3DFree(data); });
			dtAllocSetCustom([](size_t size, dtAllocHint) { return B3DAllocate(size); }, [](void* data) { B3DFree(data); });
		}
	};

	const NavigationAllocatorSetup gNavigationAllocatorSetup;

	/** Forwards messages from Recast to the log, together with the tile they are about. */
	class NavigationBuildContext : public rcContext
	{
	public:
		NavigationBuildContext()
		{
			enableTimer(false);
		}

		/** Sets the tile and the agent that messages are about. */
		void SetTile(const Vector3& center, u32 agentIndex)
		{
			mCenter = center;
			mAgentIndex = agentIndex;
		}

		/** Logs an error about the current tile and agent. */
		void LogError(const char* message) const
		{
			B3D_LOG(Error, LogNavigation, "Problem in the navigation tile around X: {0}, Z: {1}, for agent {2}. {3}", mCenter.X, mCenter.Z, mAgentIndex, message);
		}

	protected:
		void doLog(const rcLogCategory category, const char* message, const int length) override
		{
			if(category == RC_LOG_ERROR)
				LogError(message);
		}

	private:
		Vector3 mCenter = Vector3::kZero;
		u32 mAgentIndex = 0;
	};

	/** Triangle of a collision mesh. */
	struct NavigationTriangle
	{
		NavigationTriangle(u32 indexA, u32 indexB, u32 indexC)
			: VertexIndices{ indexA, indexB, indexC }
		{ }

		u32 VertexIndices[3];
	};

	/** Options for the tree that finds the triangles in a tile. Context is an array with the positions of all vertices. */
	struct NavigationTriangleTreeOptions
	{
		enum
		{
			MaximumElementsPerNode = 64
		};

		using SplitType = BoundingVolumeMedianSplit;

		static AABox GetBounds(const NavigationTriangle& triangle, void* context)
		{
			const Vector3* const vertices = (const Vector3*)context;

			AABox bounds(vertices[triangle.VertexIndices[0]], vertices[triangle.VertexIndices[0]]);
			bounds.Merge(vertices[triangle.VertexIndices[1]]);
			bounds.Merge(vertices[triangle.VertexIndices[2]]);

			return bounds;
		}
	};

	using NavigationTriangleTree = TBoundingVolumeHierarchy<NavigationTriangle, NavigationTriangleTreeOptions>;

	/** Triangles of a collision mesh, in the space of the mesh. */
	class NavigationTriangleMesh
	{
	public:
		explicit NavigationTriangleMesh(const TShared<PhysicsMesh>& mesh)
			: mMesh(mesh)
		{ }

		/** Decodes the mesh. Must be called before accessing the triangles. */
		void Initialize()
		{
			ColliderTriangles decodedTriangles;
			decodedTriangles.AddMesh(*mMesh->GetMeshData(), Transform::kIdentity);

			Vector<u32> indices;
			decodedTriangles.Release(mVertices, indices);

			Vector<NavigationTriangle> triangles;
			triangles.reserve(indices.size() / 3);
			for(u64 index = 0; index < indices.size(); index += 3)
				triangles.push_back(NavigationTriangle(indices[index], indices[index + 1], indices[index + 2]));

			mTriangles = NavigationTriangleTree(triangles, mVertices.data());
		}

		/** Returns the positions of all vertices. */
		const Vector<Vector3>& GetVertices() const { return mVertices; }

		/** Returns the triangles. */
		const NavigationTriangleTree& GetTriangles() const { return mTriangles; }

	private:
		TShared<PhysicsMesh> mMesh;
		Vector<Vector3> mVertices;
		NavigationTriangleTree mTriangles;
	};

	/** Shape that affects at least one of the tiles that are being built. */
	struct NavigationTileShape
	{
		/** @p mesh must be the mesh of a mesh shape, and null for other shapes. */
		NavigationTileShape(const NavigationShape& shape, const PhysicsMesh* mesh)
			: Shape(&shape)
		{
			const u64 hashes[] = { shape.GenerateHash(), mesh != nullptr ? mesh->GetContentHash() : 0 };
			Hash = CityHash64((const char*)hashes, sizeof(hashes));
		}

		const NavigationShape* Shape;
		u64 Hash;
		u32 MeshIndex = ~0u; /**< Index into NavigationTileInput::Meshes, if this is a mesh shape. */
	};

	/** Everything that tiles are built from. Doesn't change while tiles are being built. */
	struct NavigationTileInput
	{
		NavigationTileInput(const NavigationSettings& settings)
			: Settings(settings), SettingsHash(settings.GenerateHash()), BorderSize(settings.GetBorderSize())
		{ }

		/** Finds the shapes that affect each of the tiles, and the meshes they use. */
		void AssignShapes(TArrayView<const NavigationShape> shapes, TArrayView<const NavigationGridCoordinates> tiles)
		{
			FrameAllocatorScope frameScope;

			FrameUnorderedMap<NavigationGridCoordinates, u32> tileIndices;
			tileIndices.reserve(tiles.Size());

			NavigationGridCoordinates firstTile = tiles[0];
			NavigationGridCoordinates lastTile = tiles[0];
			for(u32 tileIndex = 0; tileIndex < (u32)tiles.Size(); tileIndex++)
			{
				const NavigationGridCoordinates& tile = tiles[tileIndex];
				B3D_ENSURE(tileIndices.emplace(tile, tileIndex).second); // Each tile must be listed only once

				firstTile = NavigationGridCoordinates(Math::Min(firstTile.X, tile.X), Math::Min(firstTile.Z, tile.Z));
				lastTile = NavigationGridCoordinates(Math::Max(lastTile.X, tile.X), Math::Max(lastTile.Z, tile.Z));
			}

			struct Assignment
			{
				Assignment(u32 tileIndex, u32 shapeIndex)
					: TileIndex(tileIndex), ShapeIndex(shapeIndex)
				{ }

				u32 TileIndex;
				u32 ShapeIndex;
			};

			FrameVector<Assignment> assignments;
			assignments.reserve(shapes.Size());

			TileShapeOffsets.resize(tiles.Size() + 1, 0);

			const float tileSize = Settings.Grid.GetTileSize();
			FrameUnorderedMap<const PhysicsMesh*, u32> meshIndices;
			for(const NavigationShape& shape : shapes)
			{
				AABox bounds;
				TShared<PhysicsMesh> mesh;
				if(const auto* const meshShape = std::get_if<MeshColliderShapeInformation>(&shape.Shape))
				{
					if(!meshShape->Mesh.IsValid())
						continue;

					// Read the handle only once, as the main thread can replace or release the mesh at any time
					mesh = meshShape->Mesh.GetShared();
					if(mesh == nullptr)
						continue;

					bounds = mesh->GetBounds();
					bounds.TransformAffine(shape.WorldTransform.GetMatrix());
				}
				else
					bounds = shape.Shape.CalculateBounds(shape.WorldTransform);

				const float firstX = Math::Floor((bounds.Minimum.X - BorderSize) / tileSize);
				const float firstZ = Math::Floor((bounds.Minimum.Z - BorderSize) / tileSize);
				const float lastX = Math::Floor((bounds.Maximum.X + BorderSize) / tileSize);
				const float lastZ = Math::Floor((bounds.Maximum.Z + BorderSize) / tileSize);

				const bool isOutsideX = lastX < (float)firstTile.X || firstX > (float)lastTile.X;
				const bool isOutsideZ = lastZ < (float)firstTile.Z || firstZ > (float)lastTile.Z;
				if(isOutsideX || isOutsideZ)
					continue;

				// Limited to the area of all tiles, as shapes can be infinite
				const NavigationGridCoordinates firstShapeTile((i32)Math::Max(firstX, (float)firstTile.X), (i32)Math::Max(firstZ, (float)firstTile.Z));
				const NavigationGridCoordinates lastShapeTile((i32)Math::Min(lastX, (float)lastTile.X), (i32)Math::Min(lastZ, (float)lastTile.Z));

				const u32 shapeIndex = (u32)Shapes.size();
				const u64 firstAssignment = assignments.size();
				const u64 shapeTileCount = (u64)(lastShapeTile.X - firstShapeTile.X + 1) * (u64)(lastShapeTile.Z - firstShapeTile.Z + 1);
				if(shapeTileCount <= tiles.Size())
				{
					for(i32 z = firstShapeTile.Z; z <= lastShapeTile.Z; z++)
					{
						for(i32 x = firstShapeTile.X; x <= lastShapeTile.X; x++)
						{
							if(const auto found = tileIndices.find(NavigationGridCoordinates(x, z)); found != tileIndices.end())
								assignments.push_back(Assignment(found->second, shapeIndex));
						}
					}
				}
				else
				{
					for(u32 tileIndex = 0; tileIndex < (u32)tiles.Size(); tileIndex++)
					{
						const NavigationGridCoordinates& tile = tiles[tileIndex];
						if(tile.X >= firstShapeTile.X && tile.X <= lastShapeTile.X && tile.Z >= firstShapeTile.Z && tile.Z <= lastShapeTile.Z)
							assignments.push_back(Assignment(tileIndex, shapeIndex));
					}
				}

				if(assignments.size() == firstAssignment)
					continue;

				NavigationTileShape& tileShape = Shapes.emplace_back(shape, mesh.get());
				if(mesh != nullptr)
				{
					const auto [found, isNew] = meshIndices.emplace(mesh.get(), (u32)Meshes.size());
					tileShape.MeshIndex = found->second;

					if(isNew)
						Meshes.emplace_back(mesh);
				}
			}

			// Count the shapes of each tile, then add up the counts to get the offset of its first shape. Counts are stored one entry
			// later, so that the first offset is zero.
			for(const Assignment& assignment : assignments)
				TileShapeOffsets[assignment.TileIndex + 1]++;

			for(u64 tileIndex = 0; tileIndex < tiles.Size(); tileIndex++)
				TileShapeOffsets[tileIndex + 1] += TileShapeOffsets[tileIndex];

			FrameVector<u32> nextOffsets(TileShapeOffsets.begin(), TileShapeOffsets.end() - 1);
			TileShapeIndices.resize(assignments.size());
			for(const Assignment& assignment : assignments)
				TileShapeIndices[nextOffsets[assignment.TileIndex]++] = assignment.ShapeIndex;
		}

		/** Returns indices of the shapes that affect a tile. */
		TArrayView<const u32> GetTileShapeIndices(u32 tileIndex) const
		{
			return TArrayView<const u32>(TileShapeIndices.data() + TileShapeOffsets[tileIndex], TileShapeOffsets[tileIndex + 1] - TileShapeOffsets[tileIndex]);
		}

		const NavigationSettings& Settings;
		u64 SettingsHash;
		float BorderSize;
		Vector<NavigationTileShape> Shapes;
		Vector<NavigationTriangleMesh> Meshes;
		Vector<u32> TileShapeIndices; /**< Indices into Shapes, sorted by tile. */
		Vector<u32> TileShapeOffsets; /**< For each tile, index into TileShapeIndices of its first shape. Ends with the number of indices. */
	};

	/** Builds tiles one after another, reusing its memory. */
	class NavigationTileWorker
	{
	public:
		NavigationTileWorker() = default;

		/** Builds a tile from the provided shapes, which are indices into NavigationTileInput::Shapes. */
		NavigationTile BuildTile(const NavigationTileInput& input, const NavigationGridCoordinates& coordinates, TArrayView<const u32> shapeIndices)
		{
			const NavigationSettings& settings = input.Settings;

			// Adding the hashes makes the order of the shapes irrelevant
			u64 hashes[] = { kBuilderVersion, input.SettingsHash, 0 };
			for(const u32 shapeIndex : shapeIndices)
				hashes[2] += input.Shapes[shapeIndex].Hash;

			NavigationTile tile;
			tile.Coordinates = coordinates;
			tile.InputHash = CityHash64((const char*)hashes, sizeof(hashes));
			tile.AgentData.Resize(settings.Agents.size());

			// Find the triangles in the tile and the border around it
			const float tileSize = settings.Grid.GetTileSize();

			mTriangles.clear();
			mMinimum = Vector3((float)coordinates.X * tileSize - input.BorderSize, std::numeric_limits<float>::max(), (float)coordinates.Z * tileSize - input.BorderSize);
			mMaximum = Vector3((float)(coordinates.X + 1) * tileSize + input.BorderSize, std::numeric_limits<float>::lowest(), (float)(coordinates.Z + 1) * tileSize + input.BorderSize);

			float maximumAgentHeight = 0.0f;
			float minimumWalkableNormalY = 1.0f;
			for(const NavigationAgentSettings& agent : settings.Agents)
			{
				maximumAgentHeight = Math::Max(maximumAgentHeight, agent.Height);
				minimumWalkableNormalY = Math::Min(minimumWalkableNormalY, GetMinimumWalkableNormalY(agent));
			}

			bool hasPlanes = false;
			for(const u32 shapeIndex : shapeIndices)
			{
				const NavigationTileShape& tileShape = input.Shapes[shapeIndex];
				const Transform& transform = tileShape.Shape->WorldTransform;

				if(tileShape.MeshIndex != ~0u)
					AddMesh(input.Meshes[tileShape.MeshIndex], transform);
				else if(std::holds_alternative<PlaneColliderShapeInformation>(tileShape.Shape->Shape))
				{
					hasPlanes = true;

					// Planes that agents can walk on are needed whole, so they take part in the height of the tile
					const Vector3 normal = transform.GetRotation().Rotate(Vector3::kUnitX);
					if(normal.Y <= minimumWalkableNormalY)
						continue;

					for(u32 cornerIndex = 0; cornerIndex < 4; cornerIndex++)
					{
						const float x = (cornerIndex & 1) != 0 ? mMaximum.X : mMinimum.X;
						const float z = (cornerIndex & 2) != 0 ? mMaximum.Z : mMinimum.Z;
						const Vector3& origin = transform.GetPosition();
						const float y = origin.Y - ((x - origin.X) * normal.X + (z - origin.Z) * normal.Z) / normal.Y;

						mMinimum.Y = Math::Min(mMinimum.Y, y);
						mMaximum.Y = Math::Max(mMaximum.Y, y);
					}
				}
				else
					AddShape(*tileShape.Shape, AABox());
			}

			// Other planes are infinitely high, but matter only where there's something to walk on
			const bool isEmpty = mMinimum.Y > mMaximum.Y;
			if(hasPlanes && !isEmpty)
			{
				mMaximum.Y += maximumAgentHeight;
				const AABox planeBounds(mMinimum, mMaximum);
				for(const u32 shapeIndex : shapeIndices)
				{
					const NavigationShape& shape = *input.Shapes[shapeIndex].Shape;
					if(std::holds_alternative<PlaneColliderShapeInformation>(shape.Shape))
						AddShape(shape, planeBounds);
				}
			}

			if(mTriangles.empty())
				return tile;

			for(u32 agentIndex = 0; agentIndex < (u32)settings.Agents.size(); agentIndex++)
			{
				mContext.SetTile(Vector3(((float)coordinates.X + 0.5f) * tileSize, 0.0f, ((float)coordinates.Z + 0.5f) * tileSize), agentIndex);

				BuildAgentData(settings.Grid, settings.Agents[agentIndex], coordinates, tile.AgentData[agentIndex]);
			}

			return tile;
		}

	private:
		/** Adds triangles of a mesh. */
		void AddMesh(const NavigationTriangleMesh& mesh, const Transform& transform)
		{
			const Vector<Vector3>& vertices = mesh.GetVertices();
			const Matrix4 matrix = transform.GetMatrix();

			// Mirroring turns the triangles inside out
			const Vector3& scale = transform.GetScale();
			const bool isMirrored = scale.X * scale.Y * scale.Z < 0.0f;

			NavigationTriangleTree::NodeIterator nodeIterator(mesh.GetTriangles());
			while(nodeIterator.MoveNext())
			{
				AABox bounds = nodeIterator.GetCurrent().GetBounds();
				bounds.TransformAffine(matrix);
				if(!OverlapsTile(bounds.Minimum, bounds.Maximum))
					continue;

				for(const NavigationTriangle& triangle : nodeIterator.GetElements())
				{
					const Vector3 a = matrix.MultiplyAffine(vertices[triangle.VertexIndices[0]]);
					const Vector3 b = matrix.MultiplyAffine(vertices[triangle.VertexIndices[1]]);
					const Vector3 c = matrix.MultiplyAffine(vertices[triangle.VertexIndices[2]]);

					if(isMirrored)
						AddTriangle(a, c, b);
					else
						AddTriangle(a, b, c);
				}

				nodeIterator.PushChildren();
			}
		}

		/** Adds triangles of a shape that isn't a mesh. */
		void AddShape(const NavigationShape& shape, const AABox& planeBounds)
		{
			// TODO - Generate world space triangles once per shape and share them between tiles, instead of generating them for each tile
			mShapeTriangles.Clear();
			mShapeTriangles.AddShape(shape.Shape, shape.WorldTransform, planeBounds);

			const Vector<Vector3>& vertices = mShapeTriangles.GetVertices();
			const Vector<u32>& indices = mShapeTriangles.GetIndices();
			for(u64 index = 0; index < indices.size(); index += 3)
				AddTriangle(vertices[indices[index]], vertices[indices[index + 1]], vertices[indices[index + 2]]);
		}

		/** Adds a triangle with clockwise winding, if it overlaps the tile. */
		void AddTriangle(const Vector3& a, const Vector3& b, const Vector3& c)
		{
			const Vector3 minimum = Vector3::Min(Vector3::Min(a, b), c);
			const Vector3 maximum = Vector3::Max(Vector3::Max(a, b), c);
			if(!OverlapsTile(minimum, maximum))
				return;

			mMinimum.Y = Math::Min(mMinimum.Y, minimum.Y);
			mMaximum.Y = Math::Max(mMaximum.Y, maximum.Y);

			// Recast expects counterclockwise winding
			mTriangles.push_back(a);
			mTriangles.push_back(c);
			mTriangles.push_back(b);
		}

		/** Checks if bounds overlap the tile and its border horizontally. */
		bool OverlapsTile(const Vector3& minimum, const Vector3& maximum) const
		{
			return minimum.X <= mMaximum.X && maximum.X >= mMinimum.X && minimum.Z <= mMaximum.Z && maximum.Z >= mMinimum.Z;
		}

		/** Builds the data of a tile for one agent from the collected triangles. Leaves the output empty if there's no place to walk, or if the tile can't be built. */
		void BuildAgentData(const NavigationGridSettings& grid, const NavigationAgentSettings& agent, const NavigationGridCoordinates& coordinates, Vector<u8>& outData)
		{
			const i32 radiusCellCount = (i32)agent.GetRadiusCellCount(grid);
			const i32 heightCellCount = (i32)agent.GetHeightCellCount(grid);
			const i32 stepCellCount = (i32)agent.GetStepCellCount(grid);
			const i32 borderCellCount = (i32)agent.GetBorderCellCount(grid);
			const i32 fieldCellCount = (i32)grid.TileCellCount + 2 * borderCellCount;

			// Heights start at a multiple of the cell height, so that they are rounded the same in neighboring tiles
			const float tileSize = grid.GetTileSize();
			const float borderSize = (float)borderCellCount * grid.CellSize;
			const Vector3 cornerOffset(-borderSize, 0.0f, -borderSize);
			const Vector3 minimum = Vector3((float)coordinates.X * tileSize, Math::Floor(mMinimum.Y / grid.CellHeight) * grid.CellHeight, (float)coordinates.Z * tileSize) + cornerOffset;
			const Vector3 maximum = Vector3((float)(coordinates.X + 1) * tileSize, mMaximum.Y + grid.CellHeight, (float)(coordinates.Z + 1) * tileSize) - cornerOffset;

			if(maximum.Y - minimum.Y > (float)RC_SPAN_MAX_HEIGHT * grid.CellHeight)
			{
				mContext.LogError("The difference between its lowest and highest point is too large. Use a larger cell height.");
				return;
			}

			// Split the solid space above each cell into vertical spans
			const u32 triangleCount = (u32)mTriangles.size() / 3;
			const float minimumWalkableNormalY = GetMinimumWalkableNormalY(agent);

			mTriangleAreas.resize(triangleCount);
			for(u32 triangleIndex = 0; triangleIndex < triangleCount; triangleIndex++)
			{
				const Vector3* const triangle = &mTriangles[(u64)triangleIndex * 3];
				const Vector3 normal = Vector3::Cross(triangle[1] - triangle[0], triangle[2] - triangle[0]);
				const bool isWalkable = normal.Y > normal.Length() * minimumWalkableNormalY;

				mTriangleAreas[triangleIndex] = isWalkable ? RC_WALKABLE_AREA : RC_NULL_AREA;
			}

			rcHeightfield heightField;
			if(!rcCreateHeightfield(&mContext, heightField, fieldCellCount, fieldCellCount, &minimum.X, &maximum.X, grid.CellSize, grid.CellHeight))
				return;

			if(!rcRasterizeTriangles(&mContext, &mTriangles[0].X, mTriangleAreas.data(), (i32)triangleCount, heightField, stepCellCount))
				return;

			// The ledge filter compares the heights of cells on both sides of a cell, which on a slope differ more than those of cells next
			// to each other. Without the larger limit it would remove slopes that the agent can walk on.
			const i32 slopeCellCount = (i32)Math::Ceil(2.0f * grid.CellSize * Math::Tan(agent.SlopeLimit) / grid.CellHeight);
			const i32 ledgeCellCount = Math::Max(stepCellCount, Math::Min(slopeCellCount, 2 * stepCellCount));

			rcFilterLowHangingWalkableObstacles(&mContext, stepCellCount, heightField);
			rcFilterLedgeSpans(&mContext, heightCellCount, ledgeCellCount, heightField);
			rcFilterWalkableLowHeightSpans(&mContext, heightCellCount, heightField);

			if(rcGetHeightFieldSpanCount(&mContext, heightField) == 0)
				return;

			// Turn the spans into the free space above them, and find the areas that the center of the agent can be in
			rcCompactHeightfield openHeightField;
			if(!rcBuildCompactHeightfield(&mContext, heightCellCount, stepCellCount, heightField, openHeightField))
				return;

			if(!rcErodeWalkableArea(&mContext, radiusCellCount, openHeightField) || !rcBuildRegionsMonotone(&mContext, openHeightField, borderCellCount, 0, 0))
				return;

			// Turn the outlines of the areas into polygons
			rcContourSet outlines;
			if(!rcBuildContours(&mContext, openHeightField, kMaximumOutlineError, 0, outlines) || outlines.nconts == 0)
				return;

			rcPolyMesh polygons;
			if(!rcBuildPolyMesh(&mContext, outlines, DT_VERTS_PER_POLYGON, polygons) || polygons.npolys == 0)
				return;

			rcPolyMeshDetail* const heightDetails = rcAllocPolyMeshDetail();
			ScopeGuard freeHeightDetails([heightDetails]() { rcFreePolyMeshDetail(heightDetails); });
			if(!rcBuildPolyMeshDetail(&mContext, polygons, openHeightField, kHeightSampleDistance * grid.CellSize, kMaximumHeightError * grid.CellHeight, *heightDetails))
				return;

			std::fill_n(polygons.areas, polygons.npolys, kWalkableArea);
			std::fill_n(polygons.flags, polygons.npolys, kWalkableFlag);

			dtNavMeshCreateParams parameters = {};
			parameters.verts = polygons.verts;
			parameters.vertCount = polygons.nverts;
			parameters.polys = polygons.polys;
			parameters.polyFlags = polygons.flags;
			parameters.polyAreas = polygons.areas;
			parameters.polyCount = polygons.npolys;
			parameters.nvp = polygons.nvp;
			parameters.detailMeshes = heightDetails->meshes;
			parameters.detailVerts = heightDetails->verts;
			parameters.detailVertsCount = heightDetails->nverts;
			parameters.detailTris = heightDetails->tris;
			parameters.detailTriCount = heightDetails->ntris;
			parameters.tileX = coordinates.X;
			parameters.tileY = coordinates.Z;
			std::copy_n(polygons.bmin, 3, parameters.bmin);
			std::copy_n(polygons.bmax, 3, parameters.bmax);
			parameters.walkableHeight = agent.Height;
			parameters.walkableRadius = agent.Radius;
			parameters.walkableClimb = agent.StepHeight;
			parameters.cs = grid.CellSize;
			parameters.ch = grid.CellHeight;
			parameters.buildBvTree = true;

			u8* data = nullptr;
			i32 dataSize = 0;
			if(!dtCreateNavMeshData(&parameters, &data, &dataSize))
			{
				mContext.LogError("It has too many vertices. Use smaller tiles or larger cells.");
				return;
			}

			outData.assign(data, data + dataSize);
			dtFree(data);
		}

		NavigationBuildContext mContext;
		ColliderTriangles mShapeTriangles;
		Vector<Vector3> mTriangles; /**< World space corners of the triangles in the current tile, three for each. */
		Vector<u8> mTriangleAreas; /**< For each triangle, whether the current agent can walk on it. */
		Vector3 mMinimum = Vector3::kZero; /**< Bounds of the current tile and its border. The height covers the collected triangles. */
		Vector3 mMaximum = Vector3::kZero;
	};

	/**
	 * Calls @p fnProcessItem with every index below @p itemCount, and returns once all calls are done. Each worker processes one item
	 * at a time, and lets other tasks of the scheduler run in between.
	 */
	template<class FunctionType>
	void ProcessInTasks(u32 itemCount, u32 workerCount, const char* taskName, const FunctionType& fnProcessItem)
	{
		Scheduler& scheduler = GetApplication().GetTaskScheduler();
		WaitGroup waitGroup(workerCount);
		std::atomic<u32> nextItemIndex = 0;

		Function<void(u32)> fnRunWorker = [&fnRunWorker, &fnProcessItem, &scheduler, &waitGroup, &nextItemIndex, itemCount, taskName](u32 workerIndex)
		{
			const u32 itemIndex = nextItemIndex++;
			if(itemIndex < itemCount)
			{
				fnProcessItem(itemIndex, workerIndex);
				scheduler.Post(SchedulerTask([&fnRunWorker, workerIndex]() { fnRunWorker(workerIndex); }, taskName));
			}
			else
				waitGroup.NotifyDone();
		};

		for(u32 workerIndex = 0; workerIndex < workerCount; workerIndex++)
			scheduler.Post(SchedulerTask([&fnRunWorker, workerIndex]() { fnRunWorker(workerIndex); }, taskName));

		waitGroup.Wait();
	}
} // namespace

Vector<NavigationTile> NavigationTileBuilder::BuildTiles(const NavigationSettings& settings, TArrayView<const NavigationShape> shapes, TArrayView<const NavigationGridCoordinates> tiles)
{
	if(tiles.IsEmpty())
		return {};

	NavigationTileInput input(settings);
	input.AssignShapes(shapes, tiles);

	const u32 maximumWorkerCount = Math::Max(GetApplication().GetTaskScheduler().GetInformation().InternalWorkerThreadCount, 1u);
	const u32 meshCount = (u32)input.Meshes.size();
	ProcessInTasks(meshCount, Math::Min(meshCount, maximumWorkerCount), "Decode navigation mesh", [&input](u32 meshIndex, u32 workerIndex)
	{
		input.Meshes[meshIndex].Initialize();
	});

	const u32 tileCount = (u32)tiles.Size();
	const u32 workerCount = Math::Min(tileCount, maximumWorkerCount);
	Vector<NavigationTile> output(tileCount);
	Vector<NavigationTileWorker> workers(workerCount);
	ProcessInTasks(tileCount, workerCount, "Build navigation tile", [&input, &tiles, &workers, &output](u32 tileIndex, u32 workerIndex)
	{
		output[tileIndex] = workers[workerIndex].BuildTile(input, tiles[tileIndex], input.GetTileShapeIndices(tileIndex));
	});

	return output;
}
