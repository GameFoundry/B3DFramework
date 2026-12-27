//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Scene/B3DComponent.h"
#include "CoreObject/B3DCoreObject.h"

namespace b3d
{
	namespace render
	{
		class RendererTask;
	}

	/** @addtogroup Rendering-Internal
	 *  @{
	 */

	/** Templated base class for both render and main thread implementations of a skybox. */
	template <bool IsRenderProxy>
	class TSkybox : public CoreVariantType<CoreObject, IsRenderProxy>
	{
	public:
		using TextureType = CoreVariantHandleType<Texture, IsRenderProxy>;
		using Super = CoreVariantType<CoreObject, IsRenderProxy>;

		TSkybox() = default;
		virtual ~TSkybox() = default;

		/**
		 * Brightness multiplier that will be applied to skybox values before they're being used. Allows you to make the
		 * skybox more or less bright. Equal to one by default.
		 */
		B3D_SCRIPT_EXPORT(ExportName(Brightness), Property(Setter))
		void SetBrightness(float brightness)
		{
			mBrightness = brightness;
			MarkRenderProxyDataDirty();
		}

		/** @copydoc SetBrightness */
		B3D_SCRIPT_EXPORT(ExportName(Brightness), Property(Getter))
		float GetBrightness() const { return mBrightness; }

		/**
		 * Determines an environment map to use for sampling skybox radiance. Must be a cube-map texture, and should ideally
		 * contain HDR data.
		 */
		B3D_SCRIPT_EXPORT(ExportName(Texture), Property(Getter))
		TextureType GetTexture() const { return mTexture; }

	protected:
		/** @copydoc CoreObject::MarkRenderProxyDataDirty */
		B3D_EXPORT void MarkRenderProxyDataDirty(ComponentDirtyFlag flag = ComponentDirtyFlag::Everything);

		TextureType mTexture;
		float mBrightness = 1.0f; /**< Multiplier to apply to evaluated skybox values before using them. */
	};

	/** @} */

	/** @addtogroup Rendering
	 *  @{
	 */

	/** Allows you to specify an environment map to use for sampling radiance of the sky. */
	class B3D_SCRIPT_EXPORT(DocumentationGroup(Rendering)) Skybox : public Component, public TSkybox<false>
	{
	public:
		B3D_EXPORT Skybox(const HSceneObject& parent);

		/** @copydoc TSkybox::GetTexture */
		B3D_SCRIPT_EXPORT(ExportName(Texture), Property(Setter))
		B3D_EXPORT void SetTexture(const HTexture& texture);

	protected:
		friend class render::Skybox;
		struct SyncPacket;

		/**
		 * Filters the skybox radiance texture, generating filtered radiance (for reflections) and irradiance. Should be
		 * called any time the skybox texture changes.
		 */
		B3D_EXPORT void FilterTexture();

		B3D_EXPORT TShared<render::RenderProxy> CreateRenderProxy() const override;
		B3D_EXPORT RenderProxySyncPacket* CreateRenderProxySyncPacket(FrameAllocator& allocator, u32 flags) override;

		TShared<Texture> mFilteredRadiance;
		TShared<Texture> mIrradiance;
		TShared<render::RendererTask> mRendererTask;

		/************************************************************************/
		/* 						COMPONENT OVERRIDES                      		*/
		/************************************************************************/
	protected:
		friend class SceneObject;

		B3D_EXPORT void Initialize() override;
		B3D_EXPORT void OnCreated() override;
		B3D_EXPORT void OnEnabled() override;
		B3D_EXPORT void OnDisabled() override;
		B3D_EXPORT void OnDestroyed() override;

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class SkyboxRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;

	protected:
		B3D_EXPORT Skybox(); // Serialization only
	};

	/** @} */

	/** @addtogroup Renderer
	 *  @{
	 */

	namespace render
	{
		/** Render thread counterpart of a b3d::Skybox */
		class Skybox : public TSkybox<true>
		{
		public:
			B3D_EXPORT ~Skybox();

			/**
			 * Returns a texture containing filtered version of the radiance texture used for reflections. This might not
			 * be available if it hasn't been generated yet.
			 */
			TShared<Texture> GetFilteredRadiance() const { return mFilteredRadiance; }

			/**
			 * Returns a texture containing sky irradiance. This might not be available if it hasn't been generated yet.
			 */
			TShared<Texture> GetIrradiance() const { return mIrradiance; }

		protected:
			friend class b3d::Skybox;

			B3D_EXPORT Skybox(const TShared<SceneInstance>& scene, const TShared<Texture>& radiance, const TShared<Texture>& filteredRadiance, const TShared<Texture>& irradiance);

			B3D_EXPORT void Initialize() override;
			B3D_EXPORT void SyncFromCoreObject(const CoreSyncData& data, FrameAllocator& allocator) override;

			TShared<Texture> mFilteredRadiance;
			TShared<Texture> mIrradiance;
			bool mActive = true;
			TShared<SceneInstance> mSceneInstance;
		};
	} // namespace render

	/** @} */
} // namespace b3d
