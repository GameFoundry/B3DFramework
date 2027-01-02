//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Reflection/B3DRTTIType.h"
#include "Scene/B3DSceneSettings.h"

namespace b3d
{
	/** @cond RTTI */
	/** @addtogroup RTTI-Impl-Engine
	 *  @{
	 */

	class SceneSettingsRTTI : public TRTTIType<SceneSettings, IReflectable, SceneSettingsRTTI>
	{
	public:
		const String& GetRttiName() override
		{
			static String name = "SceneSettings";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_SceneSettings;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			B3D_ASSERT(false && "Cannot instantiate an abstract class.");
			return nullptr;
		}
	};

	/** @} */
	/** @endcond */
} // namespace b3d
