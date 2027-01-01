//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Navigation/B3DNavigationQuery.h"
#include "Navigation/B3DNavigationSettings.h"
#include "Script/B3DIScriptExportable.h"
#include "Threading/B3DAsyncOp.h"

namespace b3d
{
	class NavigationGraph;

	/** @addtogroup Navigation
	 *  @{
	 */

	/**
	 * Navigation of a scene, used for finding out where agents can walk. Agents can only walk in the chunks that were added to it.
	 *
	 * Queries can be called from any thread, also while chunks are being added or removed. The exception is the call to SetNavigationMesh(), during which no other method can be called. Each query sees
	 * a tile either before or after it changed, but a query that runs during a change can see only some of the changed tiles.
	 */
	class B3D_SCRIPT_EXPORT(DocumentationGroup(Navigation)) NavigationScene : public IScriptExportable
	{
	public:
		B3D_EXPORT NavigationScene();
		B3D_EXPORT virtual ~NavigationScene();

		/**
		 * Sets the navigation mesh whose chunks are used in the scene. Removes all chunks, and paths found before the call are no longer valid. Without a navigation mesh there is no place to walk.
		 *
		 * @param	mesh	Navigation mesh to use, or null for none. Must be loaded and have valid settings, see NavigationSettings::Validate().
		 */
		B3D_SCRIPT_EXPORT(ExportName(NavigationMesh), Property(Setter))
		B3D_EXPORT void SetNavigationMesh(const HNavigationMesh& mesh);

		/** @copydoc SetNavigationMesh */
		B3D_SCRIPT_EXPORT(ExportName(NavigationMesh), Property(Getter))
		const HNavigationMesh& GetNavigationMesh() const { return mNavigationMesh; }

		/**
		 * Adds chunks, or updates those that were already added. Paths stay valid unless they go over a tile that is different from before. Changes to chunks happen in the order in which they were
		 * requested.
		 *
		 * @param	chunks	Loaded chunks to add. Must be built with the settings of the navigation mesh of the scene, otherwise they are ignored and an error is logged. If the scene has another chunk
		 *					at the same position it is replaced.
		 * @return			Operation that completes when the chunks were added, after which they can be unloaded. It also completes if chunks were ignored, or if the navigation mesh was changed before they
		 *					were added.
		 */
		B3D_EXPORT TAsyncOp<void> AddChunksAsync(TArrayView<const HNavigationChunk> chunks);

		/**
		 * Removes chunks. Paths that go over them are no longer valid. Changes to chunks happen in the order in which they were requested.
		 *
		 * @param	chunks	Positions of the chunks to remove, see NavigationGridSettings::GetChunkAtPosition(). Positions without a chunk are ignored.
		 * @return			Operation that completes when the chunks were removed.
		 */
		B3D_EXPORT TAsyncOp<void> RemoveChunksAsync(TArrayView<const NavigationGridCoordinates> chunks);

		/**
		 * Finds the shortest path between two positions. Blocks until the search is done. See FindPathAsync() for long paths.
		 *
		 * @param	start		World space position to start from.
		 * @param	end			World space position to walk to.
		 * @param	outPath		Path that was found. If there is no path to the end it leads as close to it as possible, see NavigationPath::Status. Provide the same object to multiple calls to avoid
		 *						allocating its memory each time.
		 * @param	options		Determines which agent the path is for, and how much time to spend on the search.
		 * @return				True if the path leads to the end.
		 */
		B3D_SCRIPT_EXPORT(ExportName(FindPath))
		B3D_EXPORT bool FindPath(const Vector3& start, const Vector3& end, NavigationPath& outPath, const NavigationPathOptions& options = NavigationPathOptions()) const;

		/** Same as FindPath(), except that the search is done by a worker thread. The path is returned when the operation completes. */
		B3D_SCRIPT_EXPORT(ExportName(FindPathAsync))
		B3D_EXPORT TAsyncOp<NavigationPath> FindPathAsync(const Vector3& start, const Vector3& end, const NavigationPathOptions& options = NavigationPathOptions()) const;

		/**
		 * Checks if the ground below a path is still the same as when the path was found. If not, there might be something in the way.
		 *
		 * @param	path	Path found in this scene.
		 * @return			False if the ground was changed or removed, or if the path is empty. New shortcuts next to the path have no effect.
		 */
		B3D_SCRIPT_EXPORT(ExportName(IsPathValid))
		B3D_EXPORT bool IsPathValid(const NavigationPath& path) const;

		/**
		 * Finds the closest position on which an agent can stand. Ground directly below or above the position is preferred over closer ground next to it, if an agent could step up to it.
		 *
		 * @param	position	World space position to search around.
		 * @param	outPoint	Closest position on the ground, in world space. Only valid if the method returns true.
		 * @param	options		Determines which agent to search for, and how far from the position.
		 * @return				True if there is a position within the search distance.
		 */
		B3D_SCRIPT_EXPORT(ExportName(FindNearestPoint))
		B3D_EXPORT bool FindNearestPoint(const Vector3& position, Vector3& outPoint, const NavigationQueryOptions& options = NavigationQueryOptions()) const;

		/**
		 * Checks if something is in the way of an agent that walks in a straight line. The line follows the ground, so the height of the end is ignored. Much faster than finding a path.
		 *
		 * @param	start		World space position to start from.
		 * @param	end			World space position to walk to.
		 * @param	outHit		Information about the hit. Only valid if the method returns true.
		 * @param	options		Determines which agent to check for.
		 * @return				True if the agent can't get to the end, because of an obstacle, a ledge, or as there is no place to walk close to the start.
		 */
		B3D_SCRIPT_EXPORT(ExportName(RayCast))
		B3D_EXPORT bool RayCast(const Vector3& start, const Vector3& end, NavigationRayHit& outHit, const NavigationQueryOptions& options = NavigationQueryOptions()) const;

		/** Creates a scene without a navigation mesh. */
		B3D_EXPORT static TShared<NavigationScene> Create();

	private:
		HNavigationMesh mNavigationMesh;
		TShared<NavigationGraph> mGraph; /**< Null if there's no navigation mesh. Shared with worker threads, so that a search can finish after the scene is destroyed. */
	};

	/** @} */
} // namespace b3d
