//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "B3DScriptReflectableWrapper.h"
#include "B3DScriptSceneSettings.generated.h"
#include "../../../Engine/Core/Navigation/B3DNavigationSceneSettings.h"
#include "../../../Engine/Core/Navigation/B3DNavigationSettings.h"

namespace b3d { struct __NavigationSettingsInterop; }
namespace b3d { struct NavigationSceneSettings; }
namespace b3d
{
	class B3D_SCRIPT_INTEROP_EXPORT ScriptNavigationSceneSettings : public TScriptReflectableWrapper<NavigationSceneSettings, ScriptNavigationSceneSettings, ScriptSceneSettingsWrapperBase>
	{
	public:
		B3D_SCRIPT_TYPE_DEFINITION(kEngineAssembly, kEngineNs, "NavigationSceneSettings")

		ScriptNavigationSceneSettings(const TShared<NavigationSceneSettings>& nativeObject);
		~ScriptNavigationSceneSettings();

		static void SetupScriptBindings();

		static MonoObject* CreateScriptObject(bool construct);

	private:
		static void InternalNavigationSceneSettings(MonoObject* scriptObject);
		static void InternalGetBuildSettings(ScriptNavigationSceneSettings* self, __NavigationSettingsInterop* __output);
		static void InternalSetBuildSettings(ScriptNavigationSceneSettings* self, __NavigationSettingsInterop* value);
	};
}
