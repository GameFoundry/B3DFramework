//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Navigation/B3DNavigationScene.h"
#include "B3DApplication.h"
#include "Navigation/B3DNavigationChunk.h"
#include "Navigation/B3DNavigationGraph.h"
#include "Navigation/B3DNavigationSceneSettings.h"
#include "Scene/B3DSceneInstance.h"
#include "Threading/B3DScheduler.h"

using namespace b3d;

NavigationScene::NavigationScene()
{
	const NavigationSettings settings = NavigationSceneSettings().BuildSettings;
	mGraph = B3DMakeShared<NavigationGraph>(settings);
	mSettingsHash = settings.GenerateHash();
}

NavigationScene::~NavigationScene()
{
	mSettingsChangedHandle.Disconnect();
	mGraph->StopChanges();
}

TAsyncOp<void> NavigationScene::AddChunksAsync(TArrayView<const HNavigationChunk> chunks)
{
	Vector<TShared<NavigationChunk>> loadedChunks;
	loadedChunks.reserve(chunks.Size());
	for(const HNavigationChunk& chunk : chunks)
	{
		if(chunk.IsLoaded())
			loadedChunks.push_back(chunk.GetShared());
		else
			B3D_LOG(Error, LogNavigation, "Cannot add a navigation chunk that isn't loaded.");
	}

	return mGraph->QueueChange(std::move(loadedChunks), {});
}

TAsyncOp<void> NavigationScene::RemoveChunksAsync(TArrayView<const NavigationGridCoordinates> chunks)
{
	return mGraph->QueueChange({}, Vector<NavigationGridCoordinates>(chunks.begin(), chunks.end()));
}

bool NavigationScene::FindPath(const Vector3& start, const Vector3& end, NavigationPath& outPath, const NavigationPathOptions& options) const
{
	return mGraph->FindPath(start, end, outPath, options);
}

TAsyncOp<NavigationPath> NavigationScene::FindPathAsync(const Vector3& start, const Vector3& end, const NavigationPathOptions& options) const
{
	TAsyncOp<NavigationPath> operation;
	GetApplication().GetTaskScheduler().Post(SchedulerTask([graph = mGraph, operation, start, end, options]() mutable
	{
		NavigationPath path;
		graph->FindPath(start, end, path, options);
		operation.CompleteOperation(std::move(path));
	}, "Find navigation path"));

	return operation;
}

bool NavigationScene::IsPathValid(const NavigationPath& path) const
{
	return mGraph->IsPathValid(path);
}

bool NavigationScene::FindNearestPoint(const Vector3& position, Vector3& outPoint, const NavigationQueryOptions& options) const
{
	return mGraph->FindNearestPoint(position, outPoint, options);
}

bool NavigationScene::RayCast(const Vector3& start, const Vector3& end, NavigationRayHit& outHit, const NavigationQueryOptions& options) const
{
	return mGraph->RayCast(start, end, outHit, options);
}

void NavigationScene::SetOwner(const TShared<SceneInstance>& scene)
{
	const auto fnApplySettings = [this, scene = scene.get()] { SetSettings(scene->GetSettings<NavigationSceneSettings>().BuildSettings); };
	fnApplySettings();

	mSettingsChangedHandle.Disconnect();
	mSettingsChangedHandle = scene->OnSettingsChanged.Connect(fnApplySettings);
}

void NavigationScene::SetSettings(const NavigationSettings& settings)
{
	const u64 settingsHash = settings.GenerateHash();
	if(settingsHash == mSettingsHash)
		return;

	mSettingsHash = settingsHash;
	mGraph->QueueSettingsChange(settings);
}

TShared<NavigationScene> NavigationScene::Create()
{
	return B3DMakeShared<NavigationScene>();
}
