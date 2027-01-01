//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DScriptNavigationRayHit.generated.h"
#include "B3DMonoMethod.h"
#include "B3DMonoClass.h"
#include "B3DMonoUtil.h"
#include "../../../Engine/Utility/Math/B3DVector3.h"
#include "B3DScriptTVector3.generated.h"

namespace b3d
{
	ScriptNavigationRayHit::ScriptNavigationRayHit()
	{ }

	MonoObject* ScriptNavigationRayHit::Box(const __NavigationRayHitInterop& value)
	{
		return MonoUtil::Box(sInteropMetaData.ScriptClass->GetInternalClass(), (void*)&value);
	}

	__NavigationRayHitInterop ScriptNavigationRayHit::Unbox(MonoObject* value)
	{
		return *(__NavigationRayHitInterop*)MonoUtil::Unbox(value);
	}

	NavigationRayHit ScriptNavigationRayHit::FromInterop(const __NavigationRayHitInterop& value)
	{
		NavigationRayHit output;
		output.Point = value.Point;
		output.Normal = value.Normal;
		output.Distance = value.Distance;

		return output;
	}

	__NavigationRayHitInterop ScriptNavigationRayHit::ToInterop(const NavigationRayHit& value)
	{
		__NavigationRayHitInterop output;
		output.Point = value.Point;
		output.Normal = value.Normal;
		output.Distance = value.Distance;

		return output;
	}

}
