//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Scene/B3DSceneSettings.h"
#include "RTTI/B3DSceneSettingsRTTI.h"
#include "Serialization/B3DBinaryCloner.h"

using namespace b3d;

bool SceneSettings::TypeEquals(const SceneSettings& other) const
{
	return B3DRTTIIsSameType(this, &other);
}

TShared<SceneSettings> SceneSettings::Clone() const
{
	return B3DRTTICast<SceneSettings>(BinaryCloner::Clone(const_cast<SceneSettings*>(this)));
}

RTTIType* SceneSettings::GetRttiStatic()
{
	return SceneSettingsRTTI::Instance();
}

RTTIType* SceneSettings::GetRtti() const
{
	return GetRttiStatic();
}

const SceneSettings* SceneSettingsCollection::Find(const SceneSettings& type) const
{
	const auto found = std::find_if(mSettings.begin(), mSettings.end(), [&type](const TShared<SceneSettings>& settings) { return settings->TypeEquals(type); });
	return found != mSettings.end() ? found->get() : nullptr;
}

void SceneSettingsCollection::SetShared(const TShared<SceneSettings>& settings)
{
	const auto found = std::find_if(mSettings.begin(), mSettings.end(), [&settings](const TShared<SceneSettings>& existingSettings) { return existingSettings->TypeEquals(*settings); });
	if(found != mSettings.end())
		*found = settings;
	else
		mSettings.push_back(settings);
}
