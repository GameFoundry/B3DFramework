//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DScriptNavigationPathPoint.generated.h"
#include "B3DMonoMethod.h"
#include "B3DMonoClass.h"
#include "B3DMonoUtil.h"
#include "../../../Engine/Utility/Math/B3DVector3.h"
#include "B3DScriptTVector3.generated.h"

namespace b3d
{
	ScriptNavigationPathPoint::ScriptNavigationPathPoint()
	{ }

	MonoObject* ScriptNavigationPathPoint::Box(const __NavigationPathPointInterop& value)
	{
		return MonoUtil::Box(sInteropMetaData.ScriptClass->GetInternalClass(), (void*)&value);
	}

	__NavigationPathPointInterop ScriptNavigationPathPoint::Unbox(MonoObject* value)
	{
		return *(__NavigationPathPointInterop*)MonoUtil::Unbox(value);
	}

	NavigationPathPoint ScriptNavigationPathPoint::FromInterop(const __NavigationPathPointInterop& value)
	{
		NavigationPathPoint output;
		output.Position = value.Position;

		return output;
	}

	__NavigationPathPointInterop ScriptNavigationPathPoint::ToInterop(const NavigationPathPoint& value)
	{
		__NavigationPathPointInterop output;
		output.Position = value.Position;

		return output;
	}

}
