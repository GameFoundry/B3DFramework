//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DScriptNavigationAgentSettings.generated.h"
#include "B3DMonoMethod.h"
#include "B3DMonoClass.h"
#include "B3DMonoUtil.h"

namespace b3d
{
	ScriptNavigationAgentSettings::ScriptNavigationAgentSettings()
	{ }

	MonoObject* ScriptNavigationAgentSettings::Box(const __NavigationAgentSettingsInterop& value)
	{
		return MonoUtil::Box(sInteropMetaData.ScriptClass->GetInternalClass(), (void*)&value);
	}

	__NavigationAgentSettingsInterop ScriptNavigationAgentSettings::Unbox(MonoObject* value)
	{
		return *(__NavigationAgentSettingsInterop*)MonoUtil::Unbox(value);
	}

	NavigationAgentSettings ScriptNavigationAgentSettings::FromInterop(const __NavigationAgentSettingsInterop& value)
	{
		NavigationAgentSettings output;
		output.Radius = value.Radius;
		output.Height = value.Height;
		output.StepHeight = value.StepHeight;
		output.SlopeLimit = value.SlopeLimit;

		return output;
	}

	__NavigationAgentSettingsInterop ScriptNavigationAgentSettings::ToInterop(const NavigationAgentSettings& value)
	{
		__NavigationAgentSettingsInterop output;
		output.Radius = value.Radius;
		output.Height = value.Height;
		output.StepHeight = value.StepHeight;
		output.SlopeLimit = value.SlopeLimit;

		return output;
	}

}
