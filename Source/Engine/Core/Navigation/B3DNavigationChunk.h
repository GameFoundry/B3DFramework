//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Navigation/B3DNavigationSettings.h"
#include "Navigation/B3DNavigationShape.h"
#include "Resources/B3DResource.h"

namespace b3d
{
	struct NavigationTile;

	/** @addtogroup Navigation
	 *  @{
	 */

	/**
	 * Places where agents can walk within one square of the world, for all agents in the settings it was built with. Can be built,
	 * saved and loaded on its own. A chunk never changes. When the world changes, a new chunk is built in its place.
	 */
	class NavigationChunk : public Resource
	{
	public:
		/** Returns the position of the chunk on the navigation grid. */
		const NavigationGridCoordinates& GetCoordinates() const { return mCoordinates; }

		/** Returns the settings the chunk was built with. */
		const NavigationSettings& GetSettings() const { return mSettings; }

		/**
		 * Builds chunks. A chunk depends only on the shapes in it and right next to it, and not on other chunks. This means chunks
		 * built by separate calls fit together, and that after a change only the chunks close to it need to be built again.
		 *
		 * Blocks until the chunks are built. Can be called on any thread, including from a scheduler task if the current thread must
		 * not wait.
		 *
		 * @param	settings	Settings to build with. Must be those in NavigationSceneSettings of the scene the chunks are for.
		 * @param	shapes		Shapes to build from. Must include all shapes in the chunks, and those around them that are closer than
		 *						NavigationSettings::GetBorderSize(). Shapes further away are ignored, as are mesh shapes whose mesh
		 *						isn't loaded.
		 * @param	chunks		Positions of the chunks to build, each listed once. See NavigationGridSettings::GetChunkAtPosition().
		 * @return				Built chunks in the same order as @p chunks, including those without a place to walk. Empty if the
		 *						settings aren't valid. Tiles that can't be built are left without a place to walk, and an error is
		 *						logged for each.
		 */
		B3D_EXPORT static Vector<HNavigationChunk> Build(const NavigationSettings& settings, TArrayView<const NavigationShape> shapes, TArrayView<const NavigationGridCoordinates> chunks);

		/** @name Internal
		 *  @{
		 */

		NavigationChunk();
		NavigationChunk(const NavigationSettings& settings, const NavigationGridCoordinates& coordinates, TArrayView<const NavigationTile> tiles);

		/** Returns the number of tiles in the chunk. See NavigationGridSettings::GetTileInChunk() for their order. */
		u32 GetTileCount() const { return mSettings.Grid.ChunkTileCount * mSettings.Grid.ChunkTileCount; }

		/** Returns a hash of the settings and shapes a tile was built from. If it is the same in two builds of a tile, any differences in the data of the tile are too small to matter for navigation. */
		u64 GetTileInputHash(u32 tileIndex) const { return mTileInputHashes[tileIndex]; }

		/** Returns the data of a tile for one agent, in the format used by Detour. Empty if there's no place to walk. */
		B3D_EXPORT TArrayView<const u8> GetTileData(u32 tileIndex, u32 agentIndex) const;

		/**
		 * Creates a chunk.
		 *
		 * @param	settings		Settings the tiles were built with.
		 * @param	coordinates		Position of the chunk on the navigation grid.
		 * @param	tiles			All tiles of the chunk, in the order of NavigationGridSettings::GetTileInChunk().
		 */
		B3D_EXPORT static HNavigationChunk Create(const NavigationSettings& settings, const NavigationGridCoordinates& coordinates, TArrayView<const NavigationTile> tiles);

		/** Same as Create(), but returns a pointer instead of a resource handle. */
		B3D_EXPORT static TShared<NavigationChunk> CreateShared(const NavigationSettings& settings, const NavigationGridCoordinates& coordinates, TArrayView<const NavigationTile> tiles);

		/** Creates a chunk without initializing it. */
		B3D_EXPORT static TShared<NavigationChunk> CreateEmpty();

		/** @} */

	private:
		NavigationGridCoordinates mCoordinates;
		NavigationSettings mSettings;
		Vector<u64> mTileInputHashes; /**< One per tile. */
		Vector<u32> mTileDataEnds; /**< Offset into mData at which the data of a tile for an agent ends, and the next one starts. Agents of the first tile are followed by those of the second. */
		Vector<u8> mData; /**< Data of all tiles. */

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class NavigationChunkRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** @} */
} // namespace b3d
