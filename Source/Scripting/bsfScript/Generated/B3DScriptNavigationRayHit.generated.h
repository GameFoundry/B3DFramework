//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "B3DScriptObjectWrapper.h"
#include "../../../Engine/Core/Navigation/B3DNavigationQuery.h"
#include "../../../Engine/Utility/Math/B3DVector3.h"

namespace b3d
{
	struct __NavigationRayHitInterop
	{
		TVector3<float> Point;
		TVector3<float> Normal;
		float Distance;
	};

	class B3D_SCRIPT_INTEROP_EXPORT ScriptNavigationRayHit : public TScriptTypeDefinition<ScriptNavigationRayHit>
	{
	public:
		B3D_SCRIPT_TYPE_DEFINITION(kEngineAssembly, kEngineNs, "NavigationRayHit")

		static MonoObject* Box(const __NavigationRayHitInterop& value);
		static __NavigationRayHitInterop Unbox(MonoObject* value);
		static NavigationRayHit FromInterop(const __NavigationRayHitInterop& value);
		static __NavigationRayHitInterop ToInterop(const NavigationRayHit& value);

	private:
		ScriptNavigationRayHit();

	};
}
