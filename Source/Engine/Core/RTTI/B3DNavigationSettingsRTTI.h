//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Navigation/B3DNavigationSettings.h"
#include "Reflection/B3DRTTIType.h"
#include "RTTI/B3DMathRTTI.h"

namespace b3d
{
	/** @cond RTTI */
	/** @addtogroup RTTI-Impl-Engine
	 *  @{
	 */

	class NavigationGridSettingsRTTI : public TRTTIType<NavigationGridSettings, IReflectable, NavigationGridSettingsRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(CellSize, 0)
			B3D_RTTI_MEMBER(CellHeight, 1)
			B3D_RTTI_MEMBER(TileCellCount, 2)
			B3D_RTTI_MEMBER(ChunkTileCount, 3)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "NavigationGridSettings";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_NavigationGridSettings;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<NavigationGridSettings>();
		}
	};

	class NavigationAgentSettingsRTTI : public TRTTIType<NavigationAgentSettings, IReflectable, NavigationAgentSettingsRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(Radius, 0)
			B3D_RTTI_MEMBER(Height, 1)
			B3D_RTTI_MEMBER(StepHeight, 2)
			B3D_RTTI_MEMBER(SlopeLimit, 3)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "NavigationAgentSettings";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_NavigationAgentSettings;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<NavigationAgentSettings>();
		}
	};

	class NavigationSettingsRTTI : public TRTTIType<NavigationSettings, IReflectable, NavigationSettingsRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(Grid, 0)
			B3D_RTTI_MEMBER_CONTAINER(Agents, 1)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "NavigationSettings";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_NavigationSettings;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<NavigationSettings>();
		}
	};

	/** @} */
	/** @endcond */
} // namespace b3d
