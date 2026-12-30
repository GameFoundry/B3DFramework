//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DPhysXColliderShape.h"

#include <PxRigidDynamic.h>

#include "B3DPhysX.h"
#include "B3DPhysXCollider.h"
#include "B3DPhysXRigidbody.h"
#include "B3DPhysXMaterial.h"
#include "B3DPhysXMesh.h"
#include "PxScene.h"
#include "PxShape.h"
#include "Physics/B3DPhysicsMesh.h"
#include "Math/B3DTransform.h"
#include "Components/B3DCollider.h"
#include "Components/B3DRigidbody.h"
#include "Scene/B3DSceneObject.h"

using namespace physx;
using namespace b3d;

/** Smallest size of a shape, as PhysX only supports sizes larger than zero. */
static constexpr float kMinimumShapeSize = 0.0001f;

PhysXColliderShape::~PhysXColliderShape()
{
	DestroyShape();
}

void PhysXColliderShape::SetPosition(const Vector3& position)
{
	Super::SetPosition(position);
	UpdateTransform();
}

void PhysXColliderShape::SetRotation(const Quaternion& rotation)
{
	Super::SetRotation(rotation);
	UpdateTransform();
}

void PhysXColliderShape::SetScale(const Vector3& scale)
{
	Super::SetScale(scale);
	UpdateTransform();
}

void PhysXColliderShape::AttachToActor(PxRigidActor& actor)
{
	mActor = &actor;

	if(mShape != nullptr)
		actor.attachShape(*mShape);
}

void PhysXColliderShape::DetachFromActor(PxRigidActor& actor)
{
	mActor = nullptr;

	if(mShape != nullptr)
		actor.detachShape(*mShape);
}

void PhysXColliderShape::SetContactOffset(float value)
{
	Super::SetContactOffset(value);

	if(mShape != nullptr)
		mShape->setContactOffset(value);
}

void PhysXColliderShape::SetRestOffset(float value)
{
	Super::SetRestOffset(value);

	if(mShape != nullptr)
		mShape->setRestOffset(value);
}

void PhysXColliderShape::SetMaterial(const HPhysicsMaterial& material)
{
	Super::SetMaterial(material);

	if(mShape == nullptr)
		return;

	PhysXMaterial* physXmaterial = nullptr;
	if(material.IsValid())
		physXmaterial = B3DRTTICast<PhysXMaterial>(material.Get());

	PxMaterial* materials[1];
	if(physXmaterial != nullptr)
		materials[0] = physXmaterial->GetPxMaterial();
	else
		materials[0] = GetPhysX().GetDefaultMaterial();

	mShape->setMaterials(materials, sizeof(materials) / sizeof(materials[0]));
}

void PhysXColliderShape::SetIsTrigger(bool value)
{
	Super::SetIsTrigger(value);

	if(mShape == nullptr)
		return;

	if(value)
	{
		mShape->setFlag(PxShapeFlag::eSIMULATION_SHAPE, false);
		mShape->setFlag(PxShapeFlag::eTRIGGER_SHAPE, true);
	}
	else
	{
		mShape->setFlag(PxShapeFlag::eTRIGGER_SHAPE, false);
		mShape->setFlag(PxShapeFlag::eSIMULATION_SHAPE, true);
	}
}

void PhysXColliderShape::SetLayer(u64 layer)
{
	Super::SetLayer(layer);
	SetFilter();
}

void PhysXColliderShape::SetCollisionReportMode(CollisionReportMode mode)
{
	Super::SetCollisionReportMode(mode);
	SetFilter();
}

void PhysXColliderShape::SetContinuousCollisionDetection(bool value)
{
	Super::SetContinuousCollisionDetection(value);
	SetFilter();
}

void PhysXColliderShape::SetShape(const PlaneColliderShapeInformation& information)
{
	Super::SetShape(information);

	const PxPlaneGeometry geometry;
	SetGeometry(geometry);
}

