//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Navigation/B3DNavigationSettings.h"
#include "Navigation/B3DNavigationShape.h"

namespace b3d
{
	/** @addtogroup Navigation-Internal
	 *  @{
	 */

	/** Places where agents can walk within one tile of the navigation grid. */
	struct NavigationTile
	{
		NavigationTile() = default;

		NavigationGridCoordinates Coordinates; /**< Position of the tile on the navigation grid. */
		u64 InputHash = 0; /**< Hash of the settings, and of all shapes that affect the tile. */
		TInlineArray<Vector<u8>, 1> AgentData; /**< Data for each agent, in the format used by Detour. Empty for agents that have no place to walk. */
	};

	/** Builds tiles from collider shapes. */
	class NavigationTileBuilder
	{
	public:
		NavigationTileBuilder() = delete;

		/**
		 * Builds a set of tiles. A tile depends only on the settings and the shapes in it and right next to it, so the same tile
		 * is built no matter which other tiles are in the set. An error is logged for tiles that can't be built, and they are
		 * returned without a place to walk.
		 *
		 * Blocks until the tiles are built. Can be called on any thread.
		 *
		 * @param	settings	Settings to build with. Must be valid.
		 * @param	shapes		See NavigationMesh::BuildChunks().
		 * @param	tiles		Positions of the tiles to build, each listed once.
		 * @return				Built tiles, in the same order as @p tiles.
		 */
		B3D_EXPORT static Vector<NavigationTile> BuildTiles(const NavigationSettings& settings, TArrayView<const NavigationShape> shapes, TArrayView<const NavigationGridCoordinates> tiles);
	};

	/** @} */
} // namespace b3d
