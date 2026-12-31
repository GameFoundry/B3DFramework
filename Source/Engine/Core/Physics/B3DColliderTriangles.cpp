//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Physics/B3DColliderTriangles.h"
#include "GpuBackend/B3DVertexDescription.h"
#include "Math/B3DAABox.h"
#include "Math/B3DMath.h"
#include "Math/B3DTransform.h"
#include "Mesh/B3DMeshData.h"
#include "Physics/B3DPhysicsMesh.h"

using namespace b3d;

/** Largest distance between a round shape and the triangles that approximate it, in meters. Exceeded only by shapes that reach the segment limit. */
static constexpr float kMaximumRoundShapeError = 0.03f;

/** Limits of the number of segments around a round shape. Must be multiples of four. */
static constexpr u32 kMinimumRoundShapeSegmentCount = 12;
static constexpr u32 kMaximumRoundShapeSegmentCount = 64;

void ColliderTriangles::AddShape(const ColliderShapeInformation& shape, const Transform& transform, const AABox& planeBounds)
{
	if(const auto* const box = std::get_if<BoxColliderShapeInformation>(&shape))
		AddBox(*box, transform);
	else if(const auto* const sphere = std::get_if<SphereColliderShapeInformation>(&shape))
		AddSphere(*sphere, transform);
	else if(const auto* const capsule = std::get_if<CapsuleColliderShapeInformation>(&shape))
		AddCapsule(*capsule, transform);
	else if(const auto* const mesh = std::get_if<MeshColliderShapeInformation>(&shape))
	{
		if(mesh->Mesh.IsValid())
			AddMesh(*mesh->Mesh->GetMeshData(), transform);
	}
	else
		AddPlane(std::get<PlaneColliderShapeInformation>(shape), transform, planeBounds);
}

void ColliderTriangles::AddPlane(const PlaneColliderShapeInformation& plane, const Transform& transform, const AABox& bounds)
{
	const Vector3 normal = transform.GetRotation().Rotate(Vector3::kUnitX);
	const Vector3& origin = transform.GetPosition();

	// The plane is a height field along the axis its normal is closest to, so the bounds can be cut in the other two axes exactly
	u32 heightAxis = 0;
	for(u32 axis = 1; axis < 3; axis++)
	{
		if(Math::Abs(normal[axis]) > Math::Abs(normal[heightAxis]))
			heightAxis = axis;
	}

	const u32 axisU = (heightAxis + 1) % 3;
	const u32 axisV = (heightAxis + 2) % 3;

	// Counterclockwise when seen from the positive side of the height axis
	TInlineArray<Vector3, 8> polygon;
	for(u32 cornerIndex = 0; cornerIndex < 4; cornerIndex++)
	{
		const bool isMaximumU = cornerIndex == 1 || cornerIndex == 2;
		const bool isMaximumV = cornerIndex >= 2;

		Vector3 corner = bounds.Minimum;
		if(isMaximumU)
			corner[axisU] = bounds.Maximum[axisU];

		if(isMaximumV)
			corner[axisV] = bounds.Maximum[axisV];

		const float offsetU = (corner[axisU] - origin[axisU]) * normal[axisU];
		const float offsetV = (corner[axisV] - origin[axisV]) * normal[axisV];
		corner[heightAxis] = origin[heightAxis] - (offsetU + offsetV) / normal[heightAxis];

		polygon.Add(corner);
	}

	// Cut the remaining axis, first at its minimum, then at its maximum
	for(const float side : { 1.0f, -1.0f })
	{
		const float limit = side > 0.0f ? bounds.Minimum[heightAxis] : bounds.Maximum[heightAxis];

		TInlineArray<Vector3, 8> clippedPolygon;
		for(u64 vertexIndex = 0; vertexIndex < polygon.Size(); vertexIndex++)
		{
			const Vector3& current = polygon[vertexIndex];
			const Vector3& next = polygon[(vertexIndex + 1) % polygon.Size()];
			const float currentDistance = (current[heightAxis] - limit) * side;
			const float nextDistance = (next[heightAxis] - limit) * side;

			if(currentDistance >= 0.0f)
				clippedPolygon.Add(current);

			const bool crossesLimit = (currentDistance > 0.0f && nextDistance < 0.0f) || (currentDistance < 0.0f && nextDistance > 0.0f);
			if(crossesLimit)
			{
				Vector3 intersection = current + (next - current) * (currentDistance / (currentDistance - nextDistance));
				intersection[heightAxis] = limit;
				clippedPolygon.Add(intersection);
			}
		}

		polygon = std::move(clippedPolygon);
	}

	if(polygon.Size() < 3)
		return;

	const u32 firstVertex = (u32)mVertices.size();
	mVertices.insert(mVertices.end(), polygon.begin(), polygon.end());

	const bool isFlipped = normal[heightAxis] > 0.0f;
	for(u32 vertexIndex = 2; vertexIndex < (u32)polygon.Size(); vertexIndex++)
	{
		const u32 previousVertex = firstVertex + vertexIndex - 1;
		const u32 currentVertex = firstVertex + vertexIndex;

		mIndices.push_back(firstVertex);
		mIndices.push_back(isFlipped ? currentVertex : previousVertex);
		mIndices.push_back(isFlipped ? previousVertex : currentVertex);
	}
}

