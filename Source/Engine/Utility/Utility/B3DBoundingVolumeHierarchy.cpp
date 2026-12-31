//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Utility/B3DBoundingVolumeHierarchy.h"

using namespace b3d;

namespace
{
	/** Returns the center of an element, multiplied by two. */
	Vector3 GetDoubleCenter(const BoundingVolumeElement& element)
	{
		return element.Bounds.Minimum + element.Bounds.Maximum;
	}

	/** Returns the bounds of the values returned by GetDoubleCenter() for all elements. */
	AABox CalculateDoubleCenterBounds(TArrayView<const BoundingVolumeElement> elements)
	{
		AABox bounds(GetDoubleCenter(elements[0]), GetDoubleCenter(elements[0]));
		for(const BoundingVolumeElement& element : elements)
			bounds.Merge(GetDoubleCenter(element));

		return bounds;
	}
} // namespace

u32 BoundingVolumeMedianSplit::Split(TArrayView<BoundingVolumeElement> elements, u32 maximumElementsPerNode)
{
	const Vector3 size = CalculateDoubleCenterBounds(elements).GetSize();
	u32 longestAxis = size.X >= size.Y ? 0 : 1;
	if(size.Z > size[longestAxis])
		longestAxis = 2;

	// The first child node gets a multiple of the maximum, so that all leaf nodes but one are full
	const u32 leafNodeCount = Math::DivideAndRoundUp((u32)elements.Size(), maximumElementsPerNode);
	const u32 firstChildElementCount = Math::DivideAndRoundUp(leafNodeCount, 2u) * maximumElementsPerNode;

	std::nth_element(elements.Begin(), elements.Begin() + firstChildElementCount, elements.End(), [longestAxis](const BoundingVolumeElement& lhs, const BoundingVolumeElement& rhs)
	{
		return lhs.Bounds.Minimum[longestAxis] + lhs.Bounds.Maximum[longestAxis] < rhs.Bounds.Minimum[longestAxis] + rhs.Bounds.Maximum[longestAxis];
	});

	return firstChildElementCount;
}

u32 BoundingVolumeSurfaceAreaSplit::Split(TArrayView<BoundingVolumeElement> elements, u32 maximumElementsPerNode)
{
	// Elements are sorted into bins along each axis, and only splits between bins are considered
	constexpr u32 kBinCount = 16;

	/** Elements whose center is in the same part of an axis. */
	struct Bin
	{
		Bin() = default;

		/** Adds elements to the bin. */
		void Add(const AABox& bounds, u32 elementCount)
		{
			if(elementCount == 0)
				return;

			if(ElementCount > 0)
				Bounds.Merge(bounds);
			else
				Bounds = bounds;

			ElementCount += elementCount;
		}

		/** Returns an estimate of the time spent in a node with these elements by an average search. */
		float CalculateCost(u32 maximumElementsPerNode) const
		{
			// The chance that a search visits the node depends on its surface area
			const Vector3 size = Bounds.GetSize();
			const float halfSurfaceArea = size.X * size.Y + size.Y * size.Z + size.Z * size.X;

			return halfSurfaceArea * (float)Math::DivideAndRoundUp(ElementCount, maximumElementsPerNode);
		}

		AABox Bounds;
		u32 ElementCount = 0;
	};

	const AABox centerBounds = CalculateDoubleCenterBounds(elements);
	const Vector3 centerBoundsSize = centerBounds.GetSize();
	const auto fnGetBinIndex = [&centerBounds, &centerBoundsSize](const BoundingVolumeElement& element, u32 axis)
	{
		const float center = element.Bounds.Minimum[axis] + element.Bounds.Maximum[axis];
		return Math::Min((u32)((center - centerBounds.Minimum[axis]) / centerBoundsSize[axis] * (float)kBinCount), kBinCount - 1);
	};

	float lowestCost = std::numeric_limits<float>::max();
	u32 splitAxis = 0;
	u32 splitBinIndex = 0; // First bin of the second child node
	for(u32 axis = 0; axis < 3; axis++)
	{
		if(centerBoundsSize[axis] <= 0.0f)
			continue;

		Bin bins[kBinCount];
		for(const BoundingVolumeElement& element : elements)
			bins[fnGetBinIndex(element, axis)].Add(element.Bounds, 1);

		float secondChildCosts[kBinCount];
		Bin secondChild;
		for(u32 binIndex = kBinCount - 1; binIndex > 0; binIndex--)
		{
			secondChild.Add(bins[binIndex].Bounds, bins[binIndex].ElementCount);
			secondChildCosts[binIndex] = secondChild.CalculateCost(maximumElementsPerNode);
		}

		Bin firstChild;
		for(u32 binIndex = 1; binIndex < kBinCount; binIndex++)
		{
			firstChild.Add(bins[binIndex - 1].Bounds, bins[binIndex - 1].ElementCount);

			const float cost = firstChild.CalculateCost(maximumElementsPerNode) + secondChildCosts[binIndex];
			if(cost < lowestCost)
			{
				lowestCost = cost;
				splitAxis = axis;
				splitBinIndex = binIndex;
			}
		}
	}

	// If the cost is zero then nodes have no surface area, and it can't tell which split is better
	if(splitBinIndex > 0 && lowestCost > 0.0f)
	{
		const BoundingVolumeElement* const secondChildStart = std::partition(elements.Begin(), elements.End(), [&fnGetBinIndex, splitAxis, splitBinIndex](const BoundingVolumeElement& element)
		{
			return fnGetBinIndex(element, splitAxis) < splitBinIndex;
		});

		const u32 firstChildElementCount = (u32)(secondChildStart - elements.Begin());
		if(firstChildElementCount > 0 && firstChildElementCount < (u32)elements.Size())
			return firstChildElementCount;
	}

	// No split between bins is useful, such as when the centers of all elements are the same
	return BoundingVolumeMedianSplit::Split(elements, maximumElementsPerNode);
}
