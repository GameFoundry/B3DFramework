//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DUtilityPrerequisites.h"
#include "Debug/B3DDebug.h"
#include "Math/B3DAABox.h"
#include "Math/B3DMath.h"

namespace b3d
{
	/** @addtogroup DataStructures
	 *  @{
	 */

	/** Element that's being assigned to the nodes of a bounding volume hierarchy. */
	struct BoundingVolumeElement
	{
		BoundingVolumeElement(const AABox& bounds, u32 elementIndex)
			: Bounds(bounds), ElementIndex(elementIndex)
		{ }

		AABox Bounds;
		u32 ElementIndex; /**< Index into the array the hierarchy is constructed from. */
	};

	/** Same as BoundingVolumeElement, but with only the center of the bounds. Smaller, and therefore quicker to reorder. */
	struct BoundingVolumeElementCenter
	{
		BoundingVolumeElementCenter(const AABox& bounds, u32 elementIndex)
			: Center(bounds.GetCenter()), ElementIndex(elementIndex)
		{ }

		Vector3 Center;
		u32 ElementIndex; /**< Index into the array the hierarchy is constructed from. */
	};

	/**
	 * Splits elements along the longest axis, so that both child nodes need a similar number of nodes below them. Quick to construct, and all
	 * nodes without children end up at a similar depth and nearly full. A good default, in particular for elements of a similar size.
	 */
	struct BoundingVolumeMedianSplit
	{
		using SplitElementType = BoundingVolumeElementCenter;

		/**
		 * Splits the elements of a node between its two child nodes.
		 *
		 * @param	elements				Elements to split. They are reordered, so that those of the first child node come first.
		 * @param	maximumElementsPerNode	Number of elements that fit in a node without child nodes. There are always more elements than this.
		 * @return							Number of elements in the first child node. Each child node receives at least one.
		 */
		static B3D_EXPORT u32 Split(TArrayView<BoundingVolumeElementCenter> elements, u32 maximumElementsPerNode);

		/** @copydoc BoundingVolumeMedianSplit::Split(TArrayView<BoundingVolumeElementCenter>, u32) */
		static B3D_EXPORT u32 Split(TArrayView<BoundingVolumeElement> elements, u32 maximumElementsPerNode);
	};

	/**
	 * Splits elements where the surface area of the child nodes is small compared to the number of elements in them. This reduces the
	 * number of nodes that a search needs to visit, in particular when the size of elements varies a lot. Slower to construct than with
	 * BoundingVolumeMedianSplit.
	 */
	struct BoundingVolumeSurfaceAreaSplit
	{
		using SplitElementType = BoundingVolumeElement;

		/** @copydoc BoundingVolumeMedianSplit::Split(TArrayView<BoundingVolumeElementCenter>, u32) */
		static B3D_EXPORT u32 Split(TArrayView<BoundingVolumeElement> elements, u32 maximumElementsPerNode);
	};

	/**
	 * Binary tree of bounding boxes, for quickly finding elements in a part of 3D space. All elements are provided when the tree is
	 * constructed, and can't change afterwards. Use TSpatialTree if elements need to be added or removed.
	 *
	 * @tparam	ElementType	Type of elements to be stored in the tree. Elements are copied into the tree.
	 * @tparam	Options		Class that controls various options of the tree. It must provide the following enum:
	 *							- MaximumElementsPerNode: Nodes with more elements than this are split into two child nodes.
	 *						It must also provide the following type:
	 *							- SplitType: Decides how to split nodes. BoundingVolumeMedianSplit, BoundingVolumeSurfaceAreaSplit, or any
	 *										 other type with a Split() method, and with a SplitElementType that is either
	 *										 BoundingVolumeElement or BoundingVolumeElementCenter.
	 *						It must also provide the following method:
	 *							- "static AABox GetBounds(const ElementType&, void*)"
	 *								- Returns the bounds for the provided element. They can be infinite, but the minimum must not be larger
	 *								  than the maximum.
	 */
	template <typename ElementType, typename Options>
	class TBoundingVolumeHierarchy
	{
		/** Nodes at this depth and below are always split in half, which limits the depth of the tree no matter how SplitType splits nodes. */
		static constexpr u32 kMaximumUnbalancedDepth = 32;

		/** Largest depth of a node. Splitting in half needs at most one level for each bit of the element count. */
		static constexpr u32 kMaximumDepth = kMaximumUnbalancedDepth + 32;

	public:
		/** Represents a single tree node. It has either two child nodes, or elements. */
		class Node
		{
		public:
			Node() = default;
			Node(const AABox& bounds, u32 firstIndex, u32 elementCount)
				: mBounds(bounds), mFirstIndex(firstIndex), mElementCount(elementCount)
			{ }

			/** Returns bounds of all elements in the node and its children. */
			const AABox& GetBounds() const { return mBounds; }

			/** Checks if the node has elements instead of child nodes. */
			bool IsLeaf() const { return mElementCount > 0; }

