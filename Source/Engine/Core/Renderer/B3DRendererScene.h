//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "B3DRendererId.h"
#include "B3DRendererExtension.h"
#include "CoreObject/B3DCoreObject.h"
#include "CoreObject/B3DRenderProxy.h"
#include "ECS/B3DEntity.h"

namespace b3d
{
	class DecalObjectStorageBase;
	class FrameAllocator;
	class LightObjectStorageBase;
	class ParticleSystemObjectStorageBase;
	class ReflectionProbeObjectStorageBase;
	class RenderableObjectStorageBase;

	namespace ecs { class Registry; }
	namespace render
	{
		class RendererScene;
	}

	/** @addtogroup Renderer-Internal
	 *  @{
	 */

	/** Frame-allocated data produced by RendererScene::SyncRead, consumed by render::RendererScene::SyncWrite. */
	struct RendererSceneSyncData
	{
		void* RenderableBatchData = nullptr;
		void* LightBatchData = nullptr;
		void* DecalBatchData = nullptr;
		void* ParticleSystemBatchData = nullptr;
		void* ReflectionProbeBatchData = nullptr;
	};

	/** @} */

	/** @addtogroup Renderer
	 *  @{
	 */

	/** Contains information about the scene (e.g. renderables, lights, cameras) required by the renderer. */
	class RendererScene : public CoreObject
	{
	public:
		B3D_EXPORT ~RendererScene() override;

		/** Creates a new renderer scene. */
		B3D_EXPORT static TShared<RendererScene> Create();

		/** Allocates a persistent render object ID for a renderable and adds the ecs::RenderableId fragment. */
		B3D_EXPORT RendererId AllocateRenderableId(ecs::Registry& registry, ecs::Entity entity);

		/** Removes the ecs::RenderableId fragment and deallocates the persistent render object ID. */
		B3D_EXPORT void DeallocateRenderableId(ecs::Registry& registry, ecs::Entity entity);

		/** Allocates a persistent render object ID for a light and adds the ecs::LightId fragment. */
		B3D_EXPORT RendererId AllocateLightId(ecs::Registry& registry, ecs::Entity entity);

		/** Removes the ecs::LightId fragment and deallocates the persistent render object ID. */
		B3D_EXPORT void DeallocateLightId(ecs::Registry& registry, ecs::Entity entity);

		/** Allocates a persistent render object ID for a decal and adds the ecs::DecalId fragment. */
		B3D_EXPORT RendererId AllocateDecalId(ecs::Registry& registry, ecs::Entity entity);

		/** Removes the ecs::DecalId fragment and deallocates the persistent render object ID. */
		B3D_EXPORT void DeallocateDecalId(ecs::Registry& registry, ecs::Entity entity);

		/** Allocates a persistent render object ID for a particle system and adds the ecs::ParticleSystemId fragment. */
		B3D_EXPORT RendererId AllocateParticleSystemId(ecs::Registry& registry, ecs::Entity entity);

		/** Removes the ecs::ParticleSystemId fragment and deallocates the persistent render object ID. */
		B3D_EXPORT void DeallocateParticleSystemId(ecs::Registry& registry, ecs::Entity entity);

		/** Allocates a persistent render object ID for a reflection probe and adds the ecs::ReflectionProbeId fragment. */
		B3D_EXPORT RendererId AllocateReflectionProbeId(ecs::Registry& registry, ecs::Entity entity);

		/** Removes the ecs::ReflectionProbeId fragment and deallocates the persistent render object ID. */
		B3D_EXPORT void DeallocateReflectionProbeId(ecs::Registry& registry, ecs::Entity entity);

		/** Returns the reflection probe object storage for this scene. */
		const TShared<ReflectionProbeObjectStorageBase>& GetReflectionProbeStorage() const { return mReflectionProbeStorage; }

		/**
		 * Sets the owning SceneInstance and subscribes to OnWillRemove events for automatic cleanup
		 * of renderer IDs and dirty tags when data fragments are removed from entities.
		 */
		B3D_EXPORT void SetOwner(const TShared<SceneInstance>& scene);

		/**
		 * Reads dirty ECS data on the main thread and posts a command to write the changes to the render thread,
		 * for all RenderableObjectStorage objects.
		 */
		B3D_EXPORT void SyncToRenderThread(ecs::Registry& registry, FrameAllocator& allocator);

	protected:
		B3D_EXPORT void Initialize() override;
		B3D_EXPORT TShared<render::RenderProxy> CreateRenderProxy() const override;

		/**
		 * Reads dirty ECS data for all sync handlers in this scene into a frame-allocated RendererSceneSyncData.
		 * Returns nullptr if no data is dirty.
		 */
		B3D_EXPORT RendererSceneSyncData* SyncRead(ecs::Registry& registry, FrameAllocator& allocator);
	private:
		WeakSPtr<SceneInstance> mOwner;

		TShared<DecalObjectStorageBase> mDecalStorage;
		TShared<RenderableObjectStorageBase> mRenderableStorage;
		TShared<LightObjectStorageBase> mLightStorage;
		TShared<ParticleSystemObjectStorageBase> mParticleSystemStorage;
		TShared<ReflectionProbeObjectStorageBase> mReflectionProbeStorage;

