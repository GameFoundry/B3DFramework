//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Navigation/B3DNavigationGraph.h"
#include "B3DApplication.h"
#include "Navigation/B3DNavigationChunk.h"
#include "Threading/B3DScheduler.h"

#include <recastnavigation/DetourCommon.h>
#include <recastnavigation/DetourNavMesh.h>
#include <recastnavigation/DetourNavMeshQuery.h>

using namespace b3d;

namespace
{
	constexpr u32 kInitialTileCapacity = 1024;
	constexpr u32 kMinimumNodeCount = 64;
	constexpr u32 kMaximumNodeCount = 65535; // Largest number of nodes supported by Detour
	constexpr u32 kSearchSliceNodeCount = 128; // Number of nodes to visit before a search lets other threads change the tiles
	constexpr u32 kMaximumInterruptedSearchCount = 3;
	constexpr u32 kMaximumIdleNodeCount = 128 * 1024; // Limits the memory of idle searches to about 8 MB
	constexpr u32 kRayCastPolygonCount = 64; // Number of polygons a ray can visit before it must be cast again
	constexpr float kRayCastStartOffset = 0.01f; // Distance to move the start of a ray away from the edge of a polygon

	/** Finds the point on the ground that is closest to a position, among those that are within the search distance. */
	class NearestPointQuery : public dtPolyQuery
	{
	public:
		NearestPointQuery(const dtNavMeshQuery& query, const Vector3& position, const NavigationQueryOptions& options)
			: mQuery(query), mPosition(position), mSearchRadiusSquared(options.SearchRadius * options.SearchRadius), mSearchHeight(options.SearchHeight)
		{ }

		void process(const dtMeshTile* tile, dtPoly** polygons, dtPolyRef* references, int count) override
		{
			for(i32 polygonIndex = 0; polygonIndex < count; polygonIndex++)
			{
				Vector3 point;
				bool isAboveOrBelow = false;
				if(dtStatusFailed(mQuery.closestPointOnPoly(references[polygonIndex], &mPosition.X, &point.X, &isAboveOrBelow)))
					continue;

				const Vector3 offset = point - mPosition;
				if(offset.X * offset.X + offset.Z * offset.Z > mSearchRadiusSquared || Math::Abs(offset.Y) > mSearchHeight)
					continue;

				// Prefer the ground directly below or above the position, so that a closer edge of a step next to it isn't picked instead
				float distanceSquared = offset.SquaredLength();
				if(isAboveOrBelow)
				{
					const float distance = Math::Max(0.0f, Math::Abs(offset.Y) - tile->header->walkableClimb);
					distanceSquared = distance * distance;
				}

				if(distanceSquared < mNearestDistanceSquared)
				{
					mNearestDistanceSquared = distanceSquared;
					NearestPolygon = references[polygonIndex];
					NearestPoint = point;
				}
			}
		}

		dtPolyRef NearestPolygon = 0;
		Vector3 NearestPoint = Vector3::kZero;

	private:
		const dtNavMeshQuery& mQuery;
		Vector3 mPosition;
		float mSearchRadiusSquared;
		float mSearchHeight;
		float mNearestDistanceSquared = std::numeric_limits<float>::max();
	};
} // namespace

/** Connected tiles of one kind of agent, and the memory they are stored in. */
struct NavigationGraph::AgentTiles
{
	/** Creates an object without tiles. @p capacity is the largest number of tiles it can store. */
	AgentTiles(const NavigationGridSettings& grid, u32 capacity, u64 id)
		: Id(id), Capacity(capacity)
	{
		dtNavMeshParams parameters = {};
		parameters.tileWidth = grid.GetTileSize();
		parameters.tileHeight = grid.GetTileSize();
		parameters.maxTiles = (i32)capacity;
		parameters.maxPolys = 1 << DT_POLY_BITS;

		Mesh.init(&parameters);
	}

	~AgentTiles()
	{
		const dtNavMesh& mesh = Mesh;
		for(i32 slotIndex = 0; slotIndex < mesh.getMaxTiles(); slotIndex++)
		{
			// The data pointer of an empty slot isn't cleared, so it can't be used to check if there is a tile
			const dtMeshTile* const tile = mesh.getTile(slotIndex);
			if(tile->header != nullptr)
				B3DFree(tile->data);
		}
	}