		private:
			friend class TBoundingVolumeHierarchy;

			AABox mBounds;
			u32 mFirstIndex = 0; /**< Index of the first element for leaf nodes, or of the second child node for others. The first child node directly follows its parent. */
			u32 mElementCount = 0; /**< Zero for nodes that aren't a leaf. */
		};

		/**
		 * Iterator that iterates over tree nodes. By default only the root node will be iterated over and it is up to the user to add
		 * child nodes using PushChildren().
		 */
		class NodeIterator
		{
		public:
			/** Initializes the iterator, starting with the root tree node. */
			NodeIterator(const TBoundingVolumeHierarchy& tree)
				: mTree(&tree)
			{
				if(!tree.mNodes.empty())
					mNodeStack[mNodeStackSize++] = 0;
			}

			/**
			 * Returns the current node. MoveNext() must be called at least once and it must return true prior to attempting to access this
			 * data.
			 */
			const Node& GetCurrent() const { return mTree->mNodes[mCurrentNodeIndex]; }

			/** Returns the elements of the current node. Empty if the node has child nodes. */
			TArrayView<const ElementType> GetElements() const
			{
				const Node& node = GetCurrent();
				if(!node.IsLeaf())
					return TArrayView<const ElementType>();

				return TArrayView<const ElementType>(mTree->mElements.data() + node.mFirstIndex, node.mElementCount);
			}

			/**
			 * Moves to the next node. Iterator starts at a position before the first node, therefore this method must be called at least
			 * once before attempting to access the current node. If the method returns false it means the iterator end has been reached
			 * and attempting to access data will result in an error.
			 */
			bool MoveNext()
			{
				if(mNodeStackSize == 0)
					return false;

				mCurrentNodeIndex = mNodeStack[--mNodeStackSize];

				return true;
			}

			/** Inserts child nodes of the current node to be iterated over, if it has any. Must not be called more than once for the same node. */
			void PushChildren()
			{
				const Node& node = GetCurrent();
				if(node.IsLeaf())
					return;

				B3D_ASSERT(mNodeStackSize + 2 <= B3DSize(mNodeStack));

				// The node that's added last is visited first
				mNodeStack[mNodeStackSize++] = node.mFirstIndex;
				mNodeStack[mNodeStackSize++] = mCurrentNodeIndex + 1;
			}

		private:
			const TBoundingVolumeHierarchy* mTree;
			u32 mCurrentNodeIndex = 0;
			u32 mNodeStackSize = 0;
			u32 mNodeStack[kMaximumDepth + 1]; /**< Indices into TBoundingVolumeHierarchy::mNodes. */
		};

		/** Iterator that iterates over all elements whose bounds intersect the specified AABox. */
		class AreaIntersectIterator
		{
		public:
			/** Constructs an iterator that iterates over all elements in the specified tree that intersect the specified bounds. */
			AreaIntersectIterator(const TBoundingVolumeHierarchy& tree, const AABox& bounds)
				: mNodeIterator(tree), mBounds(bounds), mContext(tree.mContext)
			{ }

			/**
			 * Returns the contents of the current element. MoveNext() must be called at least once and it must return true prior to
			 * attempting to access this data.
			 */
			const ElementType& GetElement() const { return *mCurrentElement; }

			/**
			 * Moves to the next intersecting element. Iterator starts at a position before the first element, therefore this method must
			 * be called at least once before attempting to access the current element data. If the method returns false it means iterator
			 * end has been reached and attempting to access data will result in an error.
			 */
			bool MoveNext()
			{
				while(true)
				{
					// First check elements of the current node (if any)
					while(mNextElement != mEndElement)
					{
						mCurrentElement = mNextElement++;
						if(mIsNodeContained || Options::GetBounds(*mCurrentElement, mContext).Intersects(mBounds))
							return true;
					}

					// No more elements in this node, move to the next one
					if(!mNodeIterator.MoveNext())
						return false; // No more nodes to check

					const Node& node = mNodeIterator.GetCurrent();
					if(!node.GetBounds().Intersects(mBounds))
						continue;

					if(node.IsLeaf())
					{
						const TArrayView<const ElementType> elements = mNodeIterator.GetElements();
						mNextElement = elements.Begin();
						mEndElement = elements.End();
						mIsNodeContained = mBounds.Contains(node.GetBounds());
					}
					else
						mNodeIterator.PushChildren();
				}
			}

		private:
			NodeIterator mNodeIterator;
			AABox mBounds;
			void* mContext;
			const ElementType* mCurrentElement = nullptr;
			const ElementType* mNextElement = nullptr;
			const ElementType* mEndElement = nullptr; /**< End of the elements in the current node. */
			bool mIsNodeContained = false; /**< True if all elements in the current node are in the bounds, and don't need to be checked. */
		};

		/** Constructs an empty tree. */
		TBoundingVolumeHierarchy() = default;

