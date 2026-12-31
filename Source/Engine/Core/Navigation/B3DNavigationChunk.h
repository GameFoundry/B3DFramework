//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Navigation/B3DNavigationSettings.h"
#include "Resources/B3DResource.h"

namespace b3d
{
	struct NavigationTile;

	/** @addtogroup Navigation
	 *  @{
	 */

	/**
	 * Places where agents can walk within one square of the world, for all agents of a navigation mesh. Can be saved and loaded
	 * on its own. A chunk never changes. When the world changes, a new chunk is built in its place.
	 *
	 * @see		NavigationMesh::BuildChunks()
	 */
	class NavigationChunk : public Resource
	{
	public:
		/** Returns the position of the chunk on the navigation grid. */
		const NavigationGridCoordinates& GetCoordinates() const { return mCoordinates; }

		/** @name Internal
		 *  @{
		 */

		NavigationChunk();
		NavigationChunk(const NavigationSettings& settings, const NavigationGridCoordinates& coordinates, TArrayView<const NavigationTile> tiles);

		/** Returns the hash of the settings the chunk was built with. See NavigationSettings::GenerateHash(). */
		u64 GetSettingsHash() const { return mSettingsHash; }

		/** Returns the number of tiles in the chunk. See NavigationGridSettings::GetTileInChunk() for their order. */
		u32 GetTileCount() const { return mTileCountPerSide * mTileCountPerSide; }

		/** Returns the number of agents the chunk was built for. */
		u32 GetAgentCount() const { return mAgentCount; }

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
		u64 mSettingsHash = 0;
		u32 mTileCountPerSide = 0;
		u32 mAgentCount = 0;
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
