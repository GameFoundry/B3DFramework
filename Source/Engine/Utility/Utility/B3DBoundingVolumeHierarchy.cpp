//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Utility/B3DBoundingVolumeHierarchy.h"
#include "Math/B3DSIMD.h"

using namespace b3d;

namespace
{
	/** Bounds that are quick to extend. The W components are undefined. */
	struct SIMDBounds
	{
		/** Constructs empty bounds. */
		SIMDBounds()
			: Minimum(simd::make_float(std::numeric_limits<float>::max())), Maximum(simd::make_float(-std::numeric_limits<float>::max()))
		{ }

		/** Extends the bounds so that they contain the provided bounds. */
		void Merge(const simd::float32x4& minimum, const simd::float32x4& maximum)
		{
			// On x86 this order ignores NaN, as the second operand is returned if either is NaN
			Minimum = simd::min(minimum, Minimum);
			Maximum = simd::max(maximum, Maximum);
		}

		/** Returns the difference between maximum and minimum. */
		Vector3 GetSize() const
		{
			SIMDPP_ALIGN(16) float size[4];
			simd::store(size, simd::sub(Maximum, Minimum));

			return Vector3(size[0], size[1], size[2]);
		}

		simd::float32x4 Minimum;
		simd::float32x4 Maximum;
	};

	/** Returns the center of an element. The W component is undefined. */
	inline simd::float32x4 GetCenter(const BoundingVolumeElement& element)
	{
		// The value after the maximum is ElementIndex, so this doesn't read past the end of the element
		const simd::float32x4 minimum = simd::LoadUnaligned(&element.Bounds.Minimum.X);
		const simd::float32x4 maximum = simd::LoadUnaligned(&element.Bounds.Maximum.X);
		const simd::float32x4 half = simd::make_float(0.5f);

		return simd::mul(simd::add(minimum, maximum), half);
	}

	/** @copydoc GetCenter(const BoundingVolumeElement&) */
	inline simd::float32x4 GetCenter(const BoundingVolumeElementCenter& element) { return simd::LoadUnaligned(&element.Center.X); }

	/** Returns the center of an element along an axis. */
	inline float GetCenter(const BoundingVolumeElement& element, u32 axis) { return (element.Bounds.Minimum[axis] + element.Bounds.Maximum[axis]) * 0.5f; }

	/** @copydoc GetCenter(const BoundingVolumeElement&, u32) */
	inline float GetCenter(const BoundingVolumeElementCenter& element, u32 axis) { return element.Center[axis]; }

	/** Returns the bounds of the centers of all elements. */
	template<class ElementType>
	SIMDBounds CalculateCenterBounds(TArrayView<const ElementType> elements)
	{
		SIMDBounds bounds;
		for(const ElementType& element : elements)
		{
			const simd::float32x4 center = GetCenter(element);
			bounds.Merge(center, center);
		}

		return bounds;
	}

	/** Moves elements for which @p fnIsFirst returns true to the start, and returns their number. */
	template<class ElementType, class PredicateType>
	u32 PartitionElements(TArrayView<ElementType> elements, const PredicateType& fnIsFirst)
	{
		// Always swaps, as the CPU can't predict which elements need it. For small elements this is a lot faster than std::partition().
		ElementType* const data = elements.Data();
		const u32 elementCount = (u32)elements.Size();
		u32 firstElementCount = 0;
		for(u32 elementIndex = 0; elementIndex < elementCount; elementIndex++)
		{
			const u32 isFirst = fnIsFirst(data[elementIndex]) ? 1 : 0;
			std::swap(data[elementIndex], data[firstElementCount]);
			firstElementCount += isFirst;
		}

		return firstElementCount;
	}

