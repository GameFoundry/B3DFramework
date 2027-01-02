//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Navigation/B3DNavigationSceneSettings.h"
#include "RTTI/B3DNavigationSceneSettingsRTTI.h"

using namespace b3d;

NavigationSceneSettings::NavigationSceneSettings()
{
	BuildSettings.Agents.push_back(NavigationAgentSettings());
}

RTTIType* NavigationSceneSettings::GetRttiStatic()
{
	return NavigationSceneSettingsRTTI::Instance();
}

RTTIType* NavigationSceneSettings::GetRtti() const
{
	return GetRttiStatic();
}
