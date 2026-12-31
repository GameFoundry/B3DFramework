//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Math/B3DTransform.h"
#include "Physics/B3DColliderShape.h"

namespace b3d
{
	/** @addtogroup Navigation
	 *  @{
	 */

	/** Collider shape that navigation is built from. Agents walk on top of it, or around it. */
	struct NavigationShape
	{
		NavigationShape() = default;
		NavigationShape(const ColliderShapeInformation& shape, const Transform& worldTransform)
			: Shape(shape), WorldTransform(worldTransform)
		{ }

		/**
		 * Returns a hash of the shape and its transform. Differences of the transform that are too small to matter for navigation are
		 * ignored. It can be saved, but for the same shape it can in rare cases differ between platforms. It doesn't include the mesh
		 * of a mesh shape, see PhysicsMesh::GetContentHash().
		 */
		B3D_EXPORT u64 GenerateHash() const;

		ColliderShapeInformation Shape; /**< Type and size of the shape. */
		Transform WorldTransform; /**< World transform of the shape. See ColliderShape::GetWorldTransform(). */
	};

	/** @} */
} // namespace b3d
