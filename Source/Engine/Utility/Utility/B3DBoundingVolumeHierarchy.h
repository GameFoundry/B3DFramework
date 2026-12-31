//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DUtilityPrerequisites.h"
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

	/**
	 * Splits elements along the longest axis, so that both child nodes need a similar number of nodes below them. Quick to construct, and all
	 * nodes without children end up at a similar depth and nearly full. A good default, in particular for elements of a similar size.
	 */
	struct BoundingVolumeMedianSplit
	{
		/**
		 * Splits the elements of a node between its two child nodes.
		 *
		 * @param	elements				Elements to split. They are reordered, so that those of the first child node come first.
		 * @param	maximumElementsPerNode	Number of elements that fit in a node without child nodes. There are always more elements than this.
		 * @return							Number of elements in the first child node. Each child node receives at least one.
		 */
		static B3D_EXPORT u32 Split(TArrayView<BoundingVolumeElement> elements, u32 maximumElementsPerNode);
	};

	/**
	 * Splits elements where the surface area of the child nodes is small compared to the number of elements in them. This reduces the
	 * number of nodes that a search needs to visit, in particular when the size of elements varies a lot. Slower to construct than with
	 * BoundingVolumeMedianSplit.
	 */
	struct BoundingVolumeSurfaceAreaSplit
	{
		/** @copydoc BoundingVolumeMedianSplit::Split */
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
	 *										 other type with the same Split() method.
	 *						It must also provide the following method:
	 *							- "static AABox GetBounds(const ElementType&, void*)"
	 *								- Returns the bounds for the provided element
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
			NodeIterator(const TBoundingVolumeHierarchy& tree);

			/**
			 * Returns the current node. MoveNext() must be called at least once and it must return true prior to attempting to access this
			 * data.
			 */
			const Node& GetCurrent() const { return mTree->mNodes[mCurrentNodeIndex]; }

			/** Returns the elements of the current node. Empty if the node has child nodes. */
			TArrayView<const ElementType> GetElements() const;

			/**
			 * Moves to the next node. Iterator starts at a position before the first node, therefore this method must be called at least
			 * once before attempting to access the current node. If the method returns false it means the iterator end has been reached
			 * and attempting to access data will result in an error.
			 */
			bool MoveNext();

			/** Inserts child nodes of the current node to be iterated over, if it has any. */
			void PushChildren();

		private:
			const TBoundingVolumeHierarchy* mTree;
			u32 mCurrentNodeIndex = 0;
			TInlineArray<u32, kMaximumDepth + 1> mNodeStack; /**< Indices into TBoundingVolumeHierarchy::mNodes. */
		};

		/** Iterator that iterates over all elements whose bounds intersect the specified AABox. */
		class AreaIntersectIterator
		{
		public:
			/** Constructs an iterator that iterates over all elements in the specified tree that intersect the specified bounds. */
			AreaIntersectIterator(const TBoundingVolumeHierarchy& tree, const AABox& bounds);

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
			bool MoveNext();

		private:
			NodeIterator mNodeIterator;
			AABox mBounds;
			void* mContext;
			const ElementType* mCurrentElement = nullptr;
			const ElementType* mNextElement = nullptr;
			const ElementType* mEndElement = nullptr; /**< End of the elements in the current node. */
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
		/** Adds a node with the provided elements, followed by its child nodes. Reorders the elements. */
		void AddNode(TArrayView<BoundingVolumeElement> elements, u32 firstElementIndex, u32 depth);

		Vector<Node> mNodes; /**< Each node is followed by all nodes below its first child, and then those below its second child. */
		Vector<ElementType> mElements; /**< Elements of each leaf node are next to each other. */
		void* mContext = nullptr;
	};

	template <typename ElementType, typename Options>
	TBoundingVolumeHierarchy<ElementType, Options>::NodeIterator::NodeIterator(const TBoundingVolumeHierarchy& tree)
		: mTree(&tree)
	{
		if(!tree.mNodes.empty())
			mNodeStack.Add(0);
	}

	template <typename ElementType, typename Options>
	TArrayView<const ElementType> TBoundingVolumeHierarchy<ElementType, Options>::NodeIterator::GetElements() const
	{
		const Node& node = GetCurrent();
		if(!node.IsLeaf())
			return TArrayView<const ElementType>();

		return TArrayView<const ElementType>(mTree->mElements.data() + node.mFirstIndex, node.mElementCount);
	}

	template <typename ElementType, typename Options>
	bool TBoundingVolumeHierarchy<ElementType, Options>::NodeIterator::MoveNext()
	{
		if(mNodeStack.Empty())
			return false;

		mCurrentNodeIndex = mNodeStack.Back();
		mNodeStack.Erase(mNodeStack.End() - 1);

		return true;
	}

	template <typename ElementType, typename Options>
	void TBoundingVolumeHierarchy<ElementType, Options>::NodeIterator::PushChildren()
	{
		const Node& node = GetCurrent();
		if(node.IsLeaf())
			return;

		// The node that's added last is visited first
		mNodeStack.Add(node.mFirstIndex);
		mNodeStack.Add(mCurrentNodeIndex + 1);
	}

	template <typename ElementType, typename Options>
	TBoundingVolumeHierarchy<ElementType, Options>::AreaIntersectIterator::AreaIntersectIterator(const TBoundingVolumeHierarchy& tree, const AABox& bounds)
		: mNodeIterator(tree), mBounds(bounds), mContext(tree.mContext)
	{ }

	template <typename ElementType, typename Options>
	bool TBoundingVolumeHierarchy<ElementType, Options>::AreaIntersectIterator::MoveNext()
	{
		while(true)
		{
			// First check elements of the current node (if any)
			while(mNextElement != mEndElement)
			{
				mCurrentElement = mNextElement++;
				if(Options::GetBounds(*mCurrentElement, mContext).Intersects(mBounds))
					return true;
			}

			// No more elements in this node, move to the next one
			if(!mNodeIterator.MoveNext())
				return false; // No more nodes to check

			if(!mNodeIterator.GetCurrent().GetBounds().Intersects(mBounds))
				continue;

			const TArrayView<const ElementType> elements = mNodeIterator.GetElements();
			mNextElement = elements.Begin();
			mEndElement = elements.End();

			mNodeIterator.PushChildren();
		}
	}

	template <typename ElementType, typename Options>
	TBoundingVolumeHierarchy<ElementType, Options>::TBoundingVolumeHierarchy(TArrayView<const ElementType> elements, void* context)
		: mContext(context)
	{
		if(elements.IsEmpty())
			return;

		B3D_ENSURE(elements.Size() <= std::numeric_limits<u32>::max());

		// Not using the frame allocator, as there can be millions of elements and it holds on to its memory
		Vector<BoundingVolumeElement> elementsToAssign;
		elementsToAssign.reserve(elements.Size());
		for(u32 elementIndex = 0; elementIndex < (u32)elements.Size(); elementIndex++)
			elementsToAssign.emplace_back(Options::GetBounds(elements[elementIndex], context), elementIndex);

		mNodes.reserve(Math::DivideAndRoundUp(elements.Size(), (u64)Options::MaximumElementsPerNode) * 2 - 1);
		AddNode(elementsToAssign, 0, 0);

		mElements.reserve(elements.Size());
		for(const BoundingVolumeElement& element : elementsToAssign)
			mElements.push_back(elements[element.ElementIndex]);
	}

	template <typename ElementType, typename Options>
	void TBoundingVolumeHierarchy<ElementType, Options>::AddNode(TArrayView<BoundingVolumeElement> elements, u32 firstElementIndex, u32 depth)
	{
		const u32 nodeIndex = (u32)mNodes.size();
		mNodes.emplace_back();

		const u32 elementCount = (u32)elements.Size();
		if(elementCount > (u32)Options::MaximumElementsPerNode)
		{
			u32 firstChildElementCount = 0;
			if(depth < kMaximumUnbalancedDepth)
				firstChildElementCount = Options::SplitType::Split(elements, Options::MaximumElementsPerNode);
			else
				firstChildElementCount = BoundingVolumeMedianSplit::Split(elements, Options::MaximumElementsPerNode);

			B3D_ASSERT(firstChildElementCount > 0 && firstChildElementCount < elementCount);
			AddNode(TArrayView<BoundingVolumeElement>(elements.Data(), firstChildElementCount), firstElementIndex, depth + 1);

			const u32 secondChildNodeIndex = (u32)mNodes.size();
			AddNode(TArrayView<BoundingVolumeElement>(elements.Data() + firstChildElementCount, elementCount - firstChildElementCount), firstElementIndex + firstChildElementCount, depth + 1);

			AABox bounds = mNodes[nodeIndex + 1].mBounds;
			bounds.Merge(mNodes[secondChildNodeIndex].mBounds);
			mNodes[nodeIndex] = Node(bounds, secondChildNodeIndex, 0);
		}
		else
		{
			AABox bounds = elements[0].Bounds;
			for(const BoundingVolumeElement& element : elements)
				bounds.Merge(element.Bounds);

			mNodes[nodeIndex] = Node(bounds, firstElementIndex, elementCount);
		}
	}

	/** @} */
} // namespace b3d
