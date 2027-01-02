//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "B3DScriptReflectableWrapper.h"
#include "../../../Engine/Core/Scene/B3DSceneSettings.h"

namespace b3d { struct SceneSettings; }
namespace b3d
{
	class B3D_SCRIPT_INTEROP_EXPORT ScriptSceneSettingsWrapperBase : public ScriptReflectableWrapper
	{
	public:
		using ScriptReflectableWrapper::ScriptReflectableWrapper;

	};

	class B3D_SCRIPT_INTEROP_EXPORT ScriptSceneSettings : public TScriptReflectableWrapper<SceneSettings, ScriptSceneSettings, ScriptSceneSettingsWrapperBase>
	{
	public:
		B3D_SCRIPT_TYPE_DEFINITION(kEngineAssembly, kEngineNs, "SceneSettings")

		ScriptSceneSettings(const TShared<SceneSettings>& nativeObject);
		~ScriptSceneSettings();

		static void SetupScriptBindings();

		static MonoObject* CreateScriptObject(bool construct);

	private:
	};
}
