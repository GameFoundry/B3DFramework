//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Navigation/B3DNavigationQuery.h"
#include "Navigation/B3DNavigationSettings.h"
#include "Threading/B3DAsyncOp.h"

namespace b3d
{
	/** @addtogroup Navigation-Internal
	 *  @{
	 */

	/**
	 * Connected tiles of multiple navigation chunks, which can be searched from any thread while chunks are added and removed.
	 *
	 * All changes are applied by one task at a time, in the order in which they were queued. Only that task writes to the tiles, so it can also read them without a lock. Queries hold mMutex for
	 * reading, and the task holds it for writing while it replaces a single tile. To keep the waits short, the search for a path regularly releases the lock, and queries and the task
	 * take turns if both wait for the lock.
	 */
	class NavigationGraph : public std::enable_shared_from_this<NavigationGraph>
	{
	public:
		/** Creates a graph without any chunks, to which chunks that were built with @p settings can be added. */
		NavigationGraph(const NavigationSettings& settings);
		~NavigationGraph();

		/**
		 * Queues chunks to be added and removed by a worker thread.
		 *
		 * @param	addedChunks		Chunks to add. They must not change until the operation completes. Each replaces the chunk at the same position, if there is one. Chunks that were built with other settings
		 *							than those of the graph aren't added, and log an error.
		 * @param	removedChunks	Positions of chunks to remove after the others are added.
		 * @return					Operation that completes when the change was applied, or dropped by StopChanges().
		 */
		TAsyncOp<void> QueueChange(Vector<TShared<NavigationChunk>> addedChunks, Vector<NavigationGridCoordinates> removedChunks);

		/** Queues a change of the settings that chunks must be built with. Removes all chunks that are in the graph at that point. */
		void QueueSettingsChange(const NavigationSettings& settings);

		/** Drops all changes that weren't applied yet, without waiting. A change that is being applied may stop halfway. The graph can't be changed afterwards. */
		void StopChanges();

		/** @copydoc NavigationScene::FindPath */
		bool FindPath(const Vector3& start, const Vector3& end, NavigationPath& outPath, const NavigationPathOptions& options) const;

		/** @copydoc NavigationScene::FindNearestPoint */
		bool FindNearestPoint(const Vector3& position, Vector3& outPoint, const NavigationQueryOptions& options) const;

		/** @copydoc NavigationScene::RayCast */
		bool RayCast(const Vector3& start, const Vector3& end, NavigationRayHit& outHit, const NavigationQueryOptions& options) const;

		/** @copydoc NavigationScene::IsPathValid */
		bool IsPathValid(const NavigationPath& path) const;

	private:
		struct AgentTiles;
		struct Search;
		class SearchScope;

		/** Settings and chunks that are changed together. */
		struct Change
		{
			Change() = default;

			TOptional<NavigationSettings> Settings; /**< Applied before the chunks are added. */
			Vector<TShared<NavigationChunk>> AddedChunks;
			Vector<NavigationGridCoordinates> RemovedChunks;
			TAsyncOp<void> Operation;
		};

		/** Tiles that were added from one chunk. */
		struct ChunkTiles
		{
			ChunkTiles() = default;

			Vector<u64> InputHashes; /**< See NavigationChunk::GetTileInputHash(). One per tile, zero for those that couldn't be added. */
			Vector<u64> References; /**< Detour references, zero for tiles without a place to walk. Agents of the first tile are followed by those of the second. */
		};

		/** Locks the tiles, so that they don't change. Lets a change that is already waiting for the lock go first. Must not be called by a thread that already holds the lock. */
		SharedLock LockForReading() const;

		/** Locks the tiles, so that they can be changed. Lets all queries that are already waiting for the lock go first. Only called by the task that applies the changes. */
		UniqueLock LockForWriting() const;

		/** Queues a change, and makes sure there is a task that applies it. */
		void QueueChange(Change change);

		/** Applies queued changes until there are none left. */
		void ApplyQueuedChanges();

		/** Replaces all tiles at the position of a chunk, except those that stay the same. The tiles are only removed if @p chunk is null. */
		void ReplaceChunk(const NavigationGridCoordinates& coordinates, const NavigationChunk* chunk);

		NavigationSettings mSettings; /**< Settings that all chunks in the graph were built with. Only accessed by the task that applies the changes, as are the two fields below. */
		u64 mSettingsHash = 0;
		UnorderedMap<NavigationGridCoordinates, ChunkTiles> mChunks;

		mutable SharedMutex mMutex; /**< Protects mAgentTiles and everything in it. Use LockForReading() and LockForWriting(). */
		mutable std::atomic<u32> mWaitingQueryCount = 0;
		mutable std::atomic<bool> mIsChangeWaiting = false; /**< While true, new queries wait. */
		Vector<TUnique<AgentTiles>> mAgentTiles; /**< One object per agent in the settings. Empty until the first chunk is added. */
		u64 mAgentTilesVersion = 0; /**< Increased each time an object in mAgentTiles is replaced. The address of an object can't be used for that, as a new object can have the same one. */

		Mutex mChangeMutex; /**< Protects mQueuedChanges and mIsApplyingChanges. */
		Deque<Change> mQueuedChanges;
		bool mIsApplyingChanges = false;
		std::atomic<bool> mIsStopped = false;

		mutable Mutex mIdleSearchMutex; /**< Protects the fields below. */
		mutable Vector<TUnique<Search>> mIdleSearches; /**< Searches that aren't in use, kept so that their memory can be used again. The one that wasn't used for the longest time is first. */
		mutable u32 mIdleNodeCount = 0; /**< Sum of the node limits of all idle searches. */
	};

	/** @} */
} // namespace b3d
