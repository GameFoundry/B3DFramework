//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Math/B3DAABox.h"
#include "Physics/B3DColliderShape.h"
#include "Scene/B3DComponent.h"

namespace b3d
{
	class PhysicsScene;
	class IColliderImplementation;

	/** @addtogroup Physics
	 *  @{
	 */

	/**
	 * Physics object that can be interacted with in the physics world. It can either block other physics objects, or act as a trigger. Trigger will report
	 * collision events, but won't actually prevent other physical objects from going through them.
	 *
	 * This object is intended to remain static in the world. You /can/ move it, but it will not interact with the physics world correctly when moved. For that case
	 * use Rigidbody instead.
	 */
	class B3D_SCRIPT_EXPORT(DocumentationGroup(Physics)) Collider : public Component
	{
	public:
		B3D_EXPORT Collider(const HSceneObject& parent);
		virtual ~Collider() = default;

		/** Determines if the collider is a trigger. Trigger collider will not prevent objects from going through its shapes but it will still report collision events. */
		B3D_SCRIPT_EXPORT(ExportName(Trigger), Property(Setter))
		B3D_EXPORT void SetIsTrigger(bool value);

		/** @copydoc SetIsTrigger */
		B3D_SCRIPT_EXPORT(ExportName(Trigger), Property(Getter))
		bool GetIsTrigger() const { return mIsTrigger; }

		/** @copydoc ColliderShape::SetMass */
		B3D_SCRIPT_EXPORT(ExportName(Mass), Property(Setter))
		B3D_EXPORT void SetMass(float mass);

		/** @copydoc ColliderShape::GetMass */
		B3D_SCRIPT_EXPORT(ExportName(Mass), Property(Getter))
		float GetMass() const { return mMass; }

		/** @copydoc ColliderShape::SetMaterial */
		B3D_SCRIPT_EXPORT(ExportName(Material), Property(Setter))
		B3D_EXPORT void SetMaterial(const HPhysicsMaterial& material);

		/** @copydoc ColliderShape::GetMaterial */
		B3D_SCRIPT_EXPORT(ExportName(Material), Property(Getter))
		HPhysicsMaterial GetMaterial() const { return mMaterial; }

		/** @copydoc ColliderShape::SetContactOffset */
		B3D_SCRIPT_EXPORT(ExportName(ContactOffset), Property(Setter))
		B3D_EXPORT void SetContactOffset(float value);

		/** @copydoc ColliderShape::GetContactOffset */
		B3D_SCRIPT_EXPORT(ExportName(ContactOffset), Property(Getter))
		float GetContactOffset() const { return mContactOffset; }

		/** @copydoc ColliderShape::SetRestOffset */
		B3D_SCRIPT_EXPORT(ExportName(RestOffset), Property(Setter))
		B3D_EXPORT void SetRestOffset(float value);

		/** @copydoc ColliderShape::GetRestOffset */
		B3D_SCRIPT_EXPORT(ExportName(RestOffset), Property(Getter))
		float GetRestOffset() const { return mRestOffset; }

		/** @copydoc ColliderShape::SetLayer */
		B3D_SCRIPT_EXPORT(ExportName(Layer), Property(Setter), UI(AsLayerMask))
		B3D_EXPORT void SetLayer(u64 layer);

		/** @copydoc ColliderShape::GetLayer */
		B3D_SCRIPT_EXPORT(ExportName(Layer), Property(Getter), UI(AsLayerMask))
		u64 GetLayer() const { return mLayer; }

		/** @copydoc ColliderShape::SetCollisionReportMode */
		B3D_SCRIPT_EXPORT(ExportName(CollisionReportMode), Property(Setter))
		B3D_EXPORT void SetCollisionReportMode(CollisionReportMode mode);

		/** @copydoc ColliderShape::GetCollisionReportMode */
		B3D_SCRIPT_EXPORT(ExportName(CollisionReportMode), Property(Getter))
		CollisionReportMode GetCollisionReportMode() const { return mCollisionReportMode; }

		/**
		 * Determines if the collider is taken into account when navigation is built for the scene. Has no effect on triggers and
		 * colliders controlled by a Rigidbody, which are never taken into account. Enabled by default.
		 */
		B3D_SCRIPT_EXPORT(ExportName(AffectsNavigation), Property(Setter))
		B3D_EXPORT void SetAffectsNavigation(bool value);

		/** @copydoc SetAffectsNavigation */
		B3D_SCRIPT_EXPORT(ExportName(AffectsNavigation), Property(Getter))
		bool GetAffectsNavigation() const { return mAffectsNavigation; }

