//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DScriptNavigationPathOptions.generated.h"
#include "B3DMonoMethod.h"
#include "B3DMonoClass.h"
#include "B3DMonoUtil.h"

namespace b3d
{
	ScriptNavigationPathOptions::ScriptNavigationPathOptions()
	{ }

	MonoObject* ScriptNavigationPathOptions::Box(const __NavigationPathOptionsInterop& value)
	{
		return MonoUtil::Box(sInteropMetaData.ScriptClass->GetInternalClass(), (void*)&value);
	}

	__NavigationPathOptionsInterop ScriptNavigationPathOptions::Unbox(MonoObject* value)
	{
		return *(__NavigationPathOptionsInterop*)MonoUtil::Unbox(value);
	}

	NavigationPathOptions ScriptNavigationPathOptions::FromInterop(const __NavigationPathOptionsInterop& value)
	{
		NavigationPathOptions output;
		output.MaximumNodeCount = value.MaximumNodeCount;
		output.AgentIndex = value.AgentIndex;
		output.SearchRadius = value.SearchRadius;
		output.SearchHeight = value.SearchHeight;

		return output;
	}

	__NavigationPathOptionsInterop ScriptNavigationPathOptions::ToInterop(const NavigationPathOptions& value)
	{
		__NavigationPathOptionsInterop output;
		output.MaximumNodeCount = value.MaximumNodeCount;
		output.AgentIndex = value.AgentIndex;
		output.SearchRadius = value.SearchRadius;
		output.SearchHeight = value.SearchHeight;

		return output;
	}

}
