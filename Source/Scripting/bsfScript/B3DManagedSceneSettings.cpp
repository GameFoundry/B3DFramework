//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DManagedSceneSettings.h"
#include "RTTI/B3DManagedSceneSettingsRTTI.h"
#include "Serialization/B3DManagedSerializableObject.h"
#include "Serialization/B3DManagedTypeInfo.h"

using namespace b3d;

RTTIType* ManagedSceneSettings::GetRttiStatic()
{
	return ManagedSceneSettingsRTTI::Instance();
}

RTTIType* ManagedSceneSettings::GetRtti() const
{
	return GetRttiStatic();
}

/** Checks if both objects have the same script type. */
static bool IsSameScriptType(const ManagedSerializableObject& lhs, const ManagedSerializableObject& rhs)
{
	return lhs.GetObjectInfo()->TypeInfo->Matches(rhs.GetObjectInfo()->TypeInfo);
}

TShared<ManagedSerializableObject> ManagedSceneSettingsCollection::Find(const ManagedSerializableObject& type) const
{
	const auto found = std::find_if(mSettings.begin(), mSettings.end(), [&type](const TShared<ManagedSerializableObject>& settings) { return IsSameScriptType(*settings, type); });
	return found != mSettings.end() ? *found : nullptr;
}

void ManagedSceneSettingsCollection::Set(const TShared<ManagedSerializableObject>& settings)
{
	const auto found = std::find_if(mSettings.begin(), mSettings.end(), [&settings](const TShared<ManagedSerializableObject>& existingSettings) { return IsSameScriptType(*existingSettings, *settings); });
	if(found != mSettings.end())
		*found = settings;
	else
		mSettings.push_back(settings);
}

RTTIType* ManagedSceneSettingsCollection::GetRttiStatic()
{
	return ManagedSceneSettingsCollectionRTTI::Instance();
}

RTTIType* ManagedSceneSettingsCollection::GetRtti() const
{
	return GetRttiStatic();
}