	/** @copydoc BoundingVolumeMedianSplit::Split */
	template<class ElementType>
	u32 SplitAtMedian(TArrayView<ElementType> elements, u32 maximumElementsPerNode)
	{
		const Vector3 size = CalculateCenterBounds<ElementType>(elements).GetSize();
		u32 axis = size.X >= size.Y ? 0 : 1;
		if(size.Z > size[axis])
			axis = 2;

		// The first child node gets a multiple of the maximum, so that all leaf nodes but one are full
		const u32 leafNodeCount = Math::DivideAndRoundUp((u32)elements.Size(), maximumElementsPerNode);
		const u32 firstChildElementCount = Math::DivideAndRoundUp(leafNodeCount, 2u) * maximumElementsPerNode;

		// Same as calling std::nth_element() on all elements, but a lot faster. Each pass splits the elements at the center of one of them, and
		// continues with the part that contains the boundary between the child nodes.
		constexpr u32 kMinimumElementCount = 128;
		constexpr u32 kMaximumPassCount = 32; // Only reached if the samples are misleading in most passes
		constexpr u32 kSampleCount = 32;
		constexpr u32 kSampleOffset = 3;

		u32 boundaryIndex = firstChildElementCount;
		for(u32 passIndex = 0; passIndex < kMaximumPassCount && elements.Size() > kMinimumElementCount; passIndex++)
		{
			const u32 elementCount = (u32)elements.Size();

			float samples[kSampleCount];
			for(u32 sampleIndex = 0; sampleIndex < kSampleCount; sampleIndex++)
				samples[sampleIndex] = GetCenter(elements[sampleIndex * (elementCount / kSampleCount)], axis);

			// Samples only estimate where the boundary is. Splitting a bit closer to the middle makes it likely to be in the smaller part.
			u32 splitSampleIndex = (u32)((u64)boundaryIndex * kSampleCount / elementCount);
			if(boundaryIndex < elementCount / 2)
				splitSampleIndex += kSampleOffset;
			else
				splitSampleIndex -= kSampleOffset;

			std::nth_element(samples, samples + splitSampleIndex, samples + kSampleCount);
			const float splitCenter = samples[splitSampleIndex];

			u32 firstElementCount = PartitionElements(elements, [splitCenter, axis](const ElementType& element) { return GetCenter(element, axis) < splitCenter; });
			if(firstElementCount == 0)
			{
				// No center is smaller, so split off those that are the same
				firstElementCount = PartitionElements(elements, [splitCenter, axis](const ElementType& element) { return GetCenter(element, axis) <= splitCenter; });
				if(boundaryIndex < firstElementCount)
					return firstChildElementCount;
			}

			if(boundaryIndex < firstElementCount)
				elements = TArrayView<ElementType>(elements.Data(), firstElementCount);
			else
			{
				elements = TArrayView<ElementType>(elements.Data() + firstElementCount, elementCount - firstElementCount);
				boundaryIndex -= firstElementCount;
			}
		}

		std::nth_element(elements.Begin(), elements.Begin() + boundaryIndex, elements.End(), [axis](const ElementType& lhs, const ElementType& rhs)
		{
			return GetCenter(lhs, axis) < GetCenter(rhs, axis);
		});

		return firstChildElementCount;
	}
} // namespace

u32 BoundingVolumeMedianSplit::Split(TArrayView<BoundingVolumeElementCenter> elements, u32 maximumElementsPerNode)
{
	return SplitAtMedian(elements, maximumElementsPerNode);
}

u32 BoundingVolumeMedianSplit::Split(TArrayView<BoundingVolumeElement> elements, u32 maximumElementsPerNode)
{
	return SplitAtMedian(elements, maximumElementsPerNode);
}

