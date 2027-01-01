---
title: Navigation meshes
---

A navigation mesh describes where in a world the characters controlled by the game can walk. It is built from the same shapes that are used for physics.

Navigation is represented by two resources:
 - @b3d::NavigationMesh - Settings that all navigation of a world is built with, such as the sizes of the characters.
 - @b3d::NavigationChunk - Places where characters can walk in one square part of the world.

A world has one navigation mesh and as many chunks as are needed to cover it. As chunks are separate from each other, large worlds can be built, saved and loaded in parts.

Once they are built, add them to a scene to search for paths. See the [navigation queries](01_navigationScene.md) manual.

# Settings
Settings are provided through the @b3d::NavigationSettings structure. It must have at least one agent, which is a kind of character that navigation is built for. If characters have different sizes or abilities, add an agent for each kind. Each agent increases the build time and the size of the chunks.

~~~~~~~~~~~~~{.cpp}
NavigationAgentSettings human;
human.Radius = 0.35f; // Distance to keep from walls and ledges
human.Height = 1.8f; // Free space needed above the ground
human.StepHeight = 0.3f; // Largest step to walk up or down
human.SlopeLimit = Degree(45.0f); // Steepest slope to walk on

NavigationSettings settings;
settings.Agents.push_back(human);
~~~~~~~~~~~~~

# Grid
@b3d::NavigationSettings::Grid determines how the world is divided. All sizes are lengths of a side of a square:
 - **Chunk** (128 meters by default) - Part of the world that is saved and loaded as one resource.
 - **Tile** (16 meters by default) - Smallest part that navigation is built in. Each chunk is made out of 8x8 tiles.
 - **Cell** (0.2 meters by default) - Precision with which shapes are approximated during the build.

~~~~~~~~~~~~~{.cpp}
settings.Grid.CellSize = 0.2f;
settings.Grid.CellHeight = 0.1f;
settings.Grid.TileCellCount = 80; // 80 * 0.2 = 16 meters
settings.Grid.ChunkTileCount = 8; // 8 * 16 = 128 meters
~~~~~~~~~~~~~

The cell size has the largest effect on build time. The radius of agents is rounded up to a multiple of the cell size. With the default cells a radius of 0.35 meters becomes 0.4 meters, and agents can only walk through gaps that are wider than 0.8 meters. Use smaller cells if agents need to walk through narrower gaps.

Once all settings are set, create the navigation mesh. It keeps a copy of the settings, so later changes don't affect it.

~~~~~~~~~~~~~{.cpp}
HNavigationMesh navigationMesh = NavigationMesh::Create(settings);
~~~~~~~~~~~~~

# Building chunks
Call @b3d::NavigationMesh::BuildChunks to build one or multiple chunks. It accepts a list of @b3d::NavigationShape objects, each of which is a collider shape and its world transform.

~~~~~~~~~~~~~{.cpp}
Vector<NavigationShape> shapes;

// Flat ground, 100x100 meters
shapes.push_back(NavigationShape(BoxColliderShapeInformation(Vector3(50.0f, 0.5f, 50.0f)), Transform(Vector3(0.0f, -0.5f, 0.0f), Quaternion::kIdentity, Vector3::kOne)));

// A tree
shapes.push_back(NavigationShape(SphereColliderShapeInformation(1.0f), Transform(Vector3(10.0f, 0.0f, 10.0f), Quaternion::kIdentity, Vector3::kOne)));

// Find all chunks that contain a part of the ground
const NavigationGridCoordinates firstChunk = settings.Grid.GetChunkAtPosition(Vector3(-50.0f, 0.0f, -50.0f));
const NavigationGridCoordinates lastChunk = settings.Grid.GetChunkAtPosition(Vector3(50.0f, 0.0f, 50.0f));

Vector<NavigationGridCoordinates> coordinates;
for(i32 z = firstChunk.Z; z <= lastChunk.Z; z++)
{
	for(i32 x = firstChunk.X; x <= lastChunk.X; x++)
		coordinates.push_back(NavigationGridCoordinates(x, z));
}

Vector<HNavigationChunk> chunks = navigationMesh->BuildChunks(shapes, coordinates);
~~~~~~~~~~~~~

Characters can only walk in chunks that were built. In this example the ground lies in four chunks, so building only the chunk with the tree would leave most of the ground without navigation.

The returned list has one chunk for each requested position, in the same order. It is empty if the settings aren't valid. If a single tile can't be built, it is left without a place to walk. Both cases are reported in the log.

Floors above each other, such as those of a building, can be walked on separately. There can be at most 63 of them in one place. Higher ones are left out, and an error is logged.

You must provide all shapes that are in the chunks, as well as those around them that are closer than @b3d::NavigationSettings::GetBorderSize. Shapes that are further away don't affect the result.

Meshes used by the shapes must be loaded before the call. Shapes with a mesh that isn't loaded are ignored, without a message.

A chunk doesn't depend on other chunks, only on the shapes. This means that you can build chunks separately and they will fit together, and that after something in the world changes you only need to build the chunks close to it.

The call blocks until all chunks are built, while the work is done by the worker threads. If you don't want to wait, call it from a scheduler task.

# Saving and loading
Both the navigation mesh and its chunks are saved and loaded like any other resource. Save chunks into separate packages, so that they can be loaded one by one, and so that multiple people can work on different parts of the same world.

~~~~~~~~~~~~~{.cpp}
GetResources().SaveAsSinglePackage(navigationMesh, "D:/MyGame/Assets/", "WorldNavigation");

for(const HNavigationChunk& chunk : chunks)
{
	const NavigationGridCoordinates& coordinates = chunk->GetCoordinates();
	GetResources().SaveAsSinglePackage(chunk, "D:/MyGame/Assets/", StringUtility::Format("WorldNavigation_{0}_{1}", coordinates.X, coordinates.Z));
}
~~~~~~~~~~~~~

Load them using the path of the package, followed by the name of the resource in it.

~~~~~~~~~~~~~{.cpp}
HNavigationMesh loadedMesh = GetResources().Load<NavigationMesh>("D:/MyGame/Assets/WorldNavigation.b3d/WorldNavigation");
HNavigationChunk loadedChunk = GetResources().Load<NavigationChunk>("D:/MyGame/Assets/WorldNavigation_0_0.b3d/WorldNavigation_0_0");
~~~~~~~~~~~~~

Chunks can only be used together with the navigation mesh that has the settings they were built with. If you change the settings, build all chunks again.
