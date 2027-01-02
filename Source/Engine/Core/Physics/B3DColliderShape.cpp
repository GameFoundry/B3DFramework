//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Physics/B3DColliderShape.h"
#include "B3DPhysics.h"
#include "B3DPhysicsMesh.h"
#include "Components/B3DCollider.h"
#include "Math/B3DAABox.h"
#include "Math/B3DMath.h"
#include "Math/B3DTransform.h"
#include "Scene/B3DSceneObject.h"
#include "RTTI/B3DColliderShapeRTTI.h"
#include "ThirdParty/CityHash/city.h"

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

AABox ColliderShapeInformation::CalculateBounds(const Transform& transform) const
{
	if(const auto* const box = std::get_if<BoxColliderShapeInformation>(this))
	{
		AABox bounds(-box->Extents, box->Extents);
		bounds.TransformAffine(transform.GetMatrix());

		return bounds;
	}
	else if(const auto* const sphere = std::get_if<SphereColliderShapeInformation>(this))
	{
		const float radius = sphere->GetScaled(transform.GetScale()).Radius;
		const Vector3 extents(radius, radius, radius);

		return AABox(transform.GetPosition() - extents, transform.GetPosition() + extents);
	}
	else if(const auto* const capsule = std::get_if<CapsuleColliderShapeInformation>(this))
	{
		const CapsuleColliderShapeInformation scaledCapsule = capsule->GetScaled(transform.GetScale());
		const Vector3 centerToEnd = transform.GetRotation().Rotate(Vector3(scaledCapsule.HalfHeight, 0.0f, 0.0f));
		const Vector3 extents(Math::Abs(centerToEnd.X) + scaledCapsule.Radius, Math::Abs(centerToEnd.Y) + scaledCapsule.Radius, Math::Abs(centerToEnd.Z) + scaledCapsule.Radius);

		return AABox(transform.GetPosition() - extents, transform.GetPosition() + extents);
	}
	else if(const auto* const mesh = std::get_if<MeshColliderShapeInformation>(this))
	{
		AABox bounds = mesh->Mesh->GetBounds();
		bounds.TransformAffine(transform.GetMatrix());

		return bounds;
	}
	else
	{
		constexpr float kExtent = (float)kMaximumSceneExtent;
		return AABox(Vector3(-kExtent, -kExtent, -kExtent), Vector3(kExtent, kExtent, kExtent));
	}
}

u64 ColliderShapeInformation::GenerateHash() const
{
	Vector3 size = Vector3::kZero;
	if(const auto* const box = std::get_if<BoxColliderShapeInformation>(this))
		size = box->Extents;
	else if(const auto* const sphere = std::get_if<SphereColliderShapeInformation>(this))
		size.X = sphere->Radius;
	else if(const auto* const capsule = std::get_if<CapsuleColliderShapeInformation>(this))
		size = Vector3(capsule->Radius, capsule->HalfHeight, 0.0f);

	const float values[] = { (float)index(), size.X, size.Y, size.Z };
	return CityHash64((const char*)values, sizeof(values));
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

void ColliderShape::NotifyChanged()
{
	if(mParentCollider != nullptr)
		mParentCollider->NotifyShapeChanged();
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

