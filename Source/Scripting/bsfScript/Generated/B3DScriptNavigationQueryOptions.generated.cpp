//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DScriptNavigationQueryOptions.generated.h"
#include "B3DMonoMethod.h"
#include "B3DMonoClass.h"
#include "B3DMonoUtil.h"

namespace b3d
{
	ScriptNavigationQueryOptions::ScriptNavigationQueryOptions()
	{ }

	MonoObject* ScriptNavigationQueryOptions::Box(const NavigationQueryOptions& value)
	{
		return MonoUtil::Box(sInteropMetaData.ScriptClass->GetInternalClass(), (void*)&value);
	}

	NavigationQueryOptions ScriptNavigationQueryOptions::Unbox(MonoObject* value)
	{
		return *(NavigationQueryOptions*)MonoUtil::Unbox(value);
	}

}
