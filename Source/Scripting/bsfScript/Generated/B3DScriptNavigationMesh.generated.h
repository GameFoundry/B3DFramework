//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "B3DScriptResourceWrapper.h"
#include "../../../Engine/Core/Navigation/B3DNavigationSettings.h"

namespace b3d { class NavigationMesh; }
namespace b3d { struct __NavigationSettingsInterop; }
namespace b3d
{
	class B3D_SCRIPT_INTEROP_EXPORT ScriptNavigationMesh : public TScriptResourceWrapper<NavigationMesh, ScriptNavigationMesh>
	{
	public:
		B3D_SCRIPT_TYPE_DEFINITION(kEngineAssembly, kEngineNs, "NavigationMesh")

		ScriptNavigationMesh(const TResourceHandle<NavigationMesh>& nativeObject);
		~ScriptNavigationMesh();

		static void SetupScriptBindings();

		static MonoObject* CreateScriptObject(bool construct);

	private:
		static MonoObject* InternalGetRef(ScriptNavigationMesh* self);

		static void InternalGetSettings(ScriptNavigationMesh* self, __NavigationSettingsInterop* __output);
		static void InternalCreate(MonoObject* scriptObject, __NavigationSettingsInterop* settings);
	};
}
