//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Wrappers/B3DScriptManagedSceneSettings.h"
#include "B3DManagedSceneSettings.h"
#include "B3DMonoClass.h"
#include "B3DMonoUtil.h"
#include "Serialization/B3DManagedTypeInfo.h"
#include "Serialization/B3DScriptAssemblyManager.h"

using namespace b3d;

ScriptManagedSceneSettings::ScriptManagedSceneSettings(const TShared<ManagedSceneSettings>& nativeObject)
	: TScriptReflectableWrapper(nativeObject)
{
	RegisterEvents();
}

void ScriptManagedSceneSettings::SetupScriptBindings()
{
	sInteropMetaData.ScriptClass->AddInternalCall("Internal_CreateInstance", (void*)&ScriptManagedSceneSettings::InternalCreateInstance);
}

void ScriptManagedSceneSettings::InitializeAdditionalMetaData(ScriptTypeMetaData& metaData)
{
	TScriptReflectableWrapper::InitializeAdditionalMetaData(metaData);
	metaData.ReflectableCreateCallback = &CreateScriptObjectAndWrapper;
}

MonoObject* ScriptManagedSceneSettings::CreateScriptObjectAndWrapper(const TShared<IReflectable>& nativeObject)
{
	const TShared<ManagedSceneSettings> settings = B3DRTTICast<ManagedSceneSettings>(nativeObject);

	TShared<ManagedObjectInfo> objectInformation;
	if(!ScriptAssemblyManager::Instance().GetSerializableObjectInfo(settings->GetManagedNamespace(), settings->GetManagedTypeName(), objectInformation))
		return nullptr;

	// Create the wrapper before the constructor runs, so that it doesn't create another native object
	MonoObject* const scriptObject = objectInformation->ScriptClass->CreateInstance(false);
	ScriptObjectWrapper::Create<ScriptManagedSceneSettings>(settings, scriptObject);
	MonoClass::Construct(scriptObject);
	settings->MoveValuesToScriptObject(scriptObject, objectInformation);

	return scriptObject;
}

void ScriptManagedSceneSettings::InternalCreateInstance(MonoObject* scriptObject)
{
	if(GetScriptObjectWrapper(scriptObject) != nullptr)
		return;

	String typeNamespace;
	String typeName;
	MonoUtil::GetClassName(scriptObject, typeNamespace, typeName);

	ScriptObjectWrapper::Create<ScriptManagedSceneSettings>(B3DMakeShared<ManagedSceneSettings>(typeNamespace, typeName), scriptObject);
}
