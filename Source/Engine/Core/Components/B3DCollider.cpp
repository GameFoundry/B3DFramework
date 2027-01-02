//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Components/B3DCollider.h"
#include "Scene/B3DSceneObject.h"
#include "Components/B3DRigidbody.h"
#include "ECS/B3DRegistry.h"
#include "Math/B3DRay.h"
#include "Physics/B3DPhysics.h"
#include "Physics/B3DPhysicsMesh.h"
#include "RTTI/B3DColliderRTTI.h"
#include "Scene/B3DSceneInstance.h"


using namespace b3d;

Collider::Collider(const HSceneObject& parent)
	: Component(parent)
{
	SetName("Collider");

	mNotifyFlags = (TransformChangedFlags)(TCF_Parent | TCF_Transform | TCF_Mobility | TCF_NotifyStopped);
}

Collider::Collider()
	:Collider(nullptr)
{ }

void Collider::SetIsTrigger(bool value)
{
	if(mIsTrigger == value)
		return;

	mIsTrigger = value;

	for(auto& shape : mShapes)
		shape->SetIsTrigger(value);

	// Triggers don't support parent rigidbody, so refresh
	RefreshParentRigidbody();
	MarkNavigationDirty();
}

void Collider::SetMass(float mass)
{
	if(mMass == mass)
		return;

	mMass = mass;

	for(auto& shape : mShapes)
		shape->SetMass(mass);

	if(mParentRigidbody != nullptr)
		mParentRigidbody->UpdateMassDistribution();
}

void Collider::SetMaterial(const HPhysicsMaterial& material)
{
	mMaterial = material;

	for(auto& shape : mShapes)
		shape->SetMaterial(material);
}

void Collider::SetContactOffset(float value)
{
	value = std::max(0.0f, std::max(value, GetRestOffset()));

	mContactOffset = value;

	for(auto& shape : mShapes)
		shape->SetContactOffset(value);
}

void Collider::SetRestOffset(float value)
{
	value = std::min(value, GetContactOffset());

	mRestOffset = value;

	for(auto& shape : mShapes)
		shape->SetRestOffset(value);
}

void Collider::SetLayer(u64 layer)
{
	mLayer = layer;

	for(auto& shape : mShapes)
		shape->SetLayer(layer);
}

void Collider::SetCollisionReportMode(CollisionReportMode mode)
{
	mCollisionReportMode = mode;

	UpdateCollisionReportMode();
}

void Collider::SetAffectsNavigation(bool value)
{
	if(mAffectsNavigation == value)
		return;

	mAffectsNavigation = value;
	MarkNavigationDirty();
}

void Collider::OnCreated()
{
	if(!RefreshParentRigidbody())
	{
		const bool updateShapeTransforms = false; // No need as we update them below. Avoid double work.
		UpdateTransform(updateShapeTransforms); // Perform initial transform update, unless the parent rigidbody transform already did it. This needs to happen before shape UpdateTransform below
	}

	u32 shapeIndex = 0;
	for(auto& shape : mShapes)
	{
		shape->SetParentCollider(this);
		shape->SetShapeIndexInParent(shapeIndex++);
		shape->SetIsTrigger(mIsTrigger);
		shape->SetContactOffset(mContactOffset);
		shape->SetRestOffset(mRestOffset);
		shape->SetLayer(mLayer);
		shape->SetMass(mMass);
		shape->UpdateTransform(); // Applies the scene object's scale, now that the parent collider is set
	}

	B3D_ASSERT(mImplementation == nullptr);

	if(!mParentRigidbody.IsValid())
	{
		const Transform& transform = SO()->GetTransform();

		mImplementation = GetPhysics().CreateColliderImplementation();
		mImplementation->SetTransform(transform.GetPosition(), transform.GetRotation());

		for (const auto& shape : mShapes)
			mImplementation->AttachShape(shape);
	}
	else
	{
		// For rigidbodies we add/remove shapes when the collider is enabled/disabled. This is because we can't just add/remove
		// the rigidbody from the scene, as we can do with the internal collider implementation, as we own that one.
	}

	ecs::Registry& registry = *GetECSRegistry();
	registry.GetOrAddComponent<ecs::ColliderList>(GetECSEntity()).Colliders.Add(this);
	registry.GetOrAddComponent<ecs::ColliderBounds>(GetECSEntity()).Bounds.Merge(CalculateBounds());

	if(IsNavigationObstacle())
		MarkNavigationDirty();
}

