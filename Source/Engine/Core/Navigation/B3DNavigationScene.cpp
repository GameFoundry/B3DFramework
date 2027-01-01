//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Navigation/B3DNavigationScene.h"
#include "B3DApplication.h"
#include "Navigation/B3DNavigationChunk.h"
#include "Navigation/B3DNavigationGraph.h"
#include "Navigation/B3DNavigationMesh.h"
#include "Threading/B3DScheduler.h"

using namespace b3d;

NavigationScene::NavigationScene() = default;

NavigationScene::~NavigationScene()
{
	if(mGraph != nullptr)
		mGraph->StopChanges();
}

void NavigationScene::SetNavigationMesh(const HNavigationMesh& mesh)
{
	if(mGraph != nullptr)
		mGraph->StopChanges();

	mNavigationMesh = nullptr;
	mGraph = nullptr;

	if(mesh == nullptr)
		return;

	if(!mesh.IsLoaded())
	{
		B3D_LOG(Error, LogNavigation, "Cannot use a navigation mesh that isn't loaded.");
		return;
	}

	if(!mesh->GetSettings().Validate())
		return;

	mNavigationMesh = mesh;
	mGraph = B3DMakeShared<NavigationGraph>(mesh->GetSettings());
}

TAsyncOp<void> NavigationScene::AddChunksAsync(TArrayView<const HNavigationChunk> chunks)
{
	Vector<TShared<NavigationChunk>> loadedChunks;
	if(mGraph == nullptr)
		B3D_LOG(Error, LogNavigation, "Cannot add navigation chunks to a scene without a navigation mesh.");
	else
	{
		loadedChunks.reserve(chunks.Size());
		for(const HNavigationChunk& chunk : chunks)
		{
			if(chunk.IsLoaded())
				loadedChunks.push_back(chunk.GetShared());
			else
				B3D_LOG(Error, LogNavigation, "Cannot add a navigation chunk that isn't loaded.");
		}
	}

	if(loadedChunks.empty())
	{
		TAsyncOp<void> operation;
		operation.CompleteOperation();

		return operation;
	}

	return mGraph->QueueChange(std::move(loadedChunks), {});
}

TAsyncOp<void> NavigationScene::RemoveChunksAsync(TArrayView<const NavigationGridCoordinates> chunks)
{
	if(mGraph == nullptr)
	{
		TAsyncOp<void> operation;
		operation.CompleteOperation();

		return operation;
	}

	return mGraph->QueueChange({}, Vector<NavigationGridCoordinates>(chunks.begin(), chunks.end()));
}

bool NavigationScene::FindPath(const Vector3& start, const Vector3& end, NavigationPath& outPath, const NavigationPathOptions& options) const
{
	if(mGraph == nullptr)
	{
		outPath = NavigationPath();
		return false;
	}

	return mGraph->FindPath(start, end, outPath, options);
}

TAsyncOp<NavigationPath> NavigationScene::FindPathAsync(const Vector3& start, const Vector3& end, const NavigationPathOptions& options) const
{
	TAsyncOp<NavigationPath> operation;
	if(mGraph == nullptr)
	{
		operation.CompleteOperation(NavigationPath());
		return operation;
	}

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
	return mGraph != nullptr && mGraph->IsPathValid(path);
}

bool NavigationScene::FindNearestPoint(const Vector3& position, Vector3& outPoint, const NavigationQueryOptions& options) const
{
	return mGraph != nullptr && mGraph->FindNearestPoint(position, outPoint, options);
}

bool NavigationScene::RayCast(const Vector3& start, const Vector3& end, NavigationRayHit& outHit, const NavigationQueryOptions& options) const
{
	if(mGraph == nullptr)
	{
		outHit = NavigationRayHit();
		outHit.Point = start;
		return true;
	}

	return mGraph->RayCast(start, end, outHit, options);
}

TShared<NavigationScene> NavigationScene::Create()
{
	return B3DMakeShared<NavigationScene>();
}
