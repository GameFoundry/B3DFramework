//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Physics/B3DColliderShape.h"
#include "B3DPhysics.h"
#include "Components/B3DCollider.h"
#include "Math/B3DMath.h"
#include "Scene/B3DSceneObject.h"
#include "RTTI/B3DColliderShapeRTTI.h"

using namespace b3d;

/** Checks that a shape type is at the position in ColliderShapeInformation that ColliderShape::GetType() expects. */
template <class ShapeInformation, ColliderShapeType Type>
static constexpr bool kIsShapeInformationInOrder = std::is_same_v<std::variant_alternative_t<(size_t)Type, ColliderShapeInformation::Super>, ShapeInformation>;

static_assert(kIsShapeInformationInOrder<PlaneColliderShapeInformation, ColliderShapeType::Plane>);
static_assert(kIsShapeInformationInOrder<BoxColliderShapeInformation, ColliderShapeType::Box>);
static_assert(kIsShapeInformationInOrder<SphereColliderShapeInformation, ColliderShapeType::Sphere>);
static_assert(kIsShapeInformationInOrder<CapsuleColliderShapeInformation, ColliderShapeType::Capsule>);
static_assert(kIsShapeInformationInOrder<MeshColliderShapeInformation, ColliderShapeType::Mesh>);

BoxColliderShapeInformation BoxColliderShapeInformation::GetScaled(const Vector3& scale) const
{
	const Vector3 scaledExtents = Extents * scale;
	return BoxColliderShapeInformation(Vector3(Math::Abs(scaledExtents.X), Math::Abs(scaledExtents.Y), Math::Abs(scaledExtents.Z)));
}

SphereColliderShapeInformation SphereColliderShapeInformation::GetScaled(const Vector3& scale) const
{
	return SphereColliderShapeInformation(Math::Abs(Radius * scale.X));
}

CapsuleColliderShapeInformation CapsuleColliderShapeInformation::GetScaled(const Vector3& scale) const
{
	return CapsuleColliderShapeInformation(Math::Abs(Radius * scale.X), Math::Abs(HalfHeight * scale.Y));
}

ColliderShape::ColliderShape()
	:mIsTrigger(false), mContinuousCollisionDetectionEnabled(false)
{ }

PlaneColliderShapeInformation ColliderShape::GetPlaneShapeInformation() const
{
	if(std::holds_alternative<PlaneColliderShapeInformation>(mShapeInformation))
		return std::get<PlaneColliderShapeInformation>(mShapeInformation);

	return PlaneColliderShapeInformation();
}

BoxColliderShapeInformation ColliderShape::GetBoxShapeInformation() const
{
	if(std::holds_alternative<BoxColliderShapeInformation>(mShapeInformation))
		return std::get<BoxColliderShapeInformation>(mShapeInformation);

	return BoxColliderShapeInformation();
}

SphereColliderShapeInformation ColliderShape::GetSphereShapeInformation() const
{
	if(std::holds_alternative<SphereColliderShapeInformation>(mShapeInformation))
		return std::get<SphereColliderShapeInformation>(mShapeInformation);

	return SphereColliderShapeInformation();
}

CapsuleColliderShapeInformation ColliderShape::GetCapsuleShapeInformation() const
{
	if(std::holds_alternative<CapsuleColliderShapeInformation>(mShapeInformation))
		return std::get<CapsuleColliderShapeInformation>(mShapeInformation);

	return CapsuleColliderShapeInformation();
}

MeshColliderShapeInformation ColliderShape::GetMeshShapeInformation() const
{
	if(std::holds_alternative<MeshColliderShapeInformation>(mShapeInformation))
		return std::get<MeshColliderShapeInformation>(mShapeInformation);

	return MeshColliderShapeInformation();
}

Transform ColliderShape::GetWorldTransform() const
{
	Transform transform(mPosition, mRotation, mScale);
	if(mParentCollider != nullptr)
		transform.MakeWorld(mParentCollider->SceneObject()->GetTransform());

	return transform;
}

TShared<ColliderShape> ColliderShape::CreatePlane(const PlaneColliderShapeInformation& information)
{
	TShared<ColliderShape> shape = GetPhysics().CreateColliderShape();
	shape->SetShape(information);

	return shape;
}

TShared<ColliderShape> ColliderShape::CreateBox(const BoxColliderShapeInformation& information)
{
	TShared<ColliderShape> shape = GetPhysics().CreateColliderShape();
	shape->SetShape(information);

	return shape;
}

TShared<ColliderShape> ColliderShape::CreateSphere(const SphereColliderShapeInformation& information)
{
	TShared<ColliderShape> shape = GetPhysics().CreateColliderShape();
	shape->SetShape(information);

	return shape;
}

TShared<ColliderShape> ColliderShape::CreateCapsule(const CapsuleColliderShapeInformation& information)
{
	TShared<ColliderShape> shape = GetPhysics().CreateColliderShape();
	shape->SetShape(information);

	return shape;
}

TShared<ColliderShape> ColliderShape::CreateMesh(const MeshColliderShapeInformation& information)
{
	TShared<ColliderShape> shape = GetPhysics().CreateColliderShape();
	shape->SetShape(information);

	return shape;
}

TShared<ColliderShape> ColliderShape::CreateEmpty()
{
	return GetPhysics().CreateColliderShape();
}

RTTIType* ColliderShape::GetRttiStatic()
{
	return ColliderShapeRTTI::Instance();
}

RTTIType* ColliderShape::GetRtti() const
{
	return ColliderShape::GetRttiStatic();
}

