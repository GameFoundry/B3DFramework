//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "../../../Engine/Core/Navigation/B3DNavigationScene.h"
#include "B3DScriptNonReflectableWrapper.h"
#include "../../../Engine/Utility/Math/B3DVector3.h"
#include "../../../Engine/Core/Navigation/B3DNavigationQuery.h"
#include "../../../Engine/Core/Navigation/B3DNavigationQuery.h"
#include "../../../Engine/Core/Navigation/B3DNavigationQuery.h"
#include "../../../Engine/Core/Navigation/B3DNavigationQuery.h"

namespace b3d { struct __NavigationPathInterop; }
namespace b3d { struct __NavigationRayHitInterop; }
namespace b3d { struct __NavigationPathOptionsInterop; }
namespace b3d
{
	class B3D_SCRIPT_INTEROP_EXPORT ScriptNavigationScene : public TScriptNonReflectableWrapper<NavigationScene, ScriptNavigationScene>
	{
	public:
		B3D_SCRIPT_TYPE_DEFINITION(kEngineAssembly, kEngineNs, "NavigationScene")

		ScriptNavigationScene(const TShared<NavigationScene>& nativeObject);
		~ScriptNavigationScene();

		static void SetupScriptBindings();

		static MonoObject* CreateScriptObject(bool construct);

	private:
		static void InternalSetNavigationMesh(ScriptNavigationScene* self, MonoObject* mesh);
		static MonoObject* InternalGetNavigationMesh(ScriptNavigationScene* self);
		static bool InternalFindPath(ScriptNavigationScene* self, TVector3<float>* start, TVector3<float>* end, __NavigationPathInterop* outPath, __NavigationPathOptionsInterop* options);
		static MonoObject* InternalFindPathAsync(ScriptNavigationScene* self, TVector3<float>* start, TVector3<float>* end, __NavigationPathOptionsInterop* options);
		static bool InternalIsPathValid(ScriptNavigationScene* self, __NavigationPathInterop* path);
		static bool InternalFindNearestPoint(ScriptNavigationScene* self, TVector3<float>* position, TVector3<float>* outPoint, NavigationQueryOptions* options);
		static bool InternalRayCast(ScriptNavigationScene* self, TVector3<float>* start, TVector3<float>* end, __NavigationRayHitInterop* outHit, NavigationQueryOptions* options);
	};
}
