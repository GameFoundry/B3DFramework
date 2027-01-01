//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "B3DScriptObjectWrapper.h"
#include "../../../Engine/Core/Navigation/B3DNavigationQuery.h"
#include "../../../Engine/Core/Navigation/B3DNavigationQuery.h"
#include "../../../Engine/Core/Navigation/B3DNavigationQuery.h"
#include "B3DScriptNavigationPathPoint.generated.h"

namespace b3d
{
	struct __NavigationPathInterop
	{
		NavigationPathStatus Status;
		MonoArray* Points;
		MonoArray* Polygons;
		uint64_t GroundId;
	};

	class B3D_SCRIPT_INTEROP_EXPORT ScriptNavigationPath : public TScriptTypeDefinition<ScriptNavigationPath>
	{
	public:
		B3D_SCRIPT_TYPE_DEFINITION(kEngineAssembly, kEngineNs, "NavigationPath")

		static MonoObject* Box(const __NavigationPathInterop& value);
		static __NavigationPathInterop Unbox(MonoObject* value);
		static NavigationPath FromInterop(const __NavigationPathInterop& value);
		static __NavigationPathInterop ToInterop(const NavigationPath& value);

	private:
		ScriptNavigationPath();

	};
}