	/**
	 * Adds a tile. Takes ownership of @p data, unless zero is returned because the tile couldn't be added. If @p reference isn't zero the tile gets that reference, which must belong to an empty
	 * slot.
	 */
	dtTileRef AddTile(u8* data, u32 size, dtTileRef reference = 0)
	{
		dtTileRef output = 0;
		if(dtStatusFailed(Mesh.addTile(data, (i32)size, 0, reference, &output)))
			return 0;

		Count++;
		return output;
	}

	/** Removes a tile and returns its data, which the caller must free. */
	u8* RemoveTile(dtTileRef reference)
	{
		u8* data = nullptr;
		Mesh.removeTile(reference, &data, nullptr);
		Count--;

		return data;
	}

	dtNavMesh Mesh;
	const u64 Id; /**< Unique among the agents and settings of all graphs. */
	const u32 Capacity;
	u32 Count = 0;
};

/** Memory needed by a single query. */
struct NavigationGraph::Search
{
	Search(u32 maximumNodeCount)
		: MaximumNodeCount(maximumNodeCount)
	{ }

	/** Returns the polygon closest to a position and the closest point on it, or zero if there is none within the search distance. */
	dtPolyRef FindNearestPolygon(const Vector3& position, const NavigationQueryOptions& options, Vector3& outPoint) const
	{
		const Vector3 extents(options.SearchRadius, options.SearchHeight, options.SearchRadius);

		NearestPointQuery nearestPointQuery(Query, position, options);
		Query.queryPolygons(&position.X, &extents.X, &Filter, &nearestPointQuery);
		outPoint = nearestPointQuery.NearestPoint;

		return nearestPointQuery.NearestPolygon;
	}

	const u32 MaximumNodeCount;
	dtNavMeshQuery Query;
	dtQueryFilter Filter;
	Vector<dtPolyRef> Polygons; /**< Polygons of the path. */
	Vector<Vector3> Points; /**< Points of the path. */
};

/** Locks the graph for reading and provides the memory for a query, for as long as the object exists. */
class NavigationGraph::SearchScope
{
public:
	SearchScope(const NavigationGraph& graph, u32 agentIndex, u32 maximumNodeCount = kMinimumNodeCount)
		: mGraph(graph), mLock(graph.LockForReading())
	{
		if(mGraph.mAgentTiles.empty())
			return;

		if(agentIndex >= mGraph.mAgentTiles.size())
		{
			B3D_LOG(Error, LogNavigation, "Cannot search for agent {0}, as navigation was built for only {1} agents.", agentIndex, mGraph.mAgentTiles.size());
			return;
		}

		// Powers of two, so that searches with similar limits can use the same memory
		maximumNodeCount = Math::Min(dtNextPow2(Math::Clamp(maximumNodeCount, kMinimumNodeCount, kMaximumNodeCount)), kMaximumNodeCount);
		{
			Lock lock(mGraph.mIdleSearchMutex);
			for(u64 searchIndex = mGraph.mIdleSearches.size(); searchIndex > 0; searchIndex--)
			{
				TUnique<Search>& idleSearch = mGraph.mIdleSearches[searchIndex - 1];
				if(idleSearch->MaximumNodeCount != maximumNodeCount)
					continue;

				mSearch = std::move(idleSearch);
				mGraph.mIdleSearches.erase(mGraph.mIdleSearches.begin() + (searchIndex - 1));
				mGraph.mIdleNodeCount -= maximumNodeCount;
				break;
			}
		}

		if(mSearch == nullptr)
			mSearch = B3DMakeUnique<Search>(maximumNodeCount);

		mAgentIndex = agentIndex;
		mAgentTiles = mGraph.mAgentTiles[mAgentIndex].get();
		mAgentTilesVersion = mGraph.mAgentTilesVersion;
		mSearch->Query.init(&mAgentTiles->Mesh, (i32)maximumNodeCount);
	}

	~SearchScope()
	{
		if(mSearch == nullptr)
			return;

		TInlineArray<TUnique<Search>, 4> removedSearches; // Before the lock, so that their memory is freed after it is released
		Lock lock(mGraph.mIdleSearchMutex);
		while(mGraph.mIdleNodeCount + mSearch->MaximumNodeCount > kMaximumIdleNodeCount)
		{
			mGraph.mIdleNodeCount -= mGraph.mIdleSearches.front()->MaximumNodeCount;
			removedSearches.Add(std::move(mGraph.mIdleSearches.front()));
			mGraph.mIdleSearches.erase(mGraph.mIdleSearches.begin());
		}

		mGraph.mIdleNodeCount += mSearch->MaximumNodeCount;
		mGraph.mIdleSearches.push_back(std::move(mSearch));
	}