u32 BoundingVolumeSurfaceAreaSplit::Split(TArrayView<BoundingVolumeElement> elements, u32 maximumElementsPerNode)
{
	// Elements are sorted into bins along each axis, and only splits between bins are considered
	constexpr u32 kBinCount = 16;

	const SIMDBounds centerBounds = CalculateCenterBounds<BoundingVolumeElement>(elements);
	const Vector3 centerBoundsSize = centerBounds.GetSize();

	Vector3 binsPerUnit = Vector3::kZero;
	for(u32 axis = 0; axis < 3; axis++)
	{
		if(centerBoundsSize[axis] > 0.0f)
			binsPerUnit[axis] = (float)kBinCount / centerBoundsSize[axis];
	}

	const simd::float32x4 simdBinsPerUnit = simd::make_float(binsPerUnit.X, binsPerUnit.Y, binsPerUnit.Z, 0.0f);
	const simd::float32x4 minimumBinIndex = simd::make_float(0.0f);
	const simd::float32x4 maximumBinIndex = simd::make_float((float)(kBinCount - 1));

	SIMDBounds binBounds[3][kBinCount];
	u32 binElementCounts[3][kBinCount] = {};
	for(const BoundingVolumeElement& element : elements)
	{
		// The last center is at the end of the last bin, and must not be placed after it
		const simd::float32x4 binPosition = simd::mul(simd::sub(GetCenter(element), centerBounds.Minimum), simdBinsPerUnit);
		const simd::float32x4 clampedBinPosition = simd::min(simd::max(binPosition, minimumBinIndex), maximumBinIndex);

		SIMDPP_ALIGN(16) i32 binIndices[4];
		simd::store(binIndices, simd::to_int32(clampedBinPosition));

		const simd::float32x4 minimum = simd::LoadUnaligned(&element.Bounds.Minimum.X);
		const simd::float32x4 maximum = simd::LoadUnaligned(&element.Bounds.Maximum.X);
		for(u32 axis = 0; axis < 3; axis++)
		{
			binBounds[axis][binIndices[axis]].Merge(minimum, maximum);
			binElementCounts[axis][binIndices[axis]]++;
		}
	}

	// Estimates the time spent in a node by an average search. The chance that a search visits the node depends on its surface area.
	const auto fnCalculateCost = [maximumElementsPerNode](const SIMDBounds& bounds, u32 elementCount)
	{
		const Vector3 size = bounds.GetSize();
		const float halfSurfaceArea = size.X * size.Y + size.Y * size.Z + size.Z * size.X;

		return halfSurfaceArea * (float)Math::DivideAndRoundUp(elementCount, maximumElementsPerNode);
	};

	float lowestCost = std::numeric_limits<float>::max();
	u32 splitAxis = 0;
	u32 splitBinIndex = 0; // First bin of the second child node
	for(u32 axis = 0; axis < 3; axis++)
	{
		if(centerBoundsSize[axis] <= 0.0f)
			continue;

		float secondChildCosts[kBinCount];
		SIMDBounds secondChildBounds;
		u32 secondChildElementCount = 0;
		for(u32 binIndex = kBinCount - 1; binIndex > 0; binIndex--)
		{
			secondChildBounds.Merge(binBounds[axis][binIndex].Minimum, binBounds[axis][binIndex].Maximum);
			secondChildElementCount += binElementCounts[axis][binIndex];
			secondChildCosts[binIndex] = fnCalculateCost(secondChildBounds, secondChildElementCount);
		}

		SIMDBounds firstChildBounds;
		u32 firstChildElementCount = 0;
		for(u32 binIndex = 1; binIndex < kBinCount; binIndex++)
		{
			firstChildBounds.Merge(binBounds[axis][binIndex - 1].Minimum, binBounds[axis][binIndex - 1].Maximum);
			firstChildElementCount += binElementCounts[axis][binIndex - 1];

			const float cost = fnCalculateCost(firstChildBounds, firstChildElementCount) + secondChildCosts[binIndex];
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
		SIMDPP_ALIGN(16) float centerMinimum[4];
		simd::store(centerMinimum, centerBounds.Minimum);

		const float axisMinimum = centerMinimum[splitAxis];
		const float axisBinsPerUnit = binsPerUnit[splitAxis];
		const float splitPosition = (float)splitBinIndex;
		const BoundingVolumeElement* const secondChildStart = std::partition(elements.Begin(), elements.End(), [splitAxis, axisMinimum, axisBinsPerUnit, splitPosition](const BoundingVolumeElement& element)
		{
			return (GetCenter(element, splitAxis) - axisMinimum) * axisBinsPerUnit < splitPosition;
		});

		const u32 firstChildElementCount = (u32)(secondChildStart - elements.Begin());
		if(firstChildElementCount > 0 && firstChildElementCount < (u32)elements.Size())
			return firstChildElementCount;
	}

	// No split between bins is useful, such as when the centers of all elements are the same
	return BoundingVolumeMedianSplit::Split(elements, maximumElementsPerNode);
}
