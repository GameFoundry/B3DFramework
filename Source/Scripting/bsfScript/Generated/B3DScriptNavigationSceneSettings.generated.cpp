//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DScriptNavigationSceneSettings.generated.h"
#include "B3DMonoMethod.h"
#include "B3DMonoClass.h"
#include "B3DMonoUtil.h"
#include "B3DScriptNavigationSettings.generated.h"

namespace b3d
{
	ScriptNavigationSceneSettings::ScriptNavigationSceneSettings(const TShared<NavigationSceneSettings>& nativeObject)
		:TScriptReflectableWrapper(nativeObject)
	{
		RegisterEvents();
	}

	ScriptNavigationSceneSettings::~ScriptNavigationSceneSettings()
	{
		UnregisterEvents();
	}

	void ScriptNavigationSceneSettings::SetupScriptBindings()
	{
		sInteropMetaData.ScriptClass->AddInternalCall("Internal_NavigationSceneSettings", (void*)&ScriptNavigationSceneSettings::InternalNavigationSceneSettings);
		sInteropMetaData.ScriptClass->AddInternalCall("Internal_GetBuildSettings", (void*)&ScriptNavigationSceneSettings::InternalGetBuildSettings);
		sInteropMetaData.ScriptClass->AddInternalCall("Internal_SetBuildSettings", (void*)&ScriptNavigationSceneSettings::InternalSetBuildSettings);

	}

	MonoObject* ScriptNavigationSceneSettings::CreateScriptObject(bool construct)
	{
		bool dummy = false;
		void* ctorParams[1] = { &dummy };

		if(construct)
			return sInteropMetaData.ScriptClass->CreateInstance("bool", ctorParams);

		return sInteropMetaData.ScriptClass->CreateInstance(false);
	}
	void ScriptNavigationSceneSettings::InternalNavigationSceneSettings(MonoObject* scriptObject)
	{
		TShared<NavigationSceneSettings> nativeObject = B3DMakeShared<NavigationSceneSettings>();
		ScriptObjectWrapper::Create<ScriptNavigationSceneSettings>(nativeObject, scriptObject);
	}

	void ScriptNavigationSceneSettings::InternalGetBuildSettings(ScriptNavigationSceneSettings* self, __NavigationSettingsInterop* __output)
	{
		NavigationSettings tmp__output;
		if(!self->IsNativeObjectValid())
		{
			*__output = {};
			return;
		}

		tmp__output = static_cast<NavigationSceneSettings*>(self->GetNativeObject())->BuildSettings;

		__NavigationSettingsInterop interop__output;
		interop__output = ScriptNavigationSettings::ToInterop(tmp__output);
		MonoUtil::ValueCopy(__output, &interop__output, ScriptNavigationSettings::GetMetaData()->ScriptClass->GetInternalClass());


	}

	void ScriptNavigationSceneSettings::InternalSetBuildSettings(ScriptNavigationSceneSettings* self, __NavigationSettingsInterop* value)
	{
		if(!self->IsNativeObjectValid())
			return;

		NavigationSettings tmpvalue;
		tmpvalue = ScriptNavigationSettings::FromInterop(*value);
		static_cast<NavigationSceneSettings*>(self->GetNativeObject())->BuildSettings = tmpvalue;
	}
}
