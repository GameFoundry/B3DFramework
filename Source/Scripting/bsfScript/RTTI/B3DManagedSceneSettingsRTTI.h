//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "B3DManagedSceneSettings.h"
#include "Reflection/B3DRTTIType.h"
#include "RTTI/B3DSceneSettingsRTTI.h"
#include "RTTI/B3DStdRTTI.h"
#include "Serialization/B3DManagedSerializableObject.h"

namespace b3d
{
	/** @cond RTTI */
	/** @addtogroup RTTI-Impl-SEngine
	 *  @{
	 */

	class B3D_SCRIPT_INTEROP_EXPORT ManagedSceneSettingsRTTI : public TRTTIType<ManagedSceneSettings, SceneSettings, ManagedSceneSettingsRTTI>
	{
	public:
		const String& GetRttiName() override
		{
			static String name = "ManagedSceneSettings";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_ManagedSceneSettings;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<ManagedSceneSettings>();
		}
	};

	class B3D_SCRIPT_INTEROP_EXPORT ManagedSceneSettingsCollectionRTTI : public TRTTIType<ManagedSceneSettingsCollection, SceneSettings, ManagedSceneSettingsCollectionRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER_CONTAINER(mSettings, 0)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "ManagedSceneSettingsCollection";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_ManagedSceneSettingsCollection;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<ManagedSceneSettingsCollection>();
		}
	};

	/** @} */
	/** @endcond */
} // namespace b3d
