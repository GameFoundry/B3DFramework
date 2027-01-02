//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "Scene/B3DSceneInstance.h"

namespace b3d
{
	/** @addtogroup ScriptInteropEngine
	 *  @{
	 */
	/** @cond SCRIPT_EXTENSIONS */

	/** Extension class for SceneInstance, for adding additional functionality for the script version of the class. */
	class B3D_SCRIPT_EXPORT(ExtensionClassForType(SceneInstance)) SceneInstanceEx
	{
	public:
		/** Returns a copy of the scene's settings that have the same type as @p type, or null if they were never set. */
		B3D_SCRIPT_EXPORT(ExtensionMethodForType(SceneInstance), InteropOnly(true))
		static TShared<SceneSettings> GetSettings(const TShared<SceneInstance>& thisPtr, const TShared<SceneSettings>& type);

		/** Stores a copy of the provided settings in the scene. Replaces existing settings of the same type. */
		B3D_SCRIPT_EXPORT(ExtensionMethodForType(SceneInstance), InteropOnly(true))
		static void SetSettings(const TShared<SceneInstance>& thisPtr, const TShared<SceneSettings>& settings);
	};

	/** @endcond */
	/** @} */
} // namespace b3d
