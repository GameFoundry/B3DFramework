//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DScriptPhysicsSceneSettings.generated.h"
#include "B3DMonoMethod.h"
#include "B3DMonoClass.h"
#include "B3DMonoUtil.h"
#include "B3DScriptTVector3.generated.h"

namespace b3d
{
	ScriptPhysicsSceneSettings::ScriptPhysicsSceneSettings(const TShared<PhysicsSceneSettings>& nativeObject)
		:TScriptReflectableWrapper(nativeObject)
	{
		RegisterEvents();
	}

	ScriptPhysicsSceneSettings::~ScriptPhysicsSceneSettings()
	{
		UnregisterEvents();
	}

	void ScriptPhysicsSceneSettings::SetupScriptBindings()
	{
		sInteropMetaData.ScriptClass->AddInternalCall("Internal_PhysicsSceneSettings", (void*)&ScriptPhysicsSceneSettings::InternalPhysicsSceneSettings);
		sInteropMetaData.ScriptClass->AddInternalCall("Internal_GetGravity", (void*)&ScriptPhysicsSceneSettings::InternalGetGravity);
		sInteropMetaData.ScriptClass->AddInternalCall("Internal_SetGravity", (void*)&ScriptPhysicsSceneSettings::InternalSetGravity);

	}

	MonoObject* ScriptPhysicsSceneSettings::CreateScriptObject(bool construct)
	{
		bool dummy = false;
		void* ctorParams[1] = { &dummy };

		if(construct)
			return sInteropMetaData.ScriptClass->CreateInstance("bool", ctorParams);

		return sInteropMetaData.ScriptClass->CreateInstance(false);
	}
	void ScriptPhysicsSceneSettings::InternalPhysicsSceneSettings(MonoObject* scriptObject)
	{
		TShared<PhysicsSceneSettings> nativeObject = B3DMakeShared<PhysicsSceneSettings>();
		ScriptObjectWrapper::Create<ScriptPhysicsSceneSettings>(nativeObject, scriptObject);
	}

	void ScriptPhysicsSceneSettings::InternalGetGravity(ScriptPhysicsSceneSettings* self, TVector3<float>* __output)
	{
		TVector3<float> tmp__output;
		if(!self->IsNativeObjectValid())
		{
			*__output = {};
			return;
		}

		tmp__output = static_cast<PhysicsSceneSettings*>(self->GetNativeObject())->Gravity;

		*__output = tmp__output;


	}

	void ScriptPhysicsSceneSettings::InternalSetGravity(ScriptPhysicsSceneSettings* self, TVector3<float>* value)
	{
		if(!self->IsNativeObjectValid())
			return;

		static_cast<PhysicsSceneSettings*>(self->GetNativeObject())->Gravity = *value;
	}
}
