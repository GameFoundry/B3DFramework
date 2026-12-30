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
		/** Verifies a cloned collider keeps its navigation setting. */
		void TestAffectsNavigationClone();
	};
} // namespace b3d
