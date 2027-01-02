//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Scene/B3DScene.h"
#include "RTTI/B3DSceneRTTI.h"
#include "Resources/B3DResources.h"
#include "Scene/B3DSceneObject.h"
#include "Scene/B3DPrefabUtility.h"
#include "B3DGameObjectCollection.h"
#include "Scene/B3DSceneInstance.h"

using namespace b3d;

Scene::Scene()
	: Resource(false), mGameObjectCollection(GameObjectCollection::Create())
{
}

Scene::~Scene()
{
	if(mRoot != nullptr)
		mRoot->Destroy(true);
}

HScene Scene::Create(const HSceneObject& root)
{
	return CreateInternal(root, SceneSettingsCollection());
}

HScene Scene::Create(const TShared<SceneInstance>& sceneInstance)
{
	return CreateInternal(sceneInstance->GetRoot(), sceneInstance->GetSettingsCollection());
}

HScene Scene::CreateInternal(const HSceneObject& root, const SceneSettingsCollection& settings)
{
	TShared<Scene> newScene = CreateEmpty();
	newScene->mUUID = UUIDGenerator::GenerateRandom(); // TODO - This should be done automatically on resource creation

	newScene->ReplaceContents(root, settings);
	newScene->Initialize();

	return B3DStaticResourceCast<Scene>(GetResources().CreateResourceHandle(newScene, newScene->mUUID));
}

TShared<Scene> Scene::CreateEmpty()
{
	TShared<Scene> newScene = B3DMakeSharedFromExisting<Scene>(new(B3DAllocate<Scene>()) Scene());
	newScene->SetShared(newScene);

	return newScene;
}

void Scene::ReplaceContents(const TShared<SceneInstance>& sceneInstance)
{
	ReplaceContents(sceneInstance->GetRoot(), sceneInstance->GetSettingsCollection());
}

void Scene::ReplaceContents(const HSceneObject& sceneObject, const SceneSettingsCollection& settings)
{
	const TShared<GameObjectCollection> newGameObjectCollection = GameObjectCollection::Create();
	HSceneObject newRoot = sceneObject->Clone(newGameObjectCollection, true);

	// Remove objects that should not be saved
	FrameAllocatorScope frameScope;
	FrameVector<HSceneObject> sceneObjectsToDestroy;
	newRoot->IterateHierarchy([&sceneObjectsToDestroy](const HSceneObject& sceneObject) {
		if(sceneObject->HasFlag(SceneObjectFlag::DontSave) || sceneObject->HasFlag(SceneObjectFlag::RuntimePersistent))
		{
			sceneObjectsToDestroy.push_back(sceneObject);
			return false;
		}

		return true;
	}, nullptr);

	for(const auto& entry : sceneObjectsToDestroy)
		entry->Destroy();

	if(mRoot.IsValid())
		mRoot->Destroy(true);

	mRoot = newRoot;
	mGameObjectCollection = newGameObjectCollection;
	mSettings = settings;

	// TODO - Might need to record nested prefab instance deltas here
}

TShared<SceneInstance> Scene::Instantiate() const
{
	TShared<SceneInstance> sceneInstance;
	Instantiate(sceneInstance);

	return sceneInstance;
}

HSceneObject Scene::Instantiate(TShared<SceneInstance>& inOutSceneInstance) const
{
	if(mRoot == nullptr)
		return HSceneObject();

	TShared<GameObjectCollection> gameObjectCollection;
	if(inOutSceneInstance != nullptr)
		gameObjectCollection = inOutSceneInstance->GetGameObjectCollection();
	else
		gameObjectCollection = GameObjectCollection::Create();

	HSceneObject clone;
	if(mRoot == nullptr)
		clone = HSceneObject();
	else 
		clone = mRoot->Clone(gameObjectCollection);

	if(inOutSceneInstance != nullptr)
	{
		inOutSceneInstance->SetRoot(clone);
		inOutSceneInstance->SetAssociatedResourceId(GetId());
	}
	else
		inOutSceneInstance = SceneInstance::Create("SceneInstance", clone, GetId());

	// Components can read the settings as soon as they're initialized
	inOutSceneInstance->SetSettingsCollection(mSettings);
	clone->Initialize();
	return clone;
}

RTTIType* Scene::GetRttiStatic()
{
	return SceneRTTI::Instance();
}

RTTIType* Scene::GetRtti() const
{
	return Scene::GetRttiStatic();
}
