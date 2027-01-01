//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Math/B3DVector3.h"

namespace b3d
{
	/** @addtogroup Navigation
	 *  @{
	 */

	/** Options shared by all navigation queries. */
	struct B3D_SCRIPT_EXPORT(DocumentationGroup(Navigation), ExportAsStruct(true)) NavigationQueryOptions
	{
		NavigationQueryOptions() = default;

		/** Index of the agent to search for, in NavigationSettings::Agents. */
		u32 AgentIndex = 0;

		/** Positions provided to a query don't have to be exactly on the ground. This is the largest horizontal distance to the closest place where the agent can walk, in meters. */
		float SearchRadius = 1.0f;

		/** Same as SearchRadius, but for the vertical distance, both up and down. Use less than the height of a floor to never find the floor above or below. */
		float SearchHeight = 2.0f;
	};

	/** Options for finding a path. */
	struct B3D_SCRIPT_EXPORT(DocumentationGroup(Navigation), ExportAsStruct(true)) NavigationPathOptions : NavigationQueryOptions
	{
		NavigationPathOptions() = default;

		/** Limits how much of the world is searched. Raise it for long paths, or lower it to spend less time and memory when there is no path. Clamped to a range of 64 to 65535. */
		u32 MaximumNodeCount = 2048;
	};

	/** Result of a search for a path. */
	enum class B3D_SCRIPT_EXPORT(DocumentationGroup(Navigation)) NavigationPathStatus
	{
		/** There is no place to walk close to the start or the end. The path is empty. */
		NotFound,
		/** The path leads to the end. */
		Complete,
		/** The end can't be reached. The path leads to the closest place that can be. */
		Partial,
		/** The search reached NavigationPathOptions::MaximumNodeCount, so it isn't known if the end can be reached. The path leads to the closest place that was found. */
		SearchLimitReached
	};

	/** Point on a navigation path. */
	struct B3D_SCRIPT_EXPORT(DocumentationGroup(Navigation), ExportAsStruct(true)) NavigationPathPoint
	{
		NavigationPathPoint() = default;
		NavigationPathPoint(const Vector3& position)
			: Position(position)
		{ }

		Vector3 Position = Vector3::kZero; /**< World space position on the ground. */
	};

	/** Path between two positions, on which an agent can walk. */
	struct B3D_SCRIPT_EXPORT(DocumentationGroup(Navigation), ExportAsStruct(true)) NavigationPath
	{
		NavigationPath() = default;

		/** Determines if the path leads to the end. */
		NavigationPathStatus Status = NavigationPathStatus::NotFound;

		/**
		 * Points to walk through, including the first and the last one. The agent can walk in a straight line from one to the next. The ground between them can be higher or lower than
		 * the line, such as when walking over a hill.
		 */
		Vector<NavigationPathPoint> Points;

		/** Identifies the parts of the ground the path goes over. Used by NavigationScene::IsPathValid(). */
		Vector<u64> Polygons;

		/** Identifies the scene and the agent the path was found for. Used by NavigationScene::IsPathValid(). */
		u64 GroundId = 0;
	};

	/** Hit information from a navigation ray cast. */
	struct B3D_SCRIPT_EXPORT(DocumentationGroup(Navigation), ExportAsStruct(true)) NavigationRayHit
	{
		NavigationRayHit() = default;

		Vector3 Point = Vector3::kZero; /**< Last position on the ground before the hit, in world space. */
		Vector3 Normal = Vector3::kZero; /**< Horizontal direction that points away from the edge that was hit. Zero if there is no place to walk close to the start. */
		float Distance = 0.0f; /**< Distance to the hit, from the place on the ground that is closest to the start. Zero if there is none. */
	};

	/** @} */
} // namespace b3d
