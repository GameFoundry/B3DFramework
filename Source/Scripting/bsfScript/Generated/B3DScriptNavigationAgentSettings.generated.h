//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "B3DScriptObjectWrapper.h"
#include "../../../Engine/Core/Navigation/B3DNavigationSettings.h"
#include "Math/B3DRadian.h"

namespace b3d
{
	struct __NavigationAgentSettingsInterop
	{
		float Radius;
		float Height;
		float StepHeight;
		TRadian<float> SlopeLimit;
	};

	class B3D_SCRIPT_INTEROP_EXPORT ScriptNavigationAgentSettings : public TScriptTypeDefinition<ScriptNavigationAgentSettings>
	{
	public:
		B3D_SCRIPT_TYPE_DEFINITION(kEngineAssembly, kEngineNs, "NavigationAgentSettings")

		static MonoObject* Box(const __NavigationAgentSettingsInterop& value);
		static __NavigationAgentSettingsInterop Unbox(MonoObject* value);
		static NavigationAgentSettings FromInterop(const __NavigationAgentSettingsInterop& value);
		static __NavigationAgentSettingsInterop ToInterop(const NavigationAgentSettings& value);

	private:
		ScriptNavigationAgentSettings();

	};
}