void PhysXColliderShape::SetShape(const BoxColliderShapeInformation& information)
{
	Super::SetShape(information);

	const PxBoxGeometry geometry(ToPxVector(Vector3::Max(information.GetScaled(mWorldSpaceScale).Extents, Vector3(kMinimumShapeSize, kMinimumShapeSize, kMinimumShapeSize))));
	SetGeometry(geometry);
}

void PhysXColliderShape::SetShape(const SphereColliderShapeInformation& information)
{
	Super::SetShape(information);

	const PxSphereGeometry geometry(Math::Max(information.GetScaled(mWorldSpaceScale).Radius, kMinimumShapeSize));
	SetGeometry(geometry);
}

void PhysXColliderShape::SetShape(const CapsuleColliderShapeInformation& information)
{
	Super::SetShape(information);

	const CapsuleColliderShapeInformation scaledCapsule = information.GetScaled(mWorldSpaceScale);
	const PxCapsuleGeometry geometry(Math::Max(scaledCapsule.Radius, kMinimumShapeSize), Math::Max(scaledCapsule.HalfHeight, kMinimumShapeSize));
	SetGeometry(geometry);
}

void PhysXColliderShape::SetShape(const MeshColliderShapeInformation& information)
{
	Super::SetShape(information);

	const HPhysicsMesh& mesh = information.Mesh;
	if(!mesh.IsValid())
	{
		DestroyShape();
		return;
	}

	PhysXMesh* underlyingMesh = static_cast<PhysXMesh*>(mesh->GetImplementation());
	if(!B3D_ENSURE(underlyingMesh != nullptr))
		return;

	// A mesh that failed to cook or load has no PhysX mesh, and PhysX cannot create a shape without one
	const bool isConvex = mesh->GetType() == PhysicsMeshType::Convex;
	if((isConvex && underlyingMesh->GetPxConvexMesh() == nullptr) || (!isConvex && underlyingMesh->GetPxTriangleMesh() == nullptr))
	{
		B3D_LOG(Warning, LogPhysics, "Ignoring a mesh collider shape, because its physics mesh has no valid collision data.");
		DestroyShape();
		return;
	}

	if(isConvex)
	{
		PxConvexMeshGeometry geometry;
		geometry.scale = PxMeshScale(ToPxVector(mWorldSpaceScale), PxIdentity);
		geometry.convexMesh = underlyingMesh->GetPxConvexMesh();

		SetGeometry(geometry);
	}
	else
	{
		PxTriangleMeshGeometry geometry;
		geometry.scale = PxMeshScale(ToPxVector(mWorldSpaceScale), PxIdentity);
		geometry.triangleMesh = underlyingMesh->GetPxTriangleMesh();

		SetGeometry(geometry);
	}
}

void PhysXColliderShape::SetGeometry(const physx::PxGeometry& geometry)
{
	if(mShape == nullptr || mShape->getGeometry().getType() != geometry.getType())
	{
		PhysXMaterial* material = nullptr;
		if (mMaterial.IsValid())
			material = B3DRTTICast<PhysXMaterial>(mMaterial.Get());

		PxMaterial* underlyingMaterial;
		if(material != nullptr)
			underlyingMaterial = material->GetPxMaterial();
		else
			underlyingMaterial = GetPhysX().GetDefaultMaterial();

		PxShape* const newShape = GetPhysX().GetPhysX()->createShape(geometry, *underlyingMaterial, true);
		newShape->userData = this;

		const bool replacingShape = mShape != nullptr;
		if(replacingShape)
		{
			newShape->setLocalPose(mShape->getLocalPose());
			newShape->setFlags(mShape->getFlags());
			newShape->setContactOffset(mShape->getContactOffset());
			newShape->setRestOffset(mShape->getRestOffset());

			const u16 materialCount = mShape->getNbMaterials();
			const u32 bufferSize = sizeof(PxMaterial*) * materialCount;

			{
				StackMemory<PxMaterial*[]> materials(materialCount);

				mShape->getMaterials(materials, bufferSize);
				newShape->setMaterials(materials, materialCount);
				newShape->userData = mShape->userData;
			}
		}

		DestroyShape();
		mShape = newShape;

		SetFilter();

		// Properties might have been assigned before the shape had any geometry
		if(!replacingShape)
		{
			SetContactOffset(mContactOffset);
			SetRestOffset(mRestOffset);
			SetIsTrigger(mIsTrigger);
			UpdateTransform();
		}

		if(mActor != nullptr)
			mActor->attachShape(*mShape);
	}
	else
	{
		mShape->setGeometry(geometry);
	}
}