void Collider::OnDestroyed()
{
	ecs::Registry& registry = *GetECSRegistry();
	if(registry.HasAllOf<ecs::ColliderList>(GetECSEntity()))
	{
		TInlineArray<Collider*, 1>& colliders = registry.GetComponents<ecs::ColliderList>(GetECSEntity()).Colliders;
		colliders.RemoveValue(this);

		if(!colliders.Empty())
		{
			RefreshBounds();

			if(IsNavigationObstacle())
				MarkNavigationDirty();
		}
		else
			registry.RemoveComponents<ecs::ColliderBounds, ecs::ColliderList, ecs::NavigationDirty>(GetECSEntity());
	}

	if(!mParentRigidbody.IsValid())
	{
		for (const auto& shape : mShapes)
		{
			if (shape == nullptr)
				continue;

			mImplementation->DetachShape(shape);
		}

		mImplementation = nullptr;
	}
	else
	{
		mParentRigidbody->RemoveCollider(B3DStaticGameObjectCast<Collider>(mThisHandle));
		mParentRigidbody = nullptr;
	}

	// Shapes can be referenced elsewhere, and outlive the collider
	for(const auto& shape : mShapes)
	{
		if(shape != nullptr)
			shape->SetParentCollider(nullptr);
	}

	B3D_ASSERT(mImplementation == nullptr);
}

void Collider::OnEnabled()
{
	mIsActive = true;

	if(mParentRigidbody.IsValid())
	{
		for (const auto& shape : mShapes)
		{
			const RigidbodyFlags rigidbodyFlags = mParentRigidbody->GetFlags();
			shape->SetContinuousCollisionDetection(rigidbodyFlags.IsSet(RigidbodyFlag::CCD));

			mParentRigidbody->GetImplementation().AttachShape(shape);
		}
	}
	else
	{
		const TShared<SceneInstance>& sceneInstance = SceneObject()->GetScene();
		mImplementation->AddToScene(*sceneInstance->GetPhysicsScene());
	}

	if(IsNavigationObstacle())
		MarkNavigationDirty();
}

void Collider::OnDisabled()
{
	mIsActive = false;

	if(mParentRigidbody.IsValid())
	{
		for (const auto& shape : mShapes)
		{
			mParentRigidbody->GetImplementation().DetachShape(shape);
			shape->SetContinuousCollisionDetection(false);

		}
	}
	else
		mImplementation->RemoveFromScene();

	if(IsNavigationObstacle())
		MarkNavigationDirty();
}

void Collider::OnTransformChanged(TransformChangedFlags flags)
{
	if(mImplementation == nullptr && mParentRigidbody == nullptr) // Not created yet
		return;

	if((flags & (TCF_Parent | TCF_Mobility)) != 0)
		RefreshParentRigidbody();

	// Changes made before the object became movable weren't tracked
	if((flags & TCF_Mobility) != 0 && GetEnabled() && IsNavigationObstacle())
		MarkNavigationDirty();

	const TShared<SceneInstance>& scene = SceneObject()->GetScene();
	const TShared<PhysicsScene>& physicsScene = scene->GetPhysicsScene();

	// Don't update the transform if it's due to Physics update since then we can guarantee it will remain at the same
	// relative transform to its parent. Colliders without a parent rigidbody, such as triggers, still need to follow the object.
	const bool isPhysicsUpdate = physicsScene->IsUpdateInProgress();
	if(mParentRigidbody != nullptr && isPhysicsUpdate)
		return;

	if((flags & (TCF_Parent | TCF_Transform)) != 0)
	{
		UpdateTransform();

		// Several colliders of the scene object can get here, but the bounds only need to be updated once. Let the first one do it.
		const ecs::Registry& registry = *GetECSRegistry();
		if(registry.HasAllOf<ecs::ColliderList>(GetECSEntity()))
		{
			for(const Collider* collider : registry.GetComponents<ecs::ColliderList>(GetECSEntity()).Colliders)
			{
				if(collider->mParentRigidbody != nullptr && isPhysicsUpdate)
					continue;

				if(collider == this)
					RefreshBounds();

				break;
			}
		}

		if(GetEnabled() && IsNavigationObstacle())
			MarkNavigationDirty();
	}
}

