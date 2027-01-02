//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "B3DManagedSceneSettings.h"
#include "Generated/B3DScriptSceneSettings.generated.h"

namespace b3d
{
	class ScriptSceneInstance;

	/** @addtogroup ScriptInteropEngine
	 *  @{
	 */

	/** Interop class between C++ & CLR for ManagedSceneSettings. */
	class B3D_SCRIPT_INTEROP_EXPORT ScriptManagedSceneSettings : public TScriptReflectableWrapper<ManagedSceneSettings, ScriptManagedSceneSettings, ScriptSceneSettingsWrapperBase>
	{
	public:
		B3D_SCRIPT_TYPE_DEFINITION(kEngineAssembly, kEngineNs, "ManagedSceneSettings")

		ScriptManagedSceneSettings(const TShared<ManagedSceneSettings>& nativeObject);

		static void SetupScriptBindings();

		/** Returns null, as the type of the script object isn't known. Native objects are only created for existing script objects. */
		static MonoObject* CreateScriptObject(bool construct) { return nullptr; }

	private:
		/************************************************************************/
		/* 								CLR HOOKS						   		*/
		/************************************************************************/
		static void InternalCreateInstance(MonoObject* scriptObject);
		static void InternalRead(ScriptSceneInstance* sceneInstance, MonoObject* inOutSettings);
		static void InternalWrite(ScriptSceneInstance* sceneInstance, MonoObject* settings);
	};

	/** @} */
} // namespace b3d