void PhysXColliderShape::UpdateTransform()
{
	Transform relativeTransform(mPosition, mRotation, mScale);

	if (mParentCollider != nullptr)
	{
		const HRigidbody& rigidbody = mParentCollider->GetRigidbody();

		const Transform& parentTransform = mParentCollider->SceneObject()->GetTransform();
		if (rigidbody.IsValid())
		{
			// Note: Is this right? Why aren't rigidbody shapes relative?
			const Transform adjustedParentTransform(mParentCollider->GetAdjustedPosition(), mParentCollider->GetAdjustedRotation(), parentTransform.GetScale());
			relativeTransform.MakeWorld(adjustedParentTransform);
		}
		else
		{
			const Transform adjustedParentTransform(Vector3::kZero, Quaternion::kIdentity, parentTransform.GetScale());
			relativeTransform.MakeWorld(adjustedParentTransform);
		}
	}

	if(mShape != nullptr)
		mShape->setLocalPose(ToPxTransform(relativeTransform.GetPosition(), relativeTransform.GetRotation()));

	if (mWorldSpaceScale != relativeTransform.GetScale())
	{
		mWorldSpaceScale = relativeTransform.GetScale();
		RecreateShape();
	}
}

void PhysXColliderShape::SetFilter()
{
	if(mShape == nullptr)
		return;

	PxFilterData data;
	memcpy(&data.word0, &mLayer, sizeof(mLayer));

	PhysXObjectFilterFlags flags;

	switch(mCollisionReportMode)
	{
	case CollisionReportMode::None:
		flags |= PhysXObjectFilterFlag::NoReport;
		break;
	case CollisionReportMode::Report:
		flags |= PhysXObjectFilterFlag::ReportBasic;
		break;
	case CollisionReportMode::ReportPersistent:
		flags |= PhysXObjectFilterFlag::ReportAll;
		break;
	}

	if(mContinuousCollisionDetectionEnabled)
		flags |= PhysXObjectFilterFlag::CCD;

	data.word2 = flags;

	mShape->setSimulationFilterData(data);
	mShape->setQueryFilterData(data);
}

void PhysXColliderShape::RecreateShape()
{
	switch(GetType())
	{
	default:
	case ColliderShapeType::Plane:
		SetShape(std::get<PlaneColliderShapeInformation>(mShapeInformation));
		break;
	case ColliderShapeType::Box:
		SetShape(std::get<BoxColliderShapeInformation>(mShapeInformation));
		break;
	case ColliderShapeType::Sphere:
		SetShape(std::get<SphereColliderShapeInformation>(mShapeInformation));
		break;
	case ColliderShapeType::Capsule:
		SetShape(std::get<CapsuleColliderShapeInformation>(mShapeInformation));
		break;
	case ColliderShapeType::Mesh:
		SetShape(std::get<MeshColliderShapeInformation>(mShapeInformation));
		break;
	}
}

void PhysXColliderShape::DestroyShape()
{
	if(mShape == nullptr)
		return;

	if(PxRigidActor* const actor = mShape->getActor())
		actor->detachShape(*mShape);

	mShape->userData = nullptr;
	mShape->release();
	mShape = nullptr;
}
