---
title: Bounding Volume Hierarchy
---

@b3d::TBoundingVolumeHierarchy is a tree of bounding boxes for 3D space. Use it to quickly find elements in a specific area, such as triangles of a mesh. All elements are provided when the tree is created, and can't change afterwards. If you need to add or remove elements use a [spatial tree](spatialTree) instead.

The tree starts with a single node that has a box around all elements. If a node has too many elements it is split into two child nodes, each with a smaller box around its part of the elements. When a box is outside of the area you are searching, everything below it can be skipped.

# Creating a hierarchy

Before creating a tree, define an options class that specifies tree behavior:

~~~~~~~~~~~~~{.cpp}
struct Triangle
{
	Triangle(const Vector3& a, const Vector3& b, const Vector3& c)
		: A(a), B(b), C(c)
	{ }

	Vector3 A, B, C;
};

struct TriangleTreeOptions
{
	enum
	{
		MaximumElementsPerNode = 16
	};

	using SplitType = BoundingVolumeMedianSplit;

	static AABox GetBounds(const Triangle& triangle, void* context)
	{
		AABox bounds(triangle.A, triangle.A);
		bounds.Merge(triangle.B);
		bounds.Merge(triangle.C);

		return bounds;
	}
};
~~~~~~~~~~~~~

The options class must provide:

- **MaximumElementsPerNode** - Nodes with more elements than this are split into two child nodes. Larger values use less memory and make the tree quicker to create, but searches check more elements that aren't in the searched area.

- **SplitType** - Decides which elements go to which child node when a node is split. See below.

- **GetBounds(element, context)** - Returns bounds for an element. They can be infinite, but the minimum must not be larger than the maximum. *Context* is an optional pointer you provide when creating the tree. It's useful if elements are just indices into another array. The method is also called while searching, so *context* must remain valid for as long as you search the tree.

Then create the tree from an array of elements:

~~~~~~~~~~~~~{.cpp}
Vector<Triangle> triangles = ...;

TBoundingVolumeHierarchy<Triangle, TriangleTreeOptions> tree(triangles);
~~~~~~~~~~~~~

The tree keeps its own copy of the elements.

## Choosing how to split nodes

- @b3d::BoundingVolumeMedianSplit gives a similar number of elements to each child node. It is the quickest to create and a good default.

- @b3d::BoundingVolumeSurfaceAreaSplit looks for a split that makes searches visit fewer elements. The tree takes about twice as long to create. Use it for a tree that is searched many times, in particular if some elements are much larger than others.

You can also provide your own type. It needs:

- **SplitElementType** - What the elements are represented by while they are being split. Either @b3d::BoundingVolumeElement, which has the bounds of an element, or @b3d::BoundingVolumeElementCenter, which only has their center. The latter is smaller, which makes the tree quicker to create.

- **Split(elements, maximumElementsPerNode)** - A method that orders the elements of a node so that those of the first child node come first, and returns their number. Each child node must receive at least one element. The method is only called for nodes with more than *maximumElementsPerNode* elements.

This one splits elements by their height:

~~~~~~~~~~~~~{.cpp}
struct HeightSplit
{
	using SplitElementType = BoundingVolumeElementCenter;

	static u32 Split(TArrayView<BoundingVolumeElementCenter> elements, u32 maximumElementsPerNode)
	{
		const u32 middle = (u32)elements.Size() / 2;
		std::nth_element(elements.Begin(), elements.Begin() + middle, elements.End(), [](const BoundingVolumeElementCenter& lhs, const BoundingVolumeElementCenter& rhs)
		{
			return lhs.Center.Y < rhs.Center.Y;
		});

		return middle;
	}
};
~~~~~~~~~~~~~

# Searching

## Querying by area intersection

Use @b3d::TBoundingVolumeHierarchy::AreaIntersectIterator to find elements whose bounds intersect a box:

~~~~~~~~~~~~~{.cpp}
const AABox searchBounds(Vector3(-5.0f, -5.0f, -5.0f), Vector3(5.0f, 5.0f, 5.0f));

TBoundingVolumeHierarchy<Triangle, TriangleTreeOptions>::AreaIntersectIterator iterator(tree, searchBounds);
while(iterator.MoveNext())
{
	const Triangle& triangle = iterator.GetElement();
	ProcessTriangle(triangle);
}
~~~~~~~~~~~~~

## Custom searches

Use @b3d::TBoundingVolumeHierarchy::NodeIterator for any other kind of search. It starts with the root node. Call @b3d::TBoundingVolumeHierarchy::NodeIterator::PushChildren on nodes whose children you want to visit as well. This example finds triangles that may intersect a sphere. It only checks the bounds of nodes, so if you need an exact result check each triangle as well:

~~~~~~~~~~~~~{.cpp}
const Sphere sphere(Vector3(0.0f, 0.0f, 0.0f), 10.0f);

TBoundingVolumeHierarchy<Triangle, TriangleTreeOptions>::NodeIterator nodeIterator(tree);
while(nodeIterator.MoveNext())
{
	// Skip the node together with everything below it
	if(!nodeIterator.GetCurrent().GetBounds().Intersects(sphere))
		continue;

	// Only nodes without child nodes have elements
	for(const Triangle& triangle : nodeIterator.GetElements())
		ProcessTriangle(triangle);

	nodeIterator.PushChildren();
}
~~~~~~~~~~~~~

## Iterating all elements

Use @b3d::TBoundingVolumeHierarchy::GetElements to access all elements in the tree:

~~~~~~~~~~~~~{.cpp}
for(const Triangle& triangle : tree.GetElements())
	ProcessTriangle(triangle);
~~~~~~~~~~~~~
