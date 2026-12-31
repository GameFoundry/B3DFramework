//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Navigation/B3DNavigationSettings.h"
#include "Math/B3DMath.h"
#include "Math/B3DVector3.h"
#include "RTTI/B3DNavigationSettingsRTTI.h"
#include "ThirdParty/CityHash/city.h"

using namespace b3d;

/** Limits of the number of cells along a side of a tile. */
static constexpr u32 kMinimumTileCellCount = 8;
static constexpr u32 kMaximumTileCellCount = 1024;

/** Most tiles a chunk can have along a side. */
static constexpr u32 kMaximumChunkTileCount = 128;

/** Largest radius of an agent, in cells. Recast stores distances to walls in 8 bits, in half cells. */
static constexpr float kMaximumRadiusCellCount = 127.0f;

/** Smallest height of an agent, in multiples of the cell height. */
static constexpr float kMinimumHeightCellCount = 3.0f;

/**
 * Largest height of an agent together with its step height, in multiples of the cell height. Recast stores free space above the
 * ground in 8 bits, and the space above the lower side of a step must also fit the agent on the higher side.
 */
static constexpr float kMaximumHeightCellCount = 255.0f;

/** Cells that a tile needs around itself in addition to the radius of the agent, so that the edges of neighboring tiles match. */
static constexpr u32 kBorderPaddingCellCount = 3;

/** Fraction of a cell that is ignored when rounding, so that for example 1.8 / 0.1 is always 18 cells. */
static constexpr float kCellRoundingTolerance = 0.001f;

u64 NavigationGridCoordinates::GenerateHash() const
{
	const i32 values[] = { X, Z };
	return CityHash64((const char*)values, sizeof(values));
}

NavigationGridCoordinates NavigationGridSettings::GetTileAtPosition(const Vector3& position) const
{
	const float tileSize = GetTileSize();
	return NavigationGridCoordinates((i32)Math::Floor(position.X / tileSize), (i32)Math::Floor(position.Z / tileSize));
}

NavigationGridCoordinates NavigationGridSettings::GetChunkAtPosition(const Vector3& position) const
{
	const float chunkSize = GetChunkSize();
	return NavigationGridCoordinates((i32)Math::Floor(position.X / chunkSize), (i32)Math::Floor(position.Z / chunkSize));
}

NavigationGridCoordinates NavigationGridSettings::GetTileInChunk(const NavigationGridCoordinates& chunk, u32 tileIndex) const
{
	const i32 tileCountPerSide = (i32)ChunkTileCount;
	return NavigationGridCoordinates(chunk.X * tileCountPerSide + (i32)tileIndex % tileCountPerSide, chunk.Z * tileCountPerSide + (i32)tileIndex / tileCountPerSide);
}

u32 NavigationAgentSettings::GetRadiusCellCount(const NavigationGridSettings& grid) const
{
	return (u32)Math::Ceil(Radius / grid.CellSize - kCellRoundingTolerance);
}

u32 NavigationAgentSettings::GetHeightCellCount(const NavigationGridSettings& grid) const
{
	return (u32)Math::Ceil(Height / grid.CellHeight - kCellRoundingTolerance);
}

u32 NavigationAgentSettings::GetStepCellCount(const NavigationGridSettings& grid) const
{
	return (u32)Math::Floor(StepHeight / grid.CellHeight + kCellRoundingTolerance);
}

u32 NavigationAgentSettings::GetBorderCellCount(const NavigationGridSettings& grid) const
{
	return GetRadiusCellCount(grid) + kBorderPaddingCellCount;
}

