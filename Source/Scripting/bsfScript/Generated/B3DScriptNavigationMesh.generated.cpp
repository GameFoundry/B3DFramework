//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DScriptNavigationMesh.generated.h"
#include "B3DMonoMethod.h"
#include "B3DMonoClass.h"
#include "B3DMonoUtil.h"
#include "../../../Engine/Core/Navigation/B3DNavigationMesh.h"
#include "B3DScriptResourceManager.h"
#include "Wrappers/B3DScriptRRefBase.h"
#include "../../../Engine/Core/Navigation/B3DNavigationMesh.h"
#include "B3DScriptNavigationSettings.generated.h"

namespace b3d
{
	ScriptNavigationMesh::ScriptNavigationMesh(const TResourceHandle<NavigationMesh>& nativeObject)
		:TScriptResourceWrapper(nativeObject)
	{
		RegisterEvents();
	}

	ScriptNavigationMesh::~ScriptNavigationMesh()
	{
		UnregisterEvents();
	}

	void ScriptNavigationMesh::SetupScriptBindings()
	{
		sInteropMetaData.ScriptClass->AddInternalCall("Internal_GetRef", (void*)&ScriptNavigationMesh::InternalGetRef);
		sInteropMetaData.ScriptClass->AddInternalCall("Internal_GetSettings", (void*)&ScriptNavigationMesh::InternalGetSettings);
		sInteropMetaData.ScriptClass->AddInternalCall("Internal_Create", (void*)&ScriptNavigationMesh::InternalCreate);

	}

	MonoObject* ScriptNavigationMesh::CreateScriptObject(bool construct)
	{
		bool dummy = false;
		void* ctorParams[1] = { &dummy };

		if(construct)
			return sInteropMetaData.ScriptClass->CreateInstance("bool", ctorParams);

		return sInteropMetaData.ScriptClass->CreateInstance(false);
	}
	MonoObject* ScriptNavigationMesh::InternalGetRef(ScriptNavigationMesh* self)
	{
		return self->GetOrCreateResourceReference();
	}

	void ScriptNavigationMesh::InternalGetSettings(ScriptNavigationMesh* self, __NavigationSettingsInterop* __output)
	{
		if(!self->IsNativeObjectValid())
		{
			*__output = {};
			return;
		}

		NavigationSettings tmp__output;
		tmp__output = static_cast<NavigationMesh*>(self->GetNativeObject())->GetSettings();

		__NavigationSettingsInterop interop__output;
		interop__output = ScriptNavigationSettings::ToInterop(tmp__output);
		MonoUtil::ValueCopy(__output, &interop__output, ScriptNavigationSettings::GetMetaData()->ScriptClass->GetInternalClass());
	}

	void ScriptNavigationMesh::InternalCreate(MonoObject* scriptObject, __NavigationSettingsInterop* settings)
	{
		NavigationSettings tmpsettings;
		tmpsettings = ScriptNavigationSettings::FromInterop(*settings);
		TResourceHandle<NavigationMesh> nativeObject = NavigationMesh::Create(tmpsettings);
		ScriptObjectWrapper::Create<ScriptNavigationMesh>(nativeObject, scriptObject);
	}
}
