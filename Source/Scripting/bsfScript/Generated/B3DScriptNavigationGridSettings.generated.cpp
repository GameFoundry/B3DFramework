//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DScriptNavigationGridSettings.generated.h"
#include "B3DMonoMethod.h"
#include "B3DMonoClass.h"
#include "B3DMonoUtil.h"

namespace b3d
{
	ScriptNavigationGridSettings::ScriptNavigationGridSettings()
	{ }

	MonoObject* ScriptNavigationGridSettings::Box(const __NavigationGridSettingsInterop& value)
	{
		return MonoUtil::Box(sInteropMetaData.ScriptClass->GetInternalClass(), (void*)&value);
	}

	__NavigationGridSettingsInterop ScriptNavigationGridSettings::Unbox(MonoObject* value)
	{
		return *(__NavigationGridSettingsInterop*)MonoUtil::Unbox(value);
	}

	NavigationGridSettings ScriptNavigationGridSettings::FromInterop(const __NavigationGridSettingsInterop& value)
	{
		NavigationGridSettings output;
		output.CellSize = value.CellSize;
		output.CellHeight = value.CellHeight;
		output.TileCellCount = value.TileCellCount;
		output.ChunkTileCount = value.ChunkTileCount;

		return output;
	}

	__NavigationGridSettingsInterop ScriptNavigationGridSettings::ToInterop(const NavigationGridSettings& value)
	{
		__NavigationGridSettingsInterop output;
		output.CellSize = value.CellSize;
		output.CellHeight = value.CellHeight;
		output.TileCellCount = value.TileCellCount;
		output.ChunkTileCount = value.ChunkTileCount;

		return output;
	}

}
