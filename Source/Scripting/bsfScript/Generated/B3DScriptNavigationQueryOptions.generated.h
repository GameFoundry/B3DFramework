//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "B3DScriptObjectWrapper.h"
#include "../../../Engine/Core/Navigation/B3DNavigationQuery.h"

namespace b3d
{
	class B3D_SCRIPT_INTEROP_EXPORT ScriptNavigationQueryOptions : public TScriptTypeDefinition<ScriptNavigationQueryOptions>
	{
	public:
		B3D_SCRIPT_TYPE_DEFINITION(kEngineAssembly, kEngineNs, "NavigationQueryOptions")

		static MonoObject* Box(const NavigationQueryOptions& value);
		static NavigationQueryOptions Unbox(MonoObject* value);

	private:
		ScriptNavigationQueryOptions();

	};
}