void ColliderTriangles::AddBox(const BoxColliderShapeInformation& box, const Transform& transform)
{
	// Bits of a corner index tell on which side of the X, Y and Z axis the corner is
	static constexpr u32 kIndices[] = {
		0, 2, 4, 4, 2, 6, // -X
		1, 5, 3, 3, 5, 7, // +X
		0, 4, 1, 1, 4, 5, // -Y
		2, 3, 6, 6, 3, 7, // +Y
		0, 1, 2, 2, 1, 3, // -Z
		4, 6, 5, 5, 6, 7 // +Z
	};

	const Vector3 extents = box.GetScaled(transform.GetScale()).Extents;
	const Matrix4 matrix = Matrix4::TRS(transform.GetPosition(), transform.GetRotation(), extents);
	const u32 firstVertex = (u32)mVertices.size();

	for(u32 cornerIndex = 0; cornerIndex < 8; cornerIndex++)
	{
		const Vector3 corner((cornerIndex & 1) != 0 ? 1.0f : -1.0f, (cornerIndex & 2) != 0 ? 1.0f : -1.0f, (cornerIndex & 4) != 0 ? 1.0f : -1.0f);
		mVertices.push_back(matrix.MultiplyAffine(corner));
	}

	for(const u32 index : kIndices)
		mIndices.push_back(firstVertex + index);
}

void ColliderTriangles::AddSphere(const SphereColliderShapeInformation& sphere, const Transform& transform)
{
	AddRoundShape(sphere.GetScaled(transform.GetScale()).Radius, 0.0f, transform);
}

void ColliderTriangles::AddCapsule(const CapsuleColliderShapeInformation& capsule, const Transform& transform)
{
	const CapsuleColliderShapeInformation scaledCapsule = capsule.GetScaled(transform.GetScale());
	AddRoundShape(scaledCapsule.Radius, scaledCapsule.HalfHeight, transform);
}

void ColliderTriangles::AddMesh(const MeshData& meshData, const Transform& transform)
{
	const TShared<VertexDescription>& vertexDescription = meshData.GetVertexDescription();
	const VertexElement* const positionElement = vertexDescription->FindElement(VES_POSITION);
	if(!B3D_ENSURE(positionElement != nullptr && positionElement->GetType() == VET_FLOAT3))
		return;

	const u32 firstVertex = (u32)mVertices.size();
	const u32 vertexCount = meshData.GetVertexCount();
	const u32 vertexStride = vertexDescription->GetVertexStride(positionElement->GetStreamIndex());
	const u8* const positions = meshData.GetElementData(VES_POSITION, positionElement->GetSemanticIndex(), positionElement->GetStreamIndex());
	const Matrix4 matrix = transform.GetMatrix();

	mVertices.resize(firstVertex + vertexCount);
	for(u32 vertexIndex = 0; vertexIndex < vertexCount; vertexIndex++)
	{
		Vector3 position;
		memcpy(&position, positions + (u64)vertexIndex * vertexStride, sizeof(position));
		mVertices[firstVertex + vertexIndex] = matrix.MultiplyAffine(position);
	}

	// Mirroring turns the triangles inside out
	const Vector3& scale = transform.GetScale();
	const bool isMirrored = scale.X * scale.Y * scale.Z < 0.0f;
	const u32 secondCorner = isMirrored ? 2 : 1;
	const u32 thirdCorner = isMirrored ? 1 : 2;

	const auto fnAddIndices = [this, &meshData, firstVertex, secondCorner, thirdCorner](const auto* indices)
	{
		const u64 firstIndex = mIndices.size();
		const u32 indexCount = meshData.GetIndexCount() / 3 * 3;

		mIndices.resize(firstIndex + indexCount);
		for(u32 index = 0; index < indexCount; index += 3)
		{
			mIndices[firstIndex + index] = firstVertex + indices[index];
			mIndices[firstIndex + index + 1] = firstVertex + indices[index + secondCorner];
			mIndices[firstIndex + index + 2] = firstVertex + indices[index + thirdCorner];
		}
	};

	if(meshData.GetIndexType() == IT_32BIT)
		fnAddIndices(meshData.GetIndices32());
	else
		fnAddIndices(meshData.GetIndices16());
}

