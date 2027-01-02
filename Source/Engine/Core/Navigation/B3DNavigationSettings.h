//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Math/B3DMath.h"
#include "Math/B3DRadian.h"

namespace b3d
{
	/** @addtogroup Navigation
	 *  @{
	 */

	/** Position of a tile or a chunk on the navigation grid. The grid starts at the world origin, so positions can be negative. */
	struct NavigationGridCoordinates
	{
		NavigationGridCoordinates() = default;
		NavigationGridCoordinates(i32 x, i32 z)
			: X(x), Z(z)
		{ }

		bool operator==(const NavigationGridCoordinates& other) const { return X == other.X && Z == other.Z; }
		bool operator!=(const NavigationGridCoordinates& other) const { return !(*this == other); }

		/** Returns a hash of the coordinates. */
		B3D_EXPORT u64 GenerateHash() const;

		i32 X = 0; /**< Position along the world X axis. */
		i32 Z = 0; /**< Position along the world Z axis. */
	};

	/**
	 * Determines how navigation divides the world. The world is split into square chunks, each of which is saved and loaded as
	 * one. A chunk is split into square tiles, and a tile is the smallest part that can be rebuilt. Within a tile all geometry is
	 * approximated by square cells.
	 */
	struct B3D_SCRIPT_EXPORT(DocumentationGroup(Navigation), ExportAsStruct(true)) NavigationGridSettings : IReflectable
	{
		NavigationGridSettings() = default;

		/** Returns the length of a side of a tile, in meters. */
		float GetTileSize() const { return CellSize * (float)TileCellCount; }

		/** Returns the length of a side of a chunk, in meters. */
		float GetChunkSize() const { return GetTileSize() * (float)ChunkTileCount; }

		/** Returns the tile that contains the provided world space position. */
		B3D_EXPORT NavigationGridCoordinates GetTileAtPosition(const Vector3& position) const;

		/** Returns the chunk that contains the provided world space position. */
		B3D_EXPORT NavigationGridCoordinates GetChunkAtPosition(const Vector3& position) const;

		/** Returns a tile of a chunk. Tiles are ordered along the X axis first, and there are ChunkTileCount * ChunkTileCount of them. */
		B3D_EXPORT NavigationGridCoordinates GetTileInChunk(const NavigationGridCoordinates& chunk, u32 tileIndex) const;

		/**
		 * Length of a side of a cell, in meters. Smaller cells follow walls and ledges more closely and allow agents through
		 * narrower gaps, but take longer to build. Must be larger than zero.
		 */
		float CellSize = 0.2f;

		/** Precision of heights, in meters. The step height and the height of agents are rounded to a multiple of this value. Must be larger than zero. */
		float CellHeight = 0.1f;

		/** Number of cells along each side of a tile. Larger tiles are faster to build per area, but take longer to rebuild after a small change. Must be between 8 and 1024. */
		u32 TileCellCount = 80;

		/** Number of tiles along each side of a chunk. Must be between 1 and 128. */
		u32 ChunkTileCount = 8;

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class NavigationGridSettingsRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** Size and abilities of one kind of agent that uses the navigation. */
	struct B3D_SCRIPT_EXPORT(DocumentationGroup(Navigation), ExportAsStruct(true)) NavigationAgentSettings : IReflectable
	{
		NavigationAgentSettings() = default;

		/** @name Internal
		 *  @{
		 */

		/** Returns the radius in cells of the provided grid, rounded up. */
		B3D_EXPORT u32 GetRadiusCellCount(const NavigationGridSettings& grid) const;

		/** Returns the height in multiples of the cell height of the provided grid, rounded up. */
		B3D_EXPORT u32 GetHeightCellCount(const NavigationGridSettings& grid) const;

		/** Returns the step height in multiples of the cell height of the provided grid, rounded down. */
		B3D_EXPORT u32 GetStepCellCount(const NavigationGridSettings& grid) const;

		/** Returns how many cells around a tile affect the places where the agent can walk in the tile. */
		B3D_EXPORT u32 GetBorderCellCount(const NavigationGridSettings& grid) const;

		/** @} */

		/** Distance that the center of the agent keeps from walls and ledges, in meters. Rounded up to a multiple of the cell size. Must be at most 127 cells. */
		float Radius = 0.35f;

		/** Free space the agent needs above the ground, in meters. Rounded up to a multiple of the cell height. Must be at least 3 times the cell height, and together with the step height at most 255 times. */
		float Height = 1.8f;

		/** Height of the largest step the agent can walk up or down, in meters. Rounded down to a multiple of the cell height. Must be less than the height of the agent. */
		float StepHeight = 0.3f;

		/**
		 * Steepest slope the agent can walk on. A slope that rises more than the step height over the length of a cell can't be
		 * walked on either, even if it's below the limit. Must be less than 90 degrees.
		 */
		Radian SlopeLimit = Radian(Math::kPi * 0.25f);

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class NavigationAgentSettingsRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** Settings that navigation is built with. All navigation that is used together must be built with the same settings. */
	struct B3D_SCRIPT_EXPORT(DocumentationGroup(Navigation), ExportAsStruct(true)) NavigationSettings : IReflectable
	{
		NavigationSettings() = default;

		/** Checks if navigation can be built with the settings. Logs an error for each setting that isn't valid. */
		B3D_EXPORT bool Validate() const;

		/** Returns the distance around a tile or a chunk within which shapes affect it, in meters. */
		B3D_EXPORT float GetBorderSize() const;

		/** Returns a hash of all settings. It is the same on all platforms, so it can be saved. */
		B3D_EXPORT u64 GenerateHash() const;

		NavigationGridSettings Grid; /**< Grid shared by all agents. */
		Vector<NavigationAgentSettings> Agents; /**< Kinds of agents to build navigation for. There must be at least one. */

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class NavigationSettingsRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** @} */
} // namespace b3d

/** @cond STDLIB */

namespace std
{
/** Hash value generator for NavigationGridCoordinates. */
template <>
struct hash<b3d::NavigationGridCoordinates>
{
	size_t operator()(const b3d::NavigationGridCoordinates& value) const { return (size_t)value.GenerateHash(); }
};
} // namespace std

/** @endcond */