bool NavigationSettings::Validate() const
{
	bool isValid = true;
	const auto fnCheck = [&isValid](bool condition, const String& message)
	{
		if(condition)
			return;

		B3D_LOG(Error, LogNavigation, "Navigation settings are not valid. {0}", message);
		isValid = false;
	};

	// Checked separately, as comparisons with values that aren't a number are unreliable with fast floating point math
	bool isNumber = !Math::IsNaN(Grid.CellSize) && !Math::IsNaN(Grid.CellHeight);
	for(const NavigationAgentSettings& agent : Agents)
		isNumber = isNumber && !Math::IsNaN(agent.Radius) && !Math::IsNaN(agent.Height) && !Math::IsNaN(agent.StepHeight) && !Math::IsNaN(agent.SlopeLimit.GetValueInRadians());

	fnCheck(isNumber, "All values must be numbers.");
	fnCheck(Grid.CellSize > 0.0f, "The cell size must be larger than zero.");
	fnCheck(Grid.CellHeight > 0.0f, "The cell height must be larger than zero.");
	fnCheck(Grid.TileCellCount >= kMinimumTileCellCount && Grid.TileCellCount <= kMaximumTileCellCount, StringUtility::Format("A tile must have between {0} and {1} cells along each side.", kMinimumTileCellCount, kMaximumTileCellCount));
	fnCheck(Grid.ChunkTileCount >= 1 && Grid.ChunkTileCount <= kMaximumChunkTileCount, StringUtility::Format("A chunk must have between 1 and {0} tiles along each side.", kMaximumChunkTileCount));
	fnCheck(!Agents.empty(), "There must be at least one agent.");

	for(u64 agentIndex = 0; agentIndex < Agents.size(); agentIndex++)
	{
		const NavigationAgentSettings& agent = Agents[agentIndex];

		fnCheck(agent.Radius >= 0.0f && agent.Radius <= Grid.CellSize * kMaximumRadiusCellCount, StringUtility::Format("The radius of agent {0} must be between zero and {1} cells.", agentIndex, kMaximumRadiusCellCount));
		fnCheck(agent.Height >= Grid.CellHeight * kMinimumHeightCellCount && agent.Height + agent.StepHeight <= Grid.CellHeight * kMaximumHeightCellCount, StringUtility::Format("The height of agent {0} must be at least {1} times the cell height, and at most {2} times together with its step height.", agentIndex, kMinimumHeightCellCount, kMaximumHeightCellCount));
		fnCheck(agent.StepHeight >= 0.0f && agent.StepHeight < agent.Height, StringUtility::Format("The step height of agent {0} must be at least zero, and less than its height.", agentIndex));
		fnCheck(agent.SlopeLimit >= Radian(0.0f) && agent.SlopeLimit < Radian(Math::kHalfPi), StringUtility::Format("The slope limit of agent {0} must be at least zero, and less than 90 degrees.", agentIndex));
	}

	return isValid;
}

float NavigationSettings::GetBorderSize() const
{
	u32 cellCount = 0;
	for(const NavigationAgentSettings& agent : Agents)
		cellCount = Math::Max(cellCount, agent.GetBorderCellCount(Grid));

	return (float)cellCount * Grid.CellSize;
}

u64 NavigationSettings::GenerateHash() const
{
	const float gridSizes[] = { Grid.CellSize, Grid.CellHeight };
	const u32 gridCounts[] = { Grid.TileCellCount, Grid.ChunkTileCount };

	u64 hash = CityHash64((const char*)gridSizes, sizeof(gridSizes));
	hash = CityHash64WithSeed((const char*)gridCounts, sizeof(gridCounts), hash);

	for(const NavigationAgentSettings& agent : Agents)
	{
		const float agentValues[] = { agent.Radius, agent.Height, agent.StepHeight, agent.SlopeLimit.GetValueInRadians() };
		hash = CityHash64WithSeed((const char*)agentValues, sizeof(agentValues), hash);
	}

	return hash;
}

RTTIType* NavigationGridSettings::GetRttiStatic()
{
	return NavigationGridSettingsRTTI::Instance();
}

RTTIType* NavigationGridSettings::GetRtti() const
{
	return GetRttiStatic();
}

RTTIType* NavigationAgentSettings::GetRttiStatic()
{
	return NavigationAgentSettingsRTTI::Instance();
}

RTTIType* NavigationAgentSettings::GetRtti() const
{
	return GetRttiStatic();
}

RTTIType* NavigationSettings::GetRttiStatic()
{
	return NavigationSettingsRTTI::Instance();
}

RTTIType* NavigationSettings::GetRtti() const
{
	return GetRttiStatic();
}
