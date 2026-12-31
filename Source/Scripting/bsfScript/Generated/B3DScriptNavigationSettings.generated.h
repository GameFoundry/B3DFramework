//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "B3DScriptObjectWrapper.h"
#include "../../../Engine/Core/Navigation/B3DNavigationSettings.h"
#include "../../../Engine/Core/Navigation/B3DNavigationSettings.h"
#include "B3DScriptNavigationGridSettings.generated.h"
#include "../../../Engine/Core/Navigation/B3DNavigationSettings.h"
#include "B3DScriptNavigationAgentSettings.generated.h"

namespace b3d
{
	struct __NavigationSettingsInterop
	{
		__NavigationGridSettingsInterop Grid;
		MonoArray* Agents;
	};

	class B3D_SCRIPT_INTEROP_EXPORT ScriptNavigationSettings : public TScriptTypeDefinition<ScriptNavigationSettings>
	{
	public:
		B3D_SCRIPT_TYPE_DEFINITION(kEngineAssembly, kEngineNs, "NavigationSettings")

		static MonoObject* Box(const __NavigationSettingsInterop& value);
		static __NavigationSettingsInterop Unbox(MonoObject* value);
		static NavigationSettings FromInterop(const __NavigationSettingsInterop& value);
		static __NavigationSettingsInterop ToInterop(const NavigationSettings& value);

	private:
		ScriptNavigationSettings();

	};
}