		/**
		 * Checks if the collider is an obstacle that physics doesn't move. That is the case if the collider is enabled, isn't a
		 * trigger, and there is no enabled Rigidbody on its scene object or the closest parent that has one. A Rigidbody doesn't
		 * count if its scene object, the collider's scene object, or any object between them isn't movable. Can be used whether or
		 * not the scene is playing.
		 */
		B3D_EXPORT bool IsStaticObstacle() const;

		/** Determines the Rigidbody that controls this collider (if any). */
		HRigidbody GetRigidbody() const { return mParentRigidbody; }

		/** Returns all the shapes associated with this collider. */
		TInlineArray<TShared<ColliderShape>, 1> GetShapes() const { return mShapes; }

		/**
		 * Checks does the ray hit this collider.
		 *
		 * @param	ray				Ray to check.
		 * @param	outHit			Information about the hit. Valid only if the method returns true.
		 * @param	maximumDistance	Maximum distance from the ray origin to search for hits.
		 * @return					True if the ray has hit the collider.
		 */
		B3D_EXPORT bool RayCast(const Ray& ray, PhysicsQueryHit& outHit, float maximumDistance = FLT_MAX) const;

		/**
		 * Checks does the ray hit this collider.
		 *
		 * @param	origin			Origin of the ray to check.
		 * @param	direction		Unit direction of the ray to check.
		 * @param	outHit			Information about the hit. Valid only if the method returns true.
		 * @param	maximumDistance	Maximum distance from the ray origin to search for hits.
		 * @return					True if the ray has hit the collider.
		 */
		B3D_EXPORT bool RayCast(const Vector3& origin, const Vector3& direction, PhysicsQueryHit& outHit, float maximumDistance = FLT_MAX) const;

		/** Triggered when some object starts interacting with the collider. Only triggered if proper collision report mode is turned on. */
		B3D_SCRIPT_EXPORT(ExportName(OnCollisionBegin))
		Event<void(const CollisionData&)> OnCollisionBegin;

		/** Triggered for every frame that an object remains interacting with a collider. Only triggered if proper collision report mode is turned on. */
		B3D_SCRIPT_EXPORT(ExportName(OnCollisionStay))
		Event<void(const CollisionData&)> OnCollisionStay;

		/** Triggered when some object stops interacting with the collider. Only triggered if proper collision report mode is turned on. */
		B3D_SCRIPT_EXPORT(ExportName(OnCollisionEnd))
		Event<void(const CollisionData&)> OnCollisionEnd;

		/**
		 * @name Internal
		 * @{
		 */

		// TODO - Remove. Just directly use SO position/rotation and remove special handling for rigibodies in CCollider & ColliderShape UpdateTransform
		const Vector3& GetAdjustedPosition() const { return mAdjustedPosition; }
		const Quaternion& GetAdjustedRotation() const { return mAdjustedRotation; }

		/** @} */

		/************************************************************************/
		/* 						COMPONENT OVERRIDES                      		*/
		/************************************************************************/
	protected:
		friend class SceneObject;
		friend class Rigidbody;
		friend class ColliderShape;

		B3D_EXPORT void OnCreated() override;
		B3D_EXPORT void OnDestroyed() override;
		B3D_EXPORT void OnDisabled() override;
		B3D_EXPORT void OnEnabled() override;
		B3D_EXPORT void OnTransformChanged(TransformChangedFlags flags) override;
		B3D_EXPORT void OnECSEntityMigrated(ecs::Registry& oldRegistry, ecs::Entity oldEntity) override;

	protected:
		/**
		 * Checks is the provided rigidbody a valid parent for this collider.
		 *
		 * @note This is required because certain colliders are limited in how they can be used. */
		virtual bool IsValidParent(const HRigidbody& parent) const { return true; }

		/**
		 * Changes the rigidbody parent of the collider. When set all shapes are parented to this rigidbody instead of the body backed
		 * by internal collider implementation. Returns true if the provided rigidbody is different from existing one.
		 */
		B3D_EXPORT bool SetRigidbody(const HRigidbody& rigidbody);

		/**
		 * Updates the transform of the internal collider representation from the transform of the component's scene object. Optionally also updates
		 * all shape transforms as they may have changed if they depend on the parent.
		 */
		B3D_EXPORT void UpdateTransform(bool updateShapeTransforms = true);

		/** Applies the collision report mode to the internal collider depending on the current state. */
		B3D_EXPORT void UpdateCollisionReportMode();