		THEvent<ThreadUnsafe> mLightRemovedHandle;
		THEvent<ThreadUnsafe> mRenderableRemovedHandle;
		THEvent<ThreadUnsafe> mDecalRemovedHandle;
		THEvent<ThreadUnsafe> mParticleSystemRemovedHandle;
		THEvent<ThreadUnsafe> mReflectionProbeRemovedHandle;
	};

	/** @} */

	namespace render
	{
		/** @addtogroup Renderer
		 *  @{
		 */

		/** Contains information about the scene (e.g. renderables, lights, cameras) required by the renderer. */
		class RendererScene : public RenderProxy
		{
		public:
			virtual ~RendererScene() = default;

			RendererScene(const RendererScene&) = delete;
			RendererScene& operator=(const RendererScene&) = delete;

		protected:
			RendererScene() = default;

		public:
			/** Returns the renderable object storage for this scene. */
			const TShared<RenderableObjectStorageBase>& GetRenderableStorage() const { return mRenderableStorage; }

			/** Returns the light object storage for this scene. */
			const TShared<LightObjectStorageBase>& GetLightStorage() const { return mLightStorage; }

			/** Returns the decal object storage for this scene. */
			const TShared<DecalObjectStorageBase>& GetDecalStorage() const { return mDecalStorage; }

			/** Returns the particle system object storage for this scene. */
			const TShared<ParticleSystemObjectStorageBase>& GetParticleSystemStorage() const { return mParticleSystemStorage; }

			/** Returns the reflection probe object storage for this scene. */
			const TShared<ReflectionProbeObjectStorageBase>& GetReflectionProbeStorage() const { return mReflectionProbeStorage; }

			/** Applies sync data from SyncRead to render-thread representations and frees frame-allocated memory. */
			B3D_EXPORT void SyncWrite(RendererSceneSyncData& batchData, FrameAllocator& allocator);

			/** Registers a new camera in the scene. */
			virtual void RegisterCamera(Camera* camera) = 0;

			/** Updates information about a previously registered camera. */
			virtual void UpdateCamera(Camera* camera, u32 updateFlag) = 0;

			/** Removes a camera from the scene. */
			virtual void UnregisterCamera(Camera* camera) = 0;

			/** Registers a new light probe volume in the scene. */
			virtual void RegisterLightProbeVolume(LightProbeVolume* volume) = 0;

			/** Updates information about a previously registered light probe volume. */
			virtual void UpdateLightProbeVolume(LightProbeVolume* volume) = 0;

			/** Removes a light probe volume from the scene. */
			virtual void UnregisterLightProbeVolume(LightProbeVolume* volume) = 0;

			/** Registers a new sky texture in the scene. */
			virtual void RegisterSkybox(Skybox* skybox) = 0;

			/** Removes a skybox from the scene. */
			virtual void UnregisterSkybox(Skybox* skybox) = 0;

			/**
			 * Registers an extension object that will be called every frame, for view in this scene. Allows external code to perform
			 * custom rendering interleaved with the renderer's output.
			 */
			void AddExtension(RendererExtension* extension) { mRendererExtensions.insert(extension); mCombinedRendererExtensionsDirty = true; }

			/** Unregisters an extension registered with AddRendererExtension(). */
			void RemoveExtension(RendererExtension* extension) { mRendererExtensions.erase(extension); mCombinedRendererExtensionsDirty = true; }

			/**
			 * Updates the combined extension list if required. Combined extension list contains extensions specific to the scene and global renderer ones. This will rebuild
			 * the internal list if the per-scene extensions have changed since the last call, or if @p forceUpdate is true. @p forceUpdate should be true if @p globalRendererExtensions
			 * has changed since the last time this method was called.
			 */
			B3D_EXPORT void UpdateCombinedRendererExtensionsIfNeeded(const Set<RendererExtension*, RendererExtension::SortFunction>& globalRendererExtensions, bool forceUpdate = false);

			/**
			 * Returns a list of renderer extensions that includes both the global renderer extensions, and the per-scene extensions.
			 * Make sure to call UpdateCombinedRendererExtensionsIfNeeded() before this method, if extension list has been modified.
			 */
			const Set<RendererExtension*, RendererExtension::SortFunction>& GetCombinedRendererExtensions() const { return mCombinedRendererExtensions; }

		protected:
			TShared<DecalObjectStorageBase> mDecalStorage;
			TShared<RenderableObjectStorageBase> mRenderableStorage;
			TShared<LightObjectStorageBase> mLightStorage;
			TShared<ParticleSystemObjectStorageBase> mParticleSystemStorage;
			TShared<ReflectionProbeObjectStorageBase> mReflectionProbeStorage;

			Set<RendererExtension*, RendererExtension::SortFunction> mRendererExtensions;
			Set<RendererExtension*, RendererExtension::SortFunction> mCombinedRendererExtensions; /**< Transient set of per-scene and global renderer extensions. */
			bool mCombinedRendererExtensionsDirty = true;
		};

		/** @} */
	} // namespace render
} // namespace b3d
