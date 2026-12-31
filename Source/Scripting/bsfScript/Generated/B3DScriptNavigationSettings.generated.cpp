//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DScriptNavigationSettings.generated.h"
#include "B3DMonoMethod.h"
#include "B3DMonoClass.h"
#include "B3DMonoUtil.h"
#include "../../../Engine/Core/Navigation/B3DNavigationSettings.h"
#include "B3DScriptNavigationGridSettings.generated.h"
#include "../../../Engine/Core/Navigation/B3DNavigationSettings.h"
#include "B3DScriptNavigationAgentSettings.generated.h"

namespace b3d
{
	ScriptNavigationSettings::ScriptNavigationSettings()
	{ }

	MonoObject* ScriptNavigationSettings::Box(const __NavigationSettingsInterop& value)
	{
		return MonoUtil::Box(sInteropMetaData.ScriptClass->GetInternalClass(), (void*)&value);
	}

	__NavigationSettingsInterop ScriptNavigationSettings::Unbox(MonoObject* value)
	{
		return *(__NavigationSettingsInterop*)MonoUtil::Unbox(value);
	}

	NavigationSettings ScriptNavigationSettings::FromInterop(const __NavigationSettingsInterop& value)
	{
		NavigationSettings output;
		NavigationGridSettings tmpGrid;
		tmpGrid = ScriptNavigationGridSettings::FromInterop(value.Grid);
		output.Grid = tmpGrid;
		Vector<NavigationAgentSettings> vecAgents;
		if(value.Agents != nullptr)
		{
			ScriptArray scriptArrayAgents(value.Agents);
			vecAgents.resize(scriptArrayAgents.Size());
			for(int elementIndex = 0; elementIndex < (int)scriptArrayAgents.Size(); elementIndex++)
			{
				vecAgents[elementIndex] = ScriptNavigationAgentSettings::FromInterop(scriptArrayAgents.Get<__NavigationAgentSettingsInterop>(elementIndex));
			}
		}
		output.Agents = vecAgents;

		return output;
	}

	__NavigationSettingsInterop ScriptNavigationSettings::ToInterop(const NavigationSettings& value)
	{
		__NavigationSettingsInterop output;
		__NavigationGridSettingsInterop tmpGrid;
		tmpGrid = ScriptNavigationGridSettings::ToInterop(value.Grid);
		output.Grid = tmpGrid;
		int elementCountAgents = (int)value.Agents.size();
		MonoArray* vecAgents;
		ScriptArray scriptArrayAgents = ScriptArray::Create<ScriptNavigationAgentSettings>(elementCountAgents);
		for(int elementIndex = 0; elementIndex < elementCountAgents; elementIndex++)
		{
			scriptArrayAgents.Set(elementIndex, ScriptNavigationAgentSettings::ToInterop(value.Agents[elementIndex]));
		}
		vecAgents = scriptArrayAgents.GetInternal();
		output.Agents = vecAgents;

		return output;
	}

}