		/**
		 * Returns the Rigidbody of this scene object, or of the closest parent that has one. Returns null if there is none, if the
		 * closest one is disabled, or if any scene object up to and including the one with the Rigidbody isn't movable. The Rigidbody isn't necessarily a valid parent for this collider.
		 */
		HRigidbody FindClosestRigidbody() const;

		/**
		 * Searches the parent scene object hierarchy to find a parent Rigidbody component, and determines if shapes need to be
		 * detached/attached if the parent rigidbody changed, was added or removed. Returns true if parent changed.
		 */
		B3D_EXPORT bool RefreshParentRigidbody();

		/** Notifies the collider that the geometry of one of its shapes, or its transform relative to the collider, has changed. */
		void NotifyShapeChanged();

		/** Returns world space bounds of all shapes of this collider. */
		AABox CalculateBounds() const;

		/** Updates ecs::ColliderBounds of the scene object, for all of its colliders. Does nothing if none of them were created yet. */
		void RefreshBounds();

		/** Checks if navigation goes around this collider while it is enabled. */
		bool IsNavigationObstacle() const { return mAffectsNavigation && !mIsTrigger && mParentRigidbody == nullptr; }

		/** Adds ecs::NavigationDirty to the scene object. Does nothing if the scene object isn't movable, or if none of its colliders were created yet. */
		void MarkNavigationDirty();

		TInlineArray<TShared<ColliderShape>, 1> mShapes;
		TUnique<IColliderImplementation> mImplementation;

		u64 mLayer = 1;
		CollisionReportMode mCollisionReportMode = CollisionReportMode::None;
		float mRestOffset = 0.0f;
		float mContactOffset = 0.02f;
		HPhysicsMaterial mMaterial;
		float mMass = 1.0f;
		bool mIsTrigger = false;
		bool mAffectsNavigation = true;
		bool mIsActive = false; /**< True between calls to OnEnabled() and OnDisabled(). Differs from GetEnabled() while the scene is stopped. */

		HRigidbody mParentRigidbody;

		// TODO - Remove. Just directly use SO position/rotation and remove special handling for rigibodies in CCollider & ColliderShape UpdateTransform
		Vector3 mAdjustedPosition{kZeroTag};
		Quaternion mAdjustedRotation{kIdentityTag};

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class ColliderRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;

	protected:
		B3D_EXPORT Collider(); // Serialization only
	};

	/** @} */

	/**
	 * @addtogroup Physics-Internal
	 * @{
	 */

	namespace ecs
	{
		/**
		 * World space bounds of all colliders of a scene object, including triggers and disabled ones. The minimum is larger than the maximum if none of them have a shape. Covers the whole scene if a
		 * physics mesh isn't loaded. Isn't updated while physics moves a scene object whose colliders are all controlled by a Rigidbody, only once
		 * they no longer are.
		 */
		struct ColliderBounds
		{
			AABox Bounds = AABox::kInfinite;
		};

		/** All colliders of a scene object, including triggers and disabled ones. Never empty. */
		struct ColliderList
		{
			TInlineArray<Collider*, 1> Colliders;
		};

		/**
		 * Tag indicating that navigation around the scene object might be out of date, because a collider that affects navigation was added, removed, moved, changed, enabled or disabled. Only added to
		 * movable objects, and those that stop being movable while a Rigidbody controls them. Not added if the last collider is removed, in which case ColliderBounds is removed. Colliders that are
		 * enabled or disabled while the scene is stopped aren't tracked.
		 */
		struct NavigationDirty {};
	} // namespace ecs

	/** Low-level interface for a collider used by the Collider component. Should be implemented by the physics plugin to provide collider functionality. */
	class IColliderImplementation
	{
	public:
		virtual ~IColliderImplementation() = default;

		/** Adds the collider to the physics scene. */
		virtual void AddToScene(PhysicsScene& scene) = 0;

		/** Removes the collider from the currently assigned physics scene. */
		virtual void RemoveFromScene() = 0;

		/** Assigns a new child shape to the collider. */
		virtual void AttachShape(const TShared<ColliderShape>& shape) = 0;

		/** Removes a shape that was previously attached to the collider. */
		virtual void DetachShape(const TShared<ColliderShape>& shape) = 0;

		/** Changes the position and rotation of the collider. All child shapes will maintain relative position and rotation to the collider. */
		virtual void SetTransform(const Vector3& position, const Quaternion& rotation) = 0;
	};

	/** @} */
} // namespace b3d
