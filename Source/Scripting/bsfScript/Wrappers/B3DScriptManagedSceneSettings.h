//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "B3DManagedSceneSettings.h"
#include "Generated/B3DScriptSceneSettings.generated.h"

namespace b3d
{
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

		/** Initializes the RTTI type ID, and the callback used to create script objects. */
		static void InitializeAdditionalMetaData(ScriptTypeMetaData& metaData);

		/** Returns null, as the type of the script object depends on the native object. Use CreateScriptObjectAndWrapper() instead. */
		static MonoObject* CreateScriptObject(bool construct) { return nullptr; }

		/** Creates a script object of the type that @p nativeObject was defined with, and assigns the values to it. Returns null if the type no longer exists. */
		static MonoObject* CreateScriptObjectAndWrapper(const TShared<IReflectable>& nativeObject);

	private:
		/************************************************************************/
		/* 								CLR HOOKS						   		*/
		/************************************************************************/
		static void InternalCreateInstance(MonoObject* scriptObject);
	};

	/** @} */
} // namespace b3d