void Collider::OnECSEntityMigrated(ecs::Registry& oldRegistry, ecs::Entity oldEntity)
{
	// The first collider that is notified moves the fragments for all colliders of the scene object
	if(oldRegistry.HasAllOf<ecs::ColliderList>(oldEntity))
	{
		ecs::Registry& registry = *GetECSRegistry();
		registry.AddComponent<ecs::ColliderList>(GetECSEntity(), std::move(oldRegistry.GetComponents<ecs::ColliderList>(oldEntity)));
		registry.AddComponent<ecs::ColliderBounds>(GetECSEntity(), oldRegistry.GetComponents<ecs::ColliderBounds>(oldEntity));
		oldRegistry.RemoveComponents<ecs::ColliderBounds, ecs::ColliderList, ecs::NavigationDirty>(oldEntity);
	}

	if(GetEnabled() && IsNavigationObstacle())
		MarkNavigationDirty();
}

bool Collider::SetRigidbody(const HRigidbody& rigidbody)
{
	if(rigidbody == mParentRigidbody)
		return false;

	// Detach shapes from original body, destroy internal implementation if needed
	if(mParentRigidbody != nullptr)
		mParentRigidbody->RemoveCollider(B3DStaticGameObjectCast<Collider>(mThisHandle));

	if(mParentRigidbody.IsValid())
	{
		if(mIsActive) // If not active, shapes won't be part of the dynamic rigidbody
		{
			for(auto& shape : mShapes)
			{
				mParentRigidbody->GetImplementation().DetachShape(shape);

				shape->SetContinuousCollisionDetection(false);
			}
		}
	}
	else if(mImplementation != nullptr) // Null during creation, when the collider is being added to an existing rigidbody
	{
		for(auto& shape : mShapes)
			mImplementation->DetachShape(shape);

		if(mIsActive) // If not active, body won't be part of the scene
			mImplementation->RemoveFromScene();

		mImplementation = nullptr;
	}

	// Attach shapes to the new body, create internal implementation if needed
	if(rigidbody.IsValid())
	{
		if(mIsActive)
		{
			for(auto& shape : mShapes)
			{
				const RigidbodyFlags rigidbodyFlags = rigidbody->GetFlags();
				shape->SetContinuousCollisionDetection(rigidbodyFlags.IsSet(RigidbodyFlag::CCD));

				rigidbody->GetImplementation().AttachShape(shape);
			}
		}
	}
	else
	{
		B3D_ASSERT(mImplementation == nullptr);

		const Transform& transform = SceneObject()->GetTransform();
		const TShared<SceneInstance>& scene = SceneObject()->GetScene();

		mImplementation = GetPhysics().CreateColliderImplementation();
		mImplementation->SetTransform(transform.GetPosition(), transform.GetRotation());

		for(auto& shape : mShapes)
			mImplementation->AttachShape(shape);

		if(mIsActive)
			mImplementation->AddToScene(*scene->GetPhysicsScene());
	}

	if(rigidbody != nullptr)
		rigidbody->AddCollider(B3DStaticGameObjectCast<Collider>(mThisHandle));

	mParentRigidbody = rigidbody;
	UpdateCollisionReportMode();
	UpdateTransform();
	RefreshBounds();

	// Also when the object isn't movable. That means it just stopped being so, and its collider now stays where the rigidbody left it.
	ecs::Registry& registry = *GetECSRegistry();
	if(mAffectsNavigation && !mIsTrigger && registry.HasAllOf<ecs::ColliderList>(GetECSEntity()))
		registry.AddTag<ecs::NavigationDirty>(GetECSEntity());

	return true;
}

bool Collider::IsStaticObstacle() const
{
	return GetEnabled() && !mIsTrigger && FindClosestRigidbody() == nullptr;
}

bool Collider::RayCast(const Ray& ray, PhysicsQueryHit& outHit, float maximumDistance) const
{
	return GetPhysics().RayCast(ray.Origin, ray.Direction, *this, outHit, maximumDistance);
}

bool Collider::RayCast(const Vector3& origin, const Vector3& direction, PhysicsQueryHit& outHit, float maximumDistance) const
{
	return GetPhysics().RayCast(origin, direction, *this, outHit, maximumDistance);
}

HRigidbody Collider::FindClosestRigidbody() const
{
	HSceneObject currentSO = SO();
	while(currentSO != nullptr && currentSO->IsMovable()) // Other objects stay in place when a rigidbody moves their parent
	{
		const HRigidbody rigidbody = currentSO->GetComponent<Rigidbody>();
		if(rigidbody != nullptr)
			return rigidbody->GetEnabled() ? rigidbody : HRigidbody();

		currentSO = currentSO->GetParent();
	}

	return HRigidbody();
}

