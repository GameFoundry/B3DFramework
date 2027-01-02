//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Wrappers/B3DScriptManagedSceneSettings.h"
#include "B3DManagedSceneSettings.h"
#include "B3DMonoClass.h"
#include "B3DScriptSceneInstance.generated.h"
#include "Serialization/B3DBinaryCloner.h"
#include "Serialization/B3DManagedSerializableObject.h"

using namespace b3d;

ScriptManagedSceneSettings::ScriptManagedSceneSettings(const TShared<ManagedSceneSettings>& nativeObject)
	: TScriptReflectableWrapper(nativeObject)
{
	RegisterEvents();
}

void ScriptManagedSceneSettings::SetupScriptBindings()
{
	sInteropMetaData.ScriptClass->AddInternalCall("Internal_CreateInstance", (void*)&ScriptManagedSceneSettings::InternalCreateInstance);
	sInteropMetaData.ScriptClass->AddInternalCall("Internal_Read", (void*)&ScriptManagedSceneSettings::InternalRead);
	sInteropMetaData.ScriptClass->AddInternalCall("Internal_Write", (void*)&ScriptManagedSceneSettings::InternalWrite);
}

void ScriptManagedSceneSettings::InternalCreateInstance(MonoObject* scriptObject)
{
	ScriptObjectWrapper::Create<ScriptManagedSceneSettings>(B3DMakeShared<ManagedSceneSettings>(), scriptObject);
}

void ScriptManagedSceneSettings::InternalRead(ScriptSceneInstance* sceneInstance, MonoObject* inOutSettings)
{
	const TShared<ManagedSerializableObject> data = ManagedSerializableObject::CreateFromExisting(inOutSettings);
	if(!sceneInstance->IsNativeObjectValid() || !B3D_ENSURE(data != nullptr))
		return;

	const TShared<ManagedSerializableObject> storedSettings = static_cast<SceneInstance*>(sceneInstance->GetNativeObject())->GetSettings<ManagedSceneSettingsCollection>().Find(*data);
	if(storedSettings != nullptr)
		B3DRTTICast<ManagedSerializableObject>(BinaryCloner::Clone(storedSettings.get()))->Deserialize(inOutSettings, data->GetObjectInfo());
}

void ScriptManagedSceneSettings::InternalWrite(ScriptSceneInstance* sceneInstance, MonoObject* settings)
{
	const TShared<ManagedSerializableObject> data = ManagedSerializableObject::CreateFromExisting(settings);
	if(!sceneInstance->IsNativeObjectValid() || !B3D_ENSURE(data != nullptr))
		return;

	data->Serialize();

	SceneInstance* const nativeSceneInstance = static_cast<SceneInstance*>(sceneInstance->GetNativeObject());
	ManagedSceneSettingsCollection collection = nativeSceneInstance->GetSettings<ManagedSceneSettingsCollection>();
	collection.Set(data);
	nativeSceneInstance->SetSettings(collection);
}
