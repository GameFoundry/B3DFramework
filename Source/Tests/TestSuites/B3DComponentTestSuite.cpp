//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DComponentTestSuite.h"

#include "B3DUnitTestComponents.h"
#include "Components/B3DLight.h"
#include "Scene/B3DSceneInstance.h"
#include "Scene/B3DSceneObject.h"

using namespace b3d;

ComponentTestSuite::ComponentTestSuite()
	: TestSuite("ComponentTestSuite")
{
	B3D_ADD_TEST(ComponentTestSuite::TestDisabledComponentClone)
	B3D_ADD_TEST(ComponentTestSuite::TestAddComponentToInactiveSceneObject)
	B3D_ADD_TEST(ComponentTestSuite::TestLightAttenuationRadiusClone)
}

void ComponentTestSuite::TestDisabledComponentClone()
{
	const TShared<SceneInstance> scene = SceneInstance::Create("TestDisabledComponentClone");

	const HSceneObject sceneObject = scene->CreateSceneObject("SceneObject");
	const HUnitTestComponentA component = sceneObject->AddComponent<UnitTestComponentA>();
	component->SetEnabled(false);

	const HSceneObject clonedSceneObject = sceneObject->Clone();
	const HUnitTestComponentA clonedComponent = clonedSceneObject->GetComponent<UnitTestComponentA>();
	B3D_TEST_ASSERT(clonedComponent != nullptr)
	B3D_TEST_ASSERT(!clonedComponent->GetEnabled(true))
	B3D_TEST_ASSERT(!clonedComponent->GetEnabled())

	scene->Update();
	B3D_TEST_ASSERT(clonedComponent->EnabledCount == 0)
	B3D_TEST_ASSERT(clonedComponent->UpdateCount == 0)

	clonedComponent->SetEnabled(true);
	scene->Update();
	B3D_TEST_ASSERT(clonedComponent->GetEnabled())
	B3D_TEST_ASSERT(clonedComponent->EnabledCount == 1)
	B3D_TEST_ASSERT(clonedComponent->UpdateCount == 1)

	scene->Destroy();
}

void ComponentTestSuite::TestAddComponentToInactiveSceneObject()
{
	const TShared<SceneInstance> scene = SceneInstance::Create("TestAddComponentToInactiveSceneObject");

	const HSceneObject sceneObject = scene->CreateSceneObject("SceneObject");
	sceneObject->SetActive(false);

	const HUnitTestComponentA component = sceneObject->AddComponent<UnitTestComponentA>();
	B3D_TEST_ASSERT(component->GetEnabled(true))
	B3D_TEST_ASSERT(!component->GetEnabled())

	scene->Update();
	B3D_TEST_ASSERT(component->EnabledCount == 0)
	B3D_TEST_ASSERT(component->UpdateCount == 0)

	sceneObject->SetActive(true);
	scene->Update();
	B3D_TEST_ASSERT(component->GetEnabled())
	B3D_TEST_ASSERT(component->EnabledCount == 1)
	B3D_TEST_ASSERT(component->DisabledCount == 0)
	B3D_TEST_ASSERT(component->UpdateCount == 1)

	scene->Destroy();
}

void ComponentTestSuite::TestLightAttenuationRadiusClone()
{
	const TShared<SceneInstance> scene = SceneInstance::Create("TestLightAttenuationRadiusClone");

	const HSceneObject sceneObject = scene->CreateSceneObject("SceneObject");
	const HLight light = sceneObject->AddComponent<Light>();
	light->SetIntensity(2500.0f);
	light->SetAttenuationRadius(9.0f);

	const HLight clonedLight = sceneObject->Clone()->GetComponent<Light>();
	B3D_TEST_ASSERT(clonedLight->GetAttenuationRadius() == 9.0f)
	B3D_TEST_ASSERT(clonedLight->GetBounds().Radius == 9.0f)

	light->SetUseAutoAttenuation(true);
	const HLight clonedAutomaticLight = sceneObject->Clone()->GetComponent<Light>();
	B3D_TEST_ASSERT(light->GetAttenuationRadius() > 100.0f)
	B3D_TEST_ASSERT(clonedAutomaticLight->GetAttenuationRadius() == light->GetAttenuationRadius())

	scene->Destroy();
}
