//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "B3DScriptObjectWrapper.h"
#include "../../../Engine/Core/Navigation/B3DNavigationQuery.h"
#include "../../../Engine/Utility/Math/B3DVector3.h"

namespace b3d
{
	struct __NavigationPathPointInterop
	{
		TVector3<float> Position;
	};

	class B3D_SCRIPT_INTEROP_EXPORT ScriptNavigationPathPoint : public TScriptTypeDefinition<ScriptNavigationPathPoint>
	{
	public:
		B3D_SCRIPT_TYPE_DEFINITION(kEngineAssembly, kEngineNs, "NavigationPathPoint")

		static MonoObject* Box(const __NavigationPathPointInterop& value);
		static __NavigationPathPointInterop Unbox(MonoObject* value);
		static NavigationPathPoint FromInterop(const __NavigationPathPointInterop& value);
		static __NavigationPathPointInterop ToInterop(const NavigationPathPoint& value);

	private:
		ScriptNavigationPathPoint();

	};
}
