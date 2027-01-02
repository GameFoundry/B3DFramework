//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Navigation/B3DNavigationSceneSettings.h"
#include "Reflection/B3DRTTIType.h"
#include "RTTI/B3DNavigationSettingsRTTI.h"
#include "RTTI/B3DSceneSettingsRTTI.h"

namespace b3d
{
	/** @cond RTTI */
	/** @addtogroup RTTI-Impl-Engine
	 *  @{
	 */

	class NavigationSceneSettingsRTTI : public TRTTIType<NavigationSceneSettings, SceneSettings, NavigationSceneSettingsRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(BuildSettings, 0)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "NavigationSceneSettings";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_NavigationSceneSettings;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<NavigationSceneSettings>();
		}
	};

	/** @} */
	/** @endcond */
} // namespace b3d