	Search* operator->() const { return mSearch.get(); }

	/** Returns false if there is nothing to search, because there are no chunks or the options aren't valid. */
	bool IsValid() const { return mAgentTiles != nullptr; }

	/** Returns the tiles to search. */
	const AgentTiles& GetAgentTiles() const { return *mAgentTiles; }

	/** Lets other threads change the tiles. Returns false if a search that is in progress must start over, because the tiles are now stored in another object. Check IsValid() again in that case. */
	bool AllowChanges()
	{
		mLock.unlock();
		mLock = mGraph.LockForReading();

		if(mAgentTilesVersion == mGraph.mAgentTilesVersion)
			return true;

		mAgentTilesVersion = mGraph.mAgentTilesVersion;
		mAgentTiles = mAgentIndex < mGraph.mAgentTiles.size() ? mGraph.mAgentTiles[mAgentIndex].get() : nullptr;
		if(mAgentTiles != nullptr)
			mSearch->Query.init(&mAgentTiles->Mesh, (i32)mSearch->MaximumNodeCount);

		return false;
	}

private:
	const NavigationGraph& mGraph;
	TUnique<Search> mSearch;
	SharedLock mLock; // After mSearch, so that it is released before the memory of the search is freed
	u32 mAgentIndex = 0;
	const AgentTiles* mAgentTiles = nullptr;
	u64 mAgentTilesVersion = 0;
};

NavigationGraph::NavigationGraph(const NavigationSettings& settings)
	: mSettings(settings), mSettingsHash(settings.GenerateHash())
{ }

NavigationGraph::~NavigationGraph() = default;

SharedLock NavigationGraph::LockForReading() const
{
	// Note: We might want to yield the fiber here, to let other tasks work on this thread while we wait. But waits here are likely very short.
	if(!mIsChangeWaiting)
	{
		SharedLock lock(mMutex, std::try_to_lock);
		if(lock.owns_lock())
			return lock;
	}

	mWaitingQueryCount++;
	mIsChangeWaiting.wait(true);
	SharedLock lock(mMutex);

	if(--mWaitingQueryCount == 0)
		mWaitingQueryCount.notify_one();

	return lock;
}

UniqueLock NavigationGraph::LockForWriting() const
{
	// The mutex doesn't guarantee any order. Without taking turns, changes could keep a query waiting, or queries that run all the time could keep a change waiting.
	for(u32 waitingQueryCount = mWaitingQueryCount; waitingQueryCount > 0; waitingQueryCount = mWaitingQueryCount)
		mWaitingQueryCount.wait(waitingQueryCount);

	mIsChangeWaiting = true;
	UniqueLock lock(mMutex);
	mIsChangeWaiting = false;
	mIsChangeWaiting.notify_all();

	return lock;
}

TAsyncOp<void> NavigationGraph::QueueChange(Vector<TShared<NavigationChunk>> addedChunks, Vector<NavigationGridCoordinates> removedChunks)
{
	Change change;
	change.AddedChunks = std::move(addedChunks);
	change.RemovedChunks = std::move(removedChunks);

	const TAsyncOp<void> operation = change.Operation;
	QueueChange(std::move(change));

	return operation;
}

void NavigationGraph::QueueSettingsChange(const NavigationSettings& settings)
{
	Change change;
	change.Settings = settings;

	QueueChange(std::move(change));
}

void NavigationGraph::QueueChange(Change change)
{
	{
		Lock lock(mChangeMutex);
		mQueuedChanges.push_back(std::move(change));

		if(mIsApplyingChanges)
			return;

		mIsApplyingChanges = true;
	}

	GetApplication().GetTaskScheduler().Post(SchedulerTask([graph = shared_from_this()] { graph->ApplyQueuedChanges(); }, "Change navigation tiles"));
}

