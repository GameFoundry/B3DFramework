//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "B3DScriptObjectWrapper.h"
#include "../../../Engine/Core/Navigation/B3DNavigationQuery.h"

namespace b3d
{
	struct __NavigationPathOptionsInterop
	{
		uint32_t MaximumNodeCount;
		uint32_t AgentIndex;
		float SearchRadius;
		float SearchHeight;
	};

	class B3D_SCRIPT_INTEROP_EXPORT ScriptNavigationPathOptions : public TScriptTypeDefinition<ScriptNavigationPathOptions>
	{
	public:
		B3D_SCRIPT_TYPE_DEFINITION(kEngineAssembly, kEngineNs, "NavigationPathOptions")

		static MonoObject* Box(const __NavigationPathOptionsInterop& value);
		static __NavigationPathOptionsInterop Unbox(MonoObject* value);
		static NavigationPathOptions FromInterop(const __NavigationPathOptionsInterop& value);
		static __NavigationPathOptionsInterop ToInterop(const NavigationPathOptions& value);

	private:
		ScriptNavigationPathOptions();

	};
}
