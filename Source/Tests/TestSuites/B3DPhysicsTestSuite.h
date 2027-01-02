//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "Testing/B3DTestSuite.h"

namespace b3d
{
	class PhysicsTestSuite : public TestSuite
	{
	public:
		PhysicsTestSuite();

	private:
		/** Verifies a collider shape reports the type and information it was last set to. */
		void TestColliderShapeInformation();
		/** Verifies a shape can still be used after its collider is destroyed. */
		void TestColliderShapeLifetime();
		/** Verifies triangles of all shapes, except planes, match the physics shape when moved, rotated, scaled and mirrored. */
		void TestColliderTriangles();
		/** Verifies planes are limited to the provided bounds, and face the normal of the plane. */
		void TestColliderTrianglesPlane();
		/** Verifies triangles of a mesh with 16-bit indices and multiple vertex elements. */
		void TestColliderTrianglesMeshData();
		/** Verifies which colliders are static, in both a playing and a stopped scene. */
		void TestStaticObstacle();
		/** Verifies a rigidbody only has an effect while its scene object is movable, and that using it otherwise is safe. */
		void TestRigidbodyMobility();
		/** Verifies colliders are only attached to the rigidbody of a parent while they can follow it. */
		void TestColliderMobility();
		/** Verifies a character controller only moves while its scene object is movable. */
		void TestCharacterControllerMobility();
		/** Verifies changes made while a scene is stopped apply to physics once it starts. */
		void TestPhysicsChangesWhileStopped();
		/** Verifies bounds of all shapes contain their triangles closely when moved, rotated, scaled and mirrored. */
		void TestColliderShapeBounds();
		/** Verifies the hash of a collider shape depends on its type and size. */
		void TestColliderShapeHash();
		/** Verifies the bounds and the content hash of a physics mesh, also after it is saved and loaded. */
		void TestPhysicsMesh();
		/** Verifies the ECS fragments of an object with multiple colliders, when they are added, moved, changed and removed, in both a playing and a stopped scene. */
		void TestColliderFragments();
		/** Verifies the ECS fragments move along with an object that moves to another scene. */
		void TestColliderFragmentsSceneChange();
		/** Verifies bounds of a mesh collider with and without a mesh. */
		void TestColliderFragmentsMesh();
		/** Triggers aren't attached to the rigidbody, but must follow the object while physics moves it. */
		void TestTriggerFollowsRigidbody();
		/** Verifies which changes report that navigation is out of date, and that static objects never do. */
		void TestNavigationDirty();
		/** Verifies navigation is reported as out of date when a collider is no longer controlled by a rigidbody, and that its bounds are then up to date. */
		void TestNavigationDirtyRigidbody();
		/** Verifies a cloned collider keeps its navigation setting. */
		void TestAffectsNavigationClone();
	};
} // namespace b3d