void ColliderTriangles::Clear()
{
	mVertices.clear();
	mIndices.clear();
}

void ColliderTriangles::Release(Vector<Vector3>& outVertices, Vector<u32>& outIndices)
{
	outVertices = std::move(mVertices);
	outIndices = std::move(mIndices);

	Clear();
}

void ColliderTriangles::AddRoundShape(float radius, float halfHeight, const Transform& transform)
{
	// The middle of a segment is at radius * cos(half of the segment's angle) from the center of its circle. The surface curves in
	// two directions, so the cosine applies twice.
	const auto fnGetError = [radius](u32 segmentCount)
	{
		const float cosine = Math::Cos(Math::kPi / (float)segmentCount);
		return radius * (1.0f - cosine * cosine);
	};

	u32 segmentCount = kMinimumRoundShapeSegmentCount;
	while(segmentCount < kMaximumRoundShapeSegmentCount && fnGetError(segmentCount) > kMaximumRoundShapeError)
		segmentCount += 4;

	const u32 ringCountPerHalf = segmentCount / 4;
	const bool isSphere = halfHeight == 0.0f;
	const u32 ringCount = isSphere ? ringCountPerHalf * 2 - 1 : ringCountPerHalf * 2;

	const Matrix4 matrix = Matrix4::TRS(transform.GetPosition(), transform.GetRotation(), Vector3::kOne);
	const u32 firstPole = (u32)mVertices.size();
	const u32 firstRing = firstPole + 1;
	const u32 lastPole = firstRing + ringCount * segmentCount;

	// Rings go from the +X pole to the -X pole. The two halves of a sphere share the middle ring.
	mVertices.push_back(matrix.MultiplyAffine(Vector3(halfHeight + radius, 0.0f, 0.0f)));
	for(u32 ringIndex = 0; ringIndex < ringCount; ringIndex++)
	{
		const bool isFirstHalf = ringIndex < ringCountPerHalf;
		const u32 stepsFromPole = isFirstHalf ? ringIndex + 1 : ringCount - ringIndex;
		const float side = isFirstHalf ? 1.0f : -1.0f;

		const float polarAngle = Math::kHalfPi * (float)stepsFromPole / (float)ringCountPerHalf;
		const float ringOffset = side * (halfHeight + radius * Math::Cos(polarAngle));
		const float ringRadius = radius * Math::Sin(polarAngle);

		for(u32 segmentIndex = 0; segmentIndex < segmentCount; segmentIndex++)
		{
			const float angle = Math::kTwoPi * (float)segmentIndex / (float)segmentCount;
			mVertices.push_back(matrix.MultiplyAffine(Vector3(ringOffset, ringRadius * Math::Cos(angle), ringRadius * Math::Sin(angle))));
		}
	}
	mVertices.push_back(matrix.MultiplyAffine(Vector3(-halfHeight - radius, 0.0f, 0.0f)));

	const u32 lastRing = lastPole - segmentCount;
	for(u32 segmentIndex = 0; segmentIndex < segmentCount; segmentIndex++)
	{
		const u32 nextSegmentIndex = (segmentIndex + 1) % segmentCount;

		for(const u32 index : { firstPole, firstRing + nextSegmentIndex, firstRing + segmentIndex })
			mIndices.push_back(index);

		for(u32 ringIndex = 0; ringIndex + 1 < ringCount; ringIndex++)
		{
			const u32 ring = firstRing + ringIndex * segmentCount;
			const u32 nextRing = ring + segmentCount;

			for(const u32 index : { ring + segmentIndex, ring + nextSegmentIndex, nextRing + segmentIndex, ring + nextSegmentIndex, nextRing + nextSegmentIndex, nextRing + segmentIndex })
				mIndices.push_back(index);
		}

		for(const u32 index : { lastPole, lastRing + segmentIndex, lastRing + nextSegmentIndex })
			mIndices.push_back(index);
	}
}