bool Collider::RefreshParentRigidbody()
{
	if(mIsTrigger)
		return SetRigidbody(HRigidbody());

	const HRigidbody rigidbody = FindClosestRigidbody();
	if(rigidbody != nullptr && IsValidParent(rigidbody))
		return SetRigidbody(rigidbody);
	else
		return SetRigidbody(HRigidbody());
}

void Collider::UpdateTransform(bool updateShapeTransforms)
{
	const Transform& transform = SO()->GetTransform();

	if(mParentRigidbody != nullptr)
	{
		const Transform& parentTransform = mParentRigidbody->SO()->GetTransform();
		const Vector3& parentPosition = parentTransform.GetPosition();
		const Quaternion& parentRotation = parentTransform.GetRotation();

		const Vector3& myPosition = transform.GetPosition();
		const Quaternion& myRotation = transform.GetRotation();

		Vector3 scale = parentTransform.GetScale();
		Vector3 inverseScale = scale;
		if(!Math::ApproxEquals(inverseScale.X,0.0f)) inverseScale.X = 1.0f / inverseScale.X;
		if(!Math::ApproxEquals(inverseScale.Y,0.0f)) inverseScale.Y = 1.0f / inverseScale.Y;
		if(!Math::ApproxEquals(inverseScale.Z,0.0f)) inverseScale.Z = 1.0f / inverseScale.Z;

		const Quaternion& inverseRotation = parentRotation.Inverse();

		mAdjustedPosition = inverseRotation.Rotate(myPosition - parentPosition) * inverseScale;
		mAdjustedRotation = inverseRotation * myRotation;

		mParentRigidbody->UpdateMassDistribution();
	}
	else
	{
		mAdjustedPosition = transform.GetPosition();
		mAdjustedRotation = transform.GetRotation();

		// This can be null only when updating transform during creation (at that point we don't know if the parent is a rigidbody and if we need the internal collider implementation)
		if(mImplementation != nullptr)
			mImplementation->SetTransform(transform.GetPosition(), transform.GetRotation());
	}

	if(updateShapeTransforms)
	{
		for(auto& shape : mShapes)
			shape->UpdateTransform();
	}
}

void Collider::UpdateCollisionReportMode()
{
	CollisionReportMode mode = mCollisionReportMode;

	if(mParentRigidbody != nullptr)
		mode = mParentRigidbody->GetCollisionReportMode();

	for(auto& shape : mShapes)
		shape->SetCollisionReportMode(mode);
}

void Collider::NotifyShapeChanged()
{
	RefreshBounds();

	if(GetEnabled() && IsNavigationObstacle())
		MarkNavigationDirty();
}

AABox Collider::CalculateBounds() const
{
	AABox bounds = AABox::kInfinite;
	for(const auto& shape : mShapes)
	{
		const ColliderShapeInformation& shapeInformation = shape->GetShapeInformation();
		if(const auto* const meshInformation = std::get_if<MeshColliderShapeInformation>(&shapeInformation))
		{
			if(meshInformation->Mesh == nullptr)
				continue;

			if(!meshInformation->Mesh.IsValid())
				return AABox(Vector3(-(float)kMaximumSceneExtent), Vector3((float)kMaximumSceneExtent));
		}

		bounds.Merge(shapeInformation.CalculateBounds(shape->GetWorldTransform()));
	}

	return bounds;
}

void Collider::RefreshBounds()
{
	ecs::Registry& registry = *GetECSRegistry();
	if(!registry.HasAllOf<ecs::ColliderList>(GetECSEntity()))
		return;

	AABox bounds = AABox::kInfinite;
	for(const Collider* const collider : registry.GetComponents<ecs::ColliderList>(GetECSEntity()).Colliders)
		bounds.Merge(collider->CalculateBounds());

	registry.GetComponents<ecs::ColliderBounds>(GetECSEntity()).Bounds = bounds;
}

void Collider::MarkNavigationDirty()
{
	ecs::Registry& registry = *GetECSRegistry();
	if(SO()->IsMovable() && registry.HasAllOf<ecs::ColliderList>(GetECSEntity()))
		registry.AddTag<ecs::NavigationDirty>(GetECSEntity());
}

RTTIType* Collider::GetRttiStatic()
{
	return ColliderRTTI::Instance();
}

RTTIType* Collider::GetRtti() const
{
	return Collider::GetRttiStatic();
}