void NavigationGraph::ApplyQueuedChanges()
{
	while(true)
	{
		Change change;
		{
			Lock lock(mChangeMutex);
			if(mQueuedChanges.empty())
			{
				mIsApplyingChanges = false;
				return;
			}

			change = std::move(mQueuedChanges.front());
			mQueuedChanges.pop_front();
		}

		if(change.Settings && !mIsStopped)
		{
			if(!mChunks.empty())
				B3D_LOG(Info, LogNavigation, "Removing {0} navigation chunks, as the settings of the scene have changed. Build them again.", mChunks.size());

			mSettings = std::move(*change.Settings);
			mSettingsHash = mSettings.GenerateHash();
			mChunks.clear();

			Vector<TUnique<AgentTiles>> agentTiles;
			UniqueLock lock = LockForWriting();
			std::swap(mAgentTiles, agentTiles);
			mAgentTilesVersion++;
			lock.unlock(); // Before the old tiles are freed
		}

		for(TShared<NavigationChunk>& chunk : change.AddedChunks)
		{
			if(!mIsStopped)
				ReplaceChunk(chunk->GetCoordinates(), chunk.get());

			// Release before the operation completes, so that the caller can rely on the chunk not being in use anymore
			chunk = nullptr;
		}

		for(const NavigationGridCoordinates& coordinates : change.RemovedChunks)
		{
			if(!mIsStopped)
				ReplaceChunk(coordinates, nullptr);
		}

		change.Operation.CompleteOperation();
	}
}

void NavigationGraph::ReplaceChunk(const NavigationGridCoordinates& coordinates, const NavigationChunk* chunk)
{
	if(chunk != nullptr && chunk->GetSettings().GenerateHash() != mSettingsHash)
	{
		B3D_LOG(Error, LogNavigation, "Cannot add the navigation chunk at X: {0}, Z: {1}, as it was built with different settings than those of the scene. Build it again.", coordinates.X, coordinates.Z);
		return;
	}

	if(chunk != nullptr && mAgentTiles.empty())
	{
		if(!mSettings.Validate())
			return;

		static std::atomic<u64> sNextAgentTilesId = 1;

		Vector<TUnique<AgentTiles>> agentTiles;
		agentTiles.reserve(mSettings.Agents.size());
		for(u64 agentIndex = 0; agentIndex < mSettings.Agents.size(); agentIndex++)
			agentTiles.push_back(B3DMakeUnique<AgentTiles>(mSettings.Grid, kInitialTileCapacity, sNextAgentTilesId++));

		const UniqueLock lock = LockForWriting();
		mAgentTiles = std::move(agentTiles);
		mAgentTilesVersion++;
	}

	const auto foundChunk = mChunks.find(coordinates);
	const bool isNewChunk = foundChunk == mChunks.end();
	if(isNewChunk && chunk == nullptr)
		return;

	const u32 agentCount = (u32)mAgentTiles.size();
	const u32 tileCount = mSettings.Grid.ChunkTileCount * mSettings.Grid.ChunkTileCount;

	ChunkTiles& chunkTiles = isNewChunk ? mChunks[coordinates] : foundChunk->second;
	if(isNewChunk)
	{
		chunkTiles.InputHashes.resize(tileCount, 0);
		chunkTiles.References.resize(tileCount * agentCount, 0);
	}

	for(u32 tileIndex = 0; tileIndex < tileCount; tileIndex++)
	{
		if(mIsStopped)
			return;

		u64 inputHash = chunk != nullptr ? chunk->GetTileInputHash(tileIndex) : 0;
		if(chunk != nullptr && inputHash == chunkTiles.InputHashes[tileIndex])
			continue;

		for(u32 agentIndex = 0; agentIndex < agentCount; agentIndex++)
		{
			TUnique<AgentTiles>& agentTiles = mAgentTiles[agentIndex];
			u64& reference = chunkTiles.References[tileIndex * agentCount + agentIndex];

			const TArrayView<const u8> chunkData = chunk != nullptr ? chunk->GetTileData(tileIndex, agentIndex) : TArrayView<const u8>();
			if(chunkData.IsEmpty() && reference == 0)
				continue;

			// Detour writes the connections between tiles to the data, so each graph needs its own
			u8* data = nullptr;
			if(!chunkData.IsEmpty())
			{
				data = (u8*)B3DAllocate(chunkData.Size());
				memcpy(data, chunkData.data(), chunkData.Size());
			}

			// Detour can't store more tiles than it was created with. Copy the tiles into a larger object, during which they can still be searched. All tiles keep their references, which is only
			// possible because no slot is empty, as an empty slot would forget which references it already used.
			if(data != nullptr && reference == 0 && agentTiles->Count == agentTiles->Capacity)
			{
				TUnique<AgentTiles> largerAgentTiles = B3DMakeUnique<AgentTiles>(mSettings.Grid, agentTiles->Capacity * 2, agentTiles->Id);

				const dtNavMesh& mesh = agentTiles->Mesh;
				for(i32 slotIndex = 0; slotIndex < mesh.getMaxTiles(); slotIndex++)
				{
					const dtMeshTile* const tile = mesh.getTile(slotIndex);
					u8* const tileData = (u8*)B3DAllocate(tile->dataSize);
					memcpy(tileData, tile->data, tile->dataSize);

					largerAgentTiles->AddTile(tileData, (u32)tile->dataSize, mesh.getTileRef(tile));
				}

				UniqueLock lock = LockForWriting();
				std::swap(agentTiles, largerAgentTiles);
				mAgentTilesVersion++;
				lock.unlock(); // Before the old tiles are freed
			}

			u8* removedData = nullptr;
			{
				const UniqueLock lock = LockForWriting();
				if(reference != 0)
					removedData = agentTiles->RemoveTile(reference);

				reference = data != nullptr ? agentTiles->AddTile(data, (u32)chunkData.Size()) : 0;
			}

			B3DFree(removedData);

			if(data != nullptr && reference == 0)
			{
				B3D_LOG(Error, LogNavigation, "Tile {0} of the navigation chunk at X: {1}, Z: {2} isn't valid for agent {3}. Build the chunk again.", tileIndex, coordinates.X, coordinates.Z, agentIndex);
				B3DFree(data);
				inputHash = 0; // So that the tile isn't skipped when the chunk is added again
			}
		}

		chunkTiles.InputHashes[tileIndex] = inputHash;
	}

	if(chunk == nullptr)
		mChunks.erase(foundChunk);
}

