//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Physics/B3DPhysicsSceneSettings.h"
#include "Reflection/B3DRTTIType.h"
#include "RTTI/B3DMathRTTI.h"

namespace b3d
{
	/** @cond RTTI */
	/** @addtogroup RTTI-Impl-Engine
	 *  @{
	 */

	class PhysicsSceneSettingsRTTI : public TRTTIType<PhysicsSceneSettings, SceneSettings, PhysicsSceneSettingsRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(Gravity, 0)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "PhysicsSceneSettings";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_PhysicsSceneSettings;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<PhysicsSceneSettings>();
		}
	};

	/** @} */
	/** @endcond */
} // namespace b3d
