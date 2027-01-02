//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DManagedSceneSettings.h"
#include "B3DScriptObjectWrapper.h"
#include "RTTI/B3DManagedSceneSettingsRTTI.h"
#include "Serialization/B3DManagedSerializableObject.h"

using namespace b3d;

bool ManagedSceneSettings::TypeEquals(const SceneSettings& other) const
{
	if(!SceneSettings::TypeEquals(other))
		return false;

	const ManagedSceneSettings& otherSettings = static_cast<const ManagedSceneSettings&>(other);
	return mNamespace == otherSettings.mNamespace && mTypeName == otherSettings.mTypeName;
}

MonoObject* ManagedSceneSettings::GetManagedInstance() const
{
	const ScriptObjectWrapper* const scriptObjectWrapper = (ScriptObjectWrapper*)GetScriptObjectWrapper();
	return scriptObjectWrapper != nullptr ? scriptObjectWrapper->GetScriptObject() : nullptr;
}

void ManagedSceneSettings::MoveValuesToScriptObject(MonoObject* scriptObject, const TShared<ManagedObjectInfo>& objectInformation)
{
	if(mSerializedObjectData == nullptr)
		return;

	mSerializedObjectData->Deserialize(scriptObject, objectInformation);
	mSerializedObjectData = nullptr;
}

RTTIType* ManagedSceneSettings::GetRttiStatic()
{
	return ManagedSceneSettingsRTTI::Instance();
}

RTTIType* ManagedSceneSettings::GetRtti() const
{
	return GetRttiStatic();
}
