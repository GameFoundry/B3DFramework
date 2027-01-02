//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "Testing/B3DTestSuite.h"

namespace b3d
{
	class NavigationTestSuite : public TestSuite
	{
	public:
		NavigationTestSuite();

	private:
		/** Verifies which settings are valid, and that every setting changes the hash. */
		void TestSettings();
		/** Verifies which tile and chunk contains a position, including negative positions and the edges of tiles. */
		void TestGridCoordinates();
		/** Verifies agents can walk on flat ground up to its edge, on both planes and boxes, and nowhere else. */
		void TestFlatGround();
		/** Verifies agents can walk only on slopes below their limit. */
		void TestSlopeLimit();
		/** Verifies agents can walk only over steps below their limit. */
		void TestStepLimit();
		/** Verifies agents can walk only below ceilings that are high enough. */
		void TestHeadroom();
		/** Verifies agents can walk on all floors of a building, but only between those that are connected. */
		void TestStackedFloors();
		/** Verifies agents can walk in all rooms of a building that has more rooms in a tile than there are cells along its side. */
		void TestStackedRooms();
		/** Verifies walls made out of boxes and planes can't be walked through. */
		void TestWalls();
		/** Verifies agents of different sizes are built from the same shapes. */
		void TestMultipleAgents();
		/** Verifies shapes of all types, and meshes that are scaled, mirrored, or have many triangles. */
		void TestShapeTypes();
		/** Verifies a chunk has the same data when built again, with shapes in another order, or together with other chunks. */
		void TestChunkIndependence();
		/** Verifies which changes affect the input hash of a tile. */
		void TestInputHash();
		/** Verifies agents can walk between tiles and chunks, also when the chunks are built separately, are far from the origin or have negative coordinates. */
		void TestChunkConnections();
		/** Verifies a tile that's too high logs an error and doesn't affect other tiles. */
		void TestTileHeightLimit();
		/** Verifies the settings and the chunks can be saved and loaded. */
		void TestSerialization();
		/** Verifies paths go around obstacles, and start and end at the closest place to walk. */
		void TestFindPath();
		/** Verifies the results when the end can't be reached, the search takes too long, or there is no place to walk. */
		void TestFindPathStatus();
		/** Verifies paths are searched for by another thread, and that the search can outlive the scene. */
		void TestFindPathAsync();
		/** Verifies only places within the search distance are found, and those on the closest floor first. */
		void TestFindNearestPoint();
		/** Verifies which obstacles are hit by a ray, and where. */
		void TestRayCast();
		/** Verifies which changes to the scene make a path invalid. */
		void TestPathValidity();
		/** Verifies chunks are added and removed in order, and that those which can't be added log an error. */
		void TestSceneChunks();
		/** Verifies only chunks that were built with the settings of the scene are added, and that changing the settings removes them. */
		void TestDifferentSettings();
		/** Verifies paths can be searched for while the settings and all chunks are replaced. */
		void TestDifferentSettingsDuringSearch();
		/** Verifies paths stay valid when more tiles are added than there is initially space for. */
		void TestSceneGrowth();
		/** Verifies queries can run on multiple threads while chunks are changing. */
		void TestConcurrentQueries();
		/** Verifies chunks are added in a reasonable time while another thread never stops searching. */
		void TestContinuousQueries();
		/** Verifies queries around positions that are 10 km from the origin. */
		void TestDistantScene();
	};
} // namespace b3d