		/**
		 * Constructs a tree with the specified elements.
		 *
		 * @param	elements	Elements to copy into the tree.
		 * @param	context		Optional user context that will be passed along to GetBounds() method on the provided Options class. Must remain
		 *						valid while AreaIntersectIterator is used.
		 */
		explicit TBoundingVolumeHierarchy(TArrayView<const ElementType> elements, void* context = nullptr);

		/** Returns all elements in the tree. Their order can differ from the order they were provided in. */
		const Vector<ElementType>& GetElements() const { return mElements; }

	private:
		using SplitElementType = typename Options::SplitType::SplitElementType;

		/**
		 * Adds a node with the elements that @p splitElements refers to, followed by its child nodes. Reorders @p splitElements.
		 *
		 * @param	elements		All elements the tree is constructed from.
		 * @param	splitElements	Elements in the node and its child nodes.
		 * @param	depth			Number of nodes above the node.
		 */
		void AddNode(TArrayView<const ElementType> elements, TArrayView<SplitElementType> splitElements, u32 depth);

		Vector<Node> mNodes; /**< Each node is followed by all nodes below its first child, and then those below its second child. */
		Vector<ElementType> mElements; /**< Elements of each leaf node are next to each other. */
		void* mContext = nullptr;
	};

	template <typename ElementType, typename Options>
	TBoundingVolumeHierarchy<ElementType, Options>::TBoundingVolumeHierarchy(TArrayView<const ElementType> elements, void* context)
		: mContext(context)
	{
		if(elements.IsEmpty())
			return;

		B3D_ENSURE(elements.Size() <= std::numeric_limits<u32>::max());

		// Infinite bounds don't have a center or a surface area, so elements are split as if everything ended here
		constexpr Vector3 kMaximumSplitCoordinate(1e15f);
		const auto fnLimit = [kMaximumSplitCoordinate](const Vector3& point) { return Vector3::Min(Vector3::Max(point, -kMaximumSplitCoordinate), kMaximumSplitCoordinate); };

		// Not using the frame allocator, as there can be millions of elements and it holds on to its memory
		Vector<SplitElementType> splitElements;
		splitElements.reserve(elements.Size());
		for(u32 elementIndex = 0; elementIndex < (u32)elements.Size(); elementIndex++)
		{
			const AABox bounds = Options::GetBounds(elements[elementIndex], context);
			B3D_ASSERT(bounds.Minimum.X <= bounds.Maximum.X && bounds.Minimum.Y <= bounds.Maximum.Y && bounds.Minimum.Z <= bounds.Maximum.Z);

			splitElements.emplace_back(AABox(fnLimit(bounds.Minimum), fnLimit(bounds.Maximum)), elementIndex);
		}

		mNodes.reserve(Math::DivideAndRoundUp(elements.Size(), (u64)Options::MaximumElementsPerNode) * 2 - 1);
		mElements.reserve(elements.Size());
		AddNode(elements, splitElements, 0);
	}

	template <typename ElementType, typename Options>
	void TBoundingVolumeHierarchy<ElementType, Options>::AddNode(TArrayView<const ElementType> elements, TArrayView<SplitElementType> splitElements, u32 depth)
	{
		const u32 nodeIndex = (u32)mNodes.size();
		mNodes.emplace_back();

		const u32 elementCount = (u32)splitElements.Size();
		if(elementCount > (u32)Options::MaximumElementsPerNode)
		{
			u32 firstChildElementCount = 0;
			if(depth < kMaximumUnbalancedDepth)
				firstChildElementCount = Options::SplitType::Split(splitElements, Options::MaximumElementsPerNode);
			else
				firstChildElementCount = BoundingVolumeMedianSplit::Split(splitElements, Options::MaximumElementsPerNode);

			B3D_ASSERT(firstChildElementCount > 0 && firstChildElementCount < elementCount);
			AddNode(elements, TArrayView<SplitElementType>(splitElements.Data(), firstChildElementCount), depth + 1);

			const u32 secondChildNodeIndex = (u32)mNodes.size();
			AddNode(elements, TArrayView<SplitElementType>(splitElements.Data() + firstChildElementCount, elementCount - firstChildElementCount), depth + 1);

			AABox bounds = mNodes[nodeIndex + 1].mBounds;
			bounds.Merge(mNodes[secondChildNodeIndex].mBounds);
			mNodes[nodeIndex] = Node(bounds, secondChildNodeIndex, 0);
		}
		else
		{
			const u32 firstElementIndex = (u32)mElements.size();
			for(const SplitElementType& splitElement : splitElements)
				mElements.push_back(elements[splitElement.ElementIndex]);

			AABox bounds = Options::GetBounds(mElements[firstElementIndex], mContext);
			for(u32 elementIndex = 1; elementIndex < elementCount; elementIndex++)
				bounds.Merge(Options::GetBounds(mElements[firstElementIndex + elementIndex], mContext));

			mNodes[nodeIndex] = Node(bounds, firstElementIndex, elementCount);
		}
	}

	/** @} */
} // namespace b3d
