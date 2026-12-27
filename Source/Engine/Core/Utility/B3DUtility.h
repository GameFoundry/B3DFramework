//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Reflection/B3DRTTIType.h"
#include "ECS/B3DEntity.h"

namespace b3d
{
	/** @addtogroup Utility-Engine-Internal
	 *  @{
	 */

	/** Contains information about a resource dependency, including the dependant resource and number of references to it. */
	struct ResourceDependency
	{
		ResourceDependency() = default;

		HResource Resource;
		u32 ReferenceCount = 0;
	};

	/** Static class containing various utility methods that do not fit anywhere else. */
	class Utility
	{
	public:
		/**
		 * Finds all resources referenced by the specified object.
		 *
		 * @param[in]	object		Object to search for resource dependencies.
		 * @param[in]	recursive	Determines whether or not child objects will also be searched (if the object has any
		 *							children).
		 * @return					A list of unique, non-null resources.
		 */
		B3D_EXPORT static Vector<ResourceDependency> FindResourceDependencies(IReflectable& object, bool recursive = true);

		/**
		 * Finds all components of a specific type on a scene object and any of its children.
		 *
		 * @param[in]	object		Object which to search for components. All children will be searched as well.
		 * @param[in]	typeId		RTTI type ID of the component type to search for.
		 * @return					A list of all components of the specified type.
		 */
		B3D_EXPORT static Vector<HComponent> FindComponents(const HSceneObject& object, u32 typeId);

		/** Calculates how deep in the scene object hierarchy is the provided object. Zero means root. */
		B3D_EXPORT static u32 GetSceneObjectDepth(const HSceneObject& so);
	};

	/** Extended version of RTTIOperationContext for various operations performed on classes in the engine layer. */
	struct RTTIOperationEngineContext : RTTIOperationContext
	{
		/**
		 * By default deserialization will persist existing IDs for game objects. Setting this to false will generate brand new IDs on deserialization.
		 *
		 * e.g. When loading a scene or a prefab resource, we wish to persist the original IDs in its internal game object collection.
		 * But when instantiating a copy of a prefab in the scene, we want to to have new unique IDs.
		 */
		bool PreserveGameObjectIds = true; 
		bool IsGameObjectDeserializationActive = false;
		/** Determines should any newly deserialized game object should be initialized. See SceneObject::Initialize(). */
		bool InitializeNewGameObjects = false;
		TShared<GameObjectCollection> GameObjectCollection; /**< If deserializing game objects, collection to place them in. */

		ecs::Entity CurrentSceneObjectEntity = ecs::kNullEntity; /** Current scene object ECS entity for component deserialization. Set by SceneObjectRTTI, read by ComponentRTTI. */
		UnorderedMap<UUID, UUID> GameObjectIdRemapping; /**< If provided, game object IDs will be remapped to provided values. */

		/** Where the bytes of the last encoded StreamingData were written. Set by StreamingData, for Package::Save(). */
		TOptional<RTTIEncodedField> EncodedStreamingData;

		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const;
	};

	/** @} */
} // namespace b3d
