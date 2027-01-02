//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "Testing/B3DTestSuite.h"

namespace b3d
{
	class SceneObjectTransformTestSuite : public TestSuite
	{
	public:
		SceneObjectTransformTestSuite();

	private:
		// Phase 1: ECS Fragment Tests
		void TestLocalTransformFragment();
		void TestWorldTransformFragment();
		void TestParentChildFragments();
		void TestHierarchyDepthFragment();
		void TestTransformDirtyTag();
		void TestMobilityTags();
		void TestMobilityAffectsTransformDirty();

		// Mobility Tests
		/** Verifies no method moves a static object in a playing scene, and that this is only reported once. */
		void TestStaticMovementBlocked();
		/** Verifies static children stay in place when their parent moves, and follow it once they are movable. */
		void TestStaticChildStaysBehind();
		/** Verifies static objects can be placed until the first scene update after they are created. */
		void TestPlacementAfterCreation();
		/** Verifies static objects can be moved while a scene is stopped, and until its first update after it starts. */
		void TestMovementWhileStopped();
		/** Verifies static objects stay in place when their parent changes. */
		void TestStaticParentChange();
		/** Verifies tools can move static objects in a playing scene. */
		void TestAllowStaticMovement();

		// Phase 2: TransformSystem Tests
		void TestTransformSystemRootOnly();
		void TestTransformSystemHierarchy();
		void TestTransformSystemDirtyPropagation();
		void TestTransformSystemPartialDirty();
		void TestTransformSystemMultipleUpdates();

		// Phase 3: Serialization & Cloning Tests
		void TestSceneObjectSerialization();
		void TestSceneObjectClone();
		void TestSceneObjectCloneTransformIndependence();
		/** Persistent objects keep working when the root of the scene is replaced with one from another game object collection. */
		void TestPersistentObjectRootChange();
	};
} // namespace b3d
