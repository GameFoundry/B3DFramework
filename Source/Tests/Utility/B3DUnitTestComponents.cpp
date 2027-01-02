//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DUnitTestComponents.h"
#include "Physics/B3DPhysicsSceneSettings.h"
#include "RTTI/B3DUnitTestComponentsRTTI.h"
#include "Scene/B3DSceneInstance.h"
#include "Scene/B3DSceneObject.h"

using namespace b3d;

UnitTestComponentA::UnitTestComponentA(const HSceneObject& parent)
	: Component(parent)
{}

void UnitTestComponentA::OnCreated()
{
	GravityWhenCreated = SceneObject()->GetScene()->GetSettings<PhysicsSceneSettings>().Gravity;
}

RTTIType* UnitTestComponentA::GetRttiStatic()
{
	return UnitTestComponentARTTI::Instance();
}

RTTIType* UnitTestComponentA::GetRtti() const
{
	return GetRttiStatic();
}

UnitTestComponentB::UnitTestComponentB(const HSceneObject& parent)
	: Component(parent)
{}

RTTIType* UnitTestComponentB::GetRttiStatic()
{
	return UnitTestComponentBRTTI::Instance();
}

RTTIType* UnitTestComponentB::GetRtti() const
{
	return GetRttiStatic();
}
