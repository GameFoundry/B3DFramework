//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Physics/B3DPhysicsSceneSettings.h"
#include "RTTI/B3DPhysicsSceneSettingsRTTI.h"

using namespace b3d;

RTTIType* PhysicsSceneSettings::GetRttiStatic()
{
	return PhysicsSceneSettingsRTTI::Instance();
}

RTTIType* PhysicsSceneSettings::GetRtti() const
{
	return GetRttiStatic();
}