void NavigationGraph::StopChanges()
{
	mIsStopped = true;
}

bool NavigationGraph::FindPath(const Vector3& start, const Vector3& end, NavigationPath& outPath, const NavigationPathOptions& options) const
{
	outPath.Status = NavigationPathStatus::NotFound;
	outPath.Points.clear();
	outPath.Polygons.clear();
	outPath.GroundId = 0;

	SearchScope search(*this, options.AgentIndex, options.MaximumNodeCount);
	if(!search.IsValid())
		return false;

	// A path has at most one polygon per node, and at most one point per polygon plus the start and the end
	search->Polygons.resize(search->MaximumNodeCount);
	search->Points.resize(search->MaximumNodeCount + 2);

	Vector3 startPoint;
	Vector3 endPoint;
	dtStatus status = DT_FAILURE;
	i32 polygonCount = 0;

	// Start over if a polygon that is needed was removed during the search. The last attempt keeps the lock, so that it always finishes.
	for(u32 attemptIndex = 0; attemptIndex <= kMaximumInterruptedSearchCount && polygonCount == 0; attemptIndex++)
	{
		if(!search.IsValid())
			return false;

		const dtPolyRef startPolygon = search->FindNearestPolygon(start, options, startPoint);
		const dtPolyRef endPolygon = search->FindNearestPolygon(end, options, endPoint);
		if(startPolygon == 0 || endPolygon == 0)
			return false;

		const bool isInterruptible = attemptIndex < kMaximumInterruptedSearchCount;
		bool isInterrupted = false;

		status = search->Query.initSlicedFindPath(startPolygon, endPolygon, &startPoint.X, &endPoint.X, &search->Filter);
		while(dtStatusInProgress(status) && !isInterrupted)
		{
			status = search->Query.updateSlicedFindPath((i32)kSearchSliceNodeCount, nullptr);
			if(dtStatusInProgress(status) && isInterruptible)
				isInterrupted = !search.AllowChanges();
		}

		if(isInterrupted || dtStatusFailed(status))
			continue;

		status = search->Query.finalizeSlicedFindPath(search->Polygons.data(), &polygonCount, (i32)search->Polygons.size());

		const dtNavMesh& mesh = search.GetAgentTiles().Mesh;
		if(!std::all_of(search->Polygons.begin(), search->Polygons.begin() + polygonCount, [&mesh](dtPolyRef polygon) { return mesh.isValidPolyRef(polygon); }))
			polygonCount = 0;
	}

	if(polygonCount == 0)
		return false;

	if(!dtStatusDetail(status, DT_PARTIAL_RESULT))
		outPath.Status = NavigationPathStatus::Complete;
	else
	{
		outPath.Status = dtStatusDetail(status, DT_OUT_OF_NODES) ? NavigationPathStatus::SearchLimitReached : NavigationPathStatus::Partial;

		const Vector3 unreachablePoint = endPoint;
		search->Query.closestPointOnPoly(search->Polygons[polygonCount - 1], &unreachablePoint.X, &endPoint.X, nullptr);
	}

	i32 pointCount = 0;
	search->Query.findStraightPath(&startPoint.X, &endPoint.X, search->Polygons.data(), polygonCount, &search->Points[0].X, nullptr, nullptr, &pointCount, (i32)search->Points.size());

	outPath.Points.assign(search->Points.begin(), search->Points.begin() + pointCount);
	outPath.Polygons.assign(search->Polygons.begin(), search->Polygons.begin() + polygonCount);
	outPath.GroundId = search.GetAgentTiles().Id;

	return outPath.Status == NavigationPathStatus::Complete;
}

