//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "B3DScriptReflectableWrapper.h"
#include "B3DScriptSceneSettings.generated.h"
#include "../../../Engine/Core/Physics/B3DPhysicsSceneSettings.h"
#include "../../../Engine/Utility/Math/B3DVector3.h"

namespace b3d { struct PhysicsSceneSettings; }
namespace b3d
{
	class B3D_SCRIPT_INTEROP_EXPORT ScriptPhysicsSceneSettings : public TScriptReflectableWrapper<PhysicsSceneSettings, ScriptPhysicsSceneSettings, ScriptSceneSettingsWrapperBase>
	{
	public:
		B3D_SCRIPT_TYPE_DEFINITION(kEngineAssembly, kEngineNs, "PhysicsSceneSettings")

		ScriptPhysicsSceneSettings(const TShared<PhysicsSceneSettings>& nativeObject);
		~ScriptPhysicsSceneSettings();

		static void SetupScriptBindings();

		static MonoObject* CreateScriptObject(bool construct);

	private:
		static void InternalPhysicsSceneSettings(MonoObject* scriptObject);
		static void InternalGetGravity(ScriptPhysicsSceneSettings* self, TVector3<float>* __output);
		static void InternalSetGravity(ScriptPhysicsSceneSettings* self, TVector3<float>* value);
	};
}
