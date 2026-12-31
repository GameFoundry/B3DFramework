//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Physics/B3DColliderShape.h"

namespace b3d
{
	/** @addtogroup Physics
	 *  @{
	 */

	/**
	 * List of world space triangles that make up the surface of one or multiple collider shapes. Triangles face away from the
	 * solid side of a shape, using clockwise winding.
	 *
	 * @note	Not thread safe, but separate objects can be used on separate threads.
	 */
	class ColliderTriangles
	{
	public:
		ColliderTriangles() = default;

		/**
		 * Adds triangles of a shape of any type. Nothing is added for a mesh shape whose mesh isn't set or isn't loaded.
		 *
		 * @param	shape			Shape to add.
		 * @param	transform		World transform of the shape. See ColliderShape::GetWorldTransform().
		 * @param	planeBounds		World space bounds that limit plane shapes, as they are infinite. Other shapes are always
		 *							added whole. Must be finite.
		 */
		B3D_EXPORT void AddShape(const ColliderShapeInformation& shape, const Transform& transform, const AABox& planeBounds);

		/** Adds the part of a plane that's within the provided finite, world space bounds. The plane faces the X axis of the transform. */
		B3D_EXPORT void AddPlane(const PlaneColliderShapeInformation& plane, const Transform& transform, const AABox& bounds);

		/** Adds triangles of a box. */
		B3D_EXPORT void AddBox(const BoxColliderShapeInformation& box, const Transform& transform);

		/** Adds triangles that approximate a sphere. */
		B3D_EXPORT void AddSphere(const SphereColliderShapeInformation& sphere, const Transform& transform);

		/** Adds triangles that approximate a capsule. The capsule lies along the X axis of the transform. */
		B3D_EXPORT void AddCapsule(const CapsuleColliderShapeInformation& capsule, const Transform& transform);

		/**
		 * Adds triangles of a mesh. Prefer this to AddShape() when multiple shapes use the same mesh, so that
		 * PhysicsMesh::GetMeshData() needs to be called only once. The mesh data must have vertex positions of type VET_FLOAT3,
		 * and indices that form a triangle list.
		 */
		B3D_EXPORT void AddMesh(const MeshData& meshData, const Transform& transform);

		/** Removes all triangles, but keeps the memory for the triangles added next. */
		B3D_EXPORT void Clear();

		/** Moves all triangles out of the list, which leaves it empty. See GetVertices() and GetIndices() for their format. */
		B3D_EXPORT void Release(Vector<Vector3>& outVertices, Vector<u32>& outIndices);

		/** Returns world space positions of all vertices. */
		const Vector<Vector3>& GetVertices() const { return mVertices; }

		/** Returns indices into GetVertices(), three for each triangle. */
		const Vector<u32>& GetIndices() const { return mIndices; }

	private:
		/** Adds triangles of a capsule or, if @p halfHeight is zero, a sphere. Both sizes are in world space. */
		void AddRoundShape(float radius, float halfHeight, const Transform& transform);

		Vector<Vector3> mVertices;
		Vector<u32> mIndices;
	};

	/** @} */
} // namespace b3d
