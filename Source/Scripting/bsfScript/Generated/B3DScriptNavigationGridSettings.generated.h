//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "B3DScriptObjectWrapper.h"
#include "../../../Engine/Core/Navigation/B3DNavigationSettings.h"

namespace b3d
{
	struct __NavigationGridSettingsInterop
	{
		float CellSize;
		float CellHeight;
		uint32_t TileCellCount;
		uint32_t ChunkTileCount;
	};

	class B3D_SCRIPT_INTEROP_EXPORT ScriptNavigationGridSettings : public TScriptTypeDefinition<ScriptNavigationGridSettings>
	{
	public:
		B3D_SCRIPT_TYPE_DEFINITION(kEngineAssembly, kEngineNs, "NavigationGridSettings")

		static MonoObject* Box(const __NavigationGridSettingsInterop& value);
		static __NavigationGridSettingsInterop Unbox(MonoObject* value);
		static NavigationGridSettings FromInterop(const __NavigationGridSettingsInterop& value);
		static __NavigationGridSettingsInterop ToInterop(const NavigationGridSettings& value);

	private:
		ScriptNavigationGridSettings();

	};
}
