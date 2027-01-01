---
title: Navigation queries
---

Navigation queries find out where characters can walk in a scene, for example to find a path between two positions. All queries are performed through the @b3d::NavigationScene interface.

Each scene has its own navigation. Retrieve it by calling @b3d::SceneInstance::GetNavigationScene.

# Adding chunks
A scene starts without any navigation. Provide the navigation mesh with @b3d::NavigationScene::SetNavigationMesh, and then the chunks to walk in with @b3d::NavigationScene::AddChunksAsync. See the [navigation meshes](00_navigationMesh.md) manual on how to create them.

~~~~~~~~~~~~~{.cpp}
const TShared<NavigationScene>& navigationScene = GetSceneManager().GetMainScene()->GetNavigationScene();

navigationScene->SetNavigationMesh(navigationMesh);
TAsyncOp<void> operation = navigationScene->AddChunksAsync(chunks);
~~~~~~~~~~~~~

Chunks are added by a worker thread. Queries can be used at any time, but they only find places in chunks that were already added. Call **BlockUntilComplete** on the returned operation if you need all of them. The scene copies what it needs, so chunks can be unloaded once the operation completes.

If the world changes, build the affected chunks again and add them. They replace the previous chunks at the same position, and only tiles that are different are updated. Use @b3d::NavigationScene::RemoveChunksAsync to remove chunks that are no longer needed.

# Finding a path
Call @b3d::NavigationScene::FindPath to find the shortest path between two positions. It returns true if the path leads to the end.

~~~~~~~~~~~~~{.cpp}
NavigationPath path;
if(navigationScene->FindPath(start, end, path))
{
	for(const NavigationPathPoint& point : path.Points)
		B3D_LOG(Info, LogGeneric, "Walk to {0}", point.Position);
}
~~~~~~~~~~~~~

The character can walk in a straight line from one point of the path to the next. If the end can't be reached, the path leads as close to it as possible. @b3d::NavigationPath::Status tells what was found:
 - **Complete** - The path leads to the end.
 - **Partial** - There is no way to the end.
 - **SearchLimitReached** - The search stopped before it found the end. There might be a way to it.
 - **NotFound** - There is no place to walk close to the start or the end, so the path is empty.

If you search for paths often, keep the @b3d::NavigationPath object and provide it to the next call to **FindPath**, instead of creating a new one each time. The new path replaces the old one, but uses the memory that was already allocated for it.

A long search takes time, in particular if the end can't be reached. Use @b3d::NavigationScene::FindPathAsync to do it on a worker thread instead.

~~~~~~~~~~~~~{.cpp}
TAsyncOp<NavigationPath> operation = navigationScene->FindPathAsync(start, end);

// In one of the next frames
if(operation.HasCompleted())
{
	NavigationPath path = operation.GetReturnValue();
}
~~~~~~~~~~~~~

## Checking if a path still works
The ground can change while a character is walking. Call @b3d::NavigationScene::IsPathValid to find out if this affects its path, and search for a new one if it returns false. The check is fast, so it can be done every frame.

~~~~~~~~~~~~~{.cpp}
if(!navigationScene->IsPathValid(path))
	navigationScene->FindPath(currentPosition, end, path);
~~~~~~~~~~~~~

# Other queries
Call @b3d::NavigationScene::FindNearestPoint to find the closest position on which a character can stand, for example to place it in the world.

~~~~~~~~~~~~~{.cpp}
Vector3 spawnPoint;
if(navigationScene->FindNearestPoint(position, spawnPoint))
	characterSceneObject->SetWorldPosition(spawnPoint);
~~~~~~~~~~~~~

Call @b3d::NavigationScene::RayCast to check if a character can walk to a position in a straight line. It returns true if something is in the way. It is much faster than finding a path, so try it first if the position is close.

~~~~~~~~~~~~~{.cpp}
NavigationRayHit hit;
if(navigationScene->RayCast(start, end, hit))
	B3D_LOG(Info, LogGeneric, "Blocked after {0} meters, at {1}", hit.Distance, hit.Point);
~~~~~~~~~~~~~

> This isn't the same as a ray cast into the physics scene. The line follows the ground, up and down slopes and steps, and also stops at ledges.

# Query options
All queries accept a @b3d::NavigationQueryOptions structure.

~~~~~~~~~~~~~{.cpp}
NavigationQueryOptions options;
options.AgentIndex = 1; // Second agent in the settings of the navigation mesh
options.SearchRadius = 0.5f; // Provided positions can be this far from the closest place to walk, horizontally...
options.SearchHeight = 1.0f; // ...and vertically

navigationScene->FindNearestPoint(position, spawnPoint, options);
~~~~~~~~~~~~~

When searching for a path use @b3d::NavigationPathOptions instead, which has the same options and a limit for the search.

~~~~~~~~~~~~~{.cpp}
NavigationPathOptions pathOptions;
pathOptions.AgentIndex = 1;
pathOptions.MaximumNodeCount = 16384; // Search a larger part of the world

navigationScene->FindPath(start, end, path, pathOptions);
~~~~~~~~~~~~~

@b3d::NavigationPathOptions::MaximumNodeCount limits how long a search can take. The default is usually enough for paths of up to a hundred meters, or less if there are many obstacles. Raise it if searches for longer paths return **SearchLimitReached**, and prefer @b3d::NavigationScene::FindPathAsync for them.

# Threads
All queries can be called from any thread, also while chunks are being added or removed. The only exception is @b3d::NavigationScene::SetNavigationMesh, during which the navigation scene can't be used by other threads.