bool NavigationGraph::FindNearestPoint(const Vector3& position, Vector3& outPoint, const NavigationQueryOptions& options) const
{
	const SearchScope search(*this, options.AgentIndex);
	return search.IsValid() && search->FindNearestPolygon(position, options, outPoint) != 0;
}

bool NavigationGraph::RayCast(const Vector3& start, const Vector3& end, NavigationRayHit& outHit, const NavigationQueryOptions& options) const
{
	outHit = NavigationRayHit();
	outHit.Point = start;

	const SearchScope search(*this, options.AgentIndex);
	if(!search.IsValid())
		return true;

	Vector3 startPoint;
	dtPolyRef polygon = search->FindNearestPolygon(start, options, startPoint);
	if(polygon == 0)
		return true;

	dtPolyRef visitedPolygons[kRayCastPolygonCount];
	dtRaycastHit hit;
	hit.path = visitedPolygons;
	hit.maxPath = (i32)B3DSize(visitedPolygons);

	const auto fnCastRay = [&search, &polygon, &startPoint, &end, &hit]() { return search->Query.raycast(polygon, &startPoint.X, &end.X, &search->Filter, 0, &hit); };
	dtStatus status = fnCastRay();

	// Due to rounding a start on the edge of a polygon can be slightly outside of it, in which case no polygon is visited
	if(dtStatusSucceed(status) && hit.pathCount == 0)
	{
		const dtMeshTile* tile = nullptr;
		const dtPoly* polygonData = nullptr;
		search.GetAgentTiles().Mesh.getTileAndPolyByRefUnsafe(polygon, &tile, &polygonData);

		Vector3 center;
		dtCalcPolyCenter(&center.X, polygonData->verts, polygonData->vertCount, tile->verts);

		const Vector3 centerOffset = center - startPoint;
		startPoint += centerOffset * Math::Min(1.0f, kRayCastStartOffset / Math::Max(centerOffset.Length(), kRayCastStartOffset));
		status = fnCastRay();
	}

	// The last polygon is needed for the height of the hit. If there are too many of them, cast the same ray again but start with the last known polygon.
	while(true)
	{
		if(dtStatusFailed(status))
			return true;

		if(hit.pathCount > 0)
			polygon = visitedPolygons[hit.pathCount - 1];

		if(!dtStatusDetail(status, DT_BUFFER_TOO_SMALL))
			break;

		status = fnCastRay();
	}

	const bool isHit = hit.t <= 1.0f;
	if(isHit)
	{
		const Vector3 rayPoint = startPoint + (end - startPoint) * hit.t;
		search->Query.closestPointOnPoly(polygon, &rayPoint.X, &outHit.Point.X, nullptr);

		outHit.Normal = Vector3(hit.hitNormal[0], hit.hitNormal[1], hit.hitNormal[2]);
		outHit.Distance = (outHit.Point - startPoint).Length();
	}

	return isHit;
}

bool NavigationGraph::IsPathValid(const NavigationPath& path) const
{
	if(path.Polygons.empty())
		return false;

	const SharedLock lock = LockForReading();
	const auto foundAgentTiles = std::find_if(mAgentTiles.begin(), mAgentTiles.end(), [&path](const TUnique<AgentTiles>& agentTiles) { return agentTiles->Id == path.GroundId; });
	if(foundAgentTiles == mAgentTiles.end())
		return false;

	const dtNavMesh& mesh = (*foundAgentTiles)->Mesh;
	return std::all_of(path.Polygons.begin(), path.Polygons.end(), [&mesh](u64 polygon) { return mesh.isValidPolyRef(polygon); });
}
