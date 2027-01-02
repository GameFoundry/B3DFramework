//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Extensions/B3DSceneInstanceEx.h"

using namespace b3d;

TShared<SceneSettings> SceneInstanceEx::GetSettings(const TShared<SceneInstance>& thisPtr, const TShared<SceneSettings>& type)
{
	if(!B3D_ENSURE_LOG(type != nullptr, "Scene settings defined in script code must derive from ManagedSceneSettings."))
		return nullptr;

	const SceneSettings* const settings = thisPtr->GetSettingsCollection().Find(*type);
	return settings != nullptr ? settings->Clone() : nullptr;
}

void SceneInstanceEx::SetSettings(const TShared<SceneInstance>& thisPtr, const TShared<SceneSettings>& settings)
{
	if(!B3D_ENSURE_LOG(settings != nullptr, "Scene settings defined in script code must derive from ManagedSceneSettings."))
		return;

	SceneSettingsCollection collection = thisPtr->GetSettingsCollection();
	collection.SetShared(settings->Clone());
	thisPtr->SetSettingsCollection(collection);
}
