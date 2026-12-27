//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Reflection/B3DIReflectable.h"
#include "CoreObject/B3DCoreObject.h"
#include "Material/B3DShaderVariation.h"
#include "Material/B3DPass.h"
#include "String/B3DStringID.h"

namespace b3d
{
	/** @addtogroup Material-Internal
	 *  @{
	 */

	/** Flags that signal which part of ShaderVariation changed. */
	enum class ShaderVariationDirtyFlag
	{
		Parent = 1 << 0,
		Passes = 1 << 1
	};

	using ShaderVariationDirtyFlags = Flags<ShaderVariationDirtyFlag, u32>;
	B3D_FLAGS_OPERATORS(ShaderVariationDirtyFlags)

	/** Data that may be passed to Variation on creation to initialize it with precompiled set of passes (rather than requiring on-demand compilation). */
	template<bool IsRenderProxy>
	struct TPrecompiledVariationPasses
	{
		using PassType = CoreVariantType<Pass, IsRenderProxy>;

		TPrecompiledVariationPasses(const TInlineArray<TShared<PassType>, 1>& precompiledPasses = {})
			: PrecompiledPasses(precompiledPasses)
		{ }

		TInlineArray<TShared<PassType>, 1> PrecompiledPasses;
	};

	using PrecompiledVariationPasses = TPrecompiledVariationPasses<false>;
	namespace render { using PrecompiledVariationPasses = TPrecompiledVariationPasses<true>; }

	class PrecompiledVariationDataRTTI;

	/**
	 * Serializable snapshot of a compiled shader variation, holding only the shared compiled pass data
	 * (and the variation's language/parameters). Used to cache a variation once and reconstruct later.
	 */
	struct PrecompiledVariationData : IReflectable
	{
		PrecompiledVariationData() = default;

		/** Shading language the passes were compiled for. */
		String Language;

		/** Variation parameters (preprocessor defines) the passes were compiled with. */
		ShaderVariationParameters VariationParameters;

		/** Compiled pass descriptions, including the GPU program bytecode. */
		TInlineArray<PassInformation, 1> Passes;

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		friend class PrecompiledVariationDataRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** Base class that is used for implementing both main and render thread versions of Variation. */
	class VariationBase
	{
	public:
		B3D_EXPORT VariationBase(const String& language, const ShaderVariationParameters& variationParameters);
		virtual ~VariationBase() = default;

		/**	Checks if this variation is supported based on current render and other systems. */
		B3D_EXPORT bool IsSupported() const;

		/** Returns a set of preprocessor defines used for compiling this particular variation. */
		const ShaderVariationParameters& GetVariationParameters() const { return mVariationParameters; }

	protected:
		/** Marks the contents as dirty, causing it to sync with the render thread object. */
		virtual void MarkRenderProxyDirty(ShaderVariationDirtyFlags flags) {}

		/** @copydoc CoreObject::SyncToRenderProxy */
		virtual void SyncToRenderProxy() {}

		String mLanguage;
		ShaderVariationParameters mVariationParameters;
	};

	/** Templated class that is used for implementing both main and render thread versions of Variation. */
	template <bool IsRenderProxy>
	class TVariation : public VariationBase
	{
	public:
		using PassType = CoreVariantType<Pass, IsRenderProxy>;
		using ShaderType = CoreVariantType<Shader, IsRenderProxy>;
		using VariationType = CoreVariantType<Variation, IsRenderProxy>;

		B3D_EXPORT TVariation();
		B3D_EXPORT TVariation(const WeakSPtr<ShaderType>& owner, const String& language, const ShaderVariationParameters& variationParameters, const TOptional<TPrecompiledVariationPasses<IsRenderProxy>>& precompiledData);
		virtual ~TVariation() = default;

		/**	Returns a pass with the specified index. */
		B3D_EXPORT TShared<PassType> GetPass(u32 passIndex) const;

		/**	Returns total number of passes. */
		B3D_EXPORT u32 GetPassCount() const;

		/** Compiles the variation in case it was not initialized with precompiled data. */
		B3D_EXPORT TAsyncOp<bool> Compile();

		/** Returns true if the variation has been fully compiled. */
		bool IsCompiled() const { return mIsCompiled; }

		/**
		 * @name Internal
		 * @{
		 */

		/** Assigns a set of compiled passes to the variation. This should be called only when a variation has not been initialized with precompiled pass data, and compilation for the variation finished. */
		B3D_EXPORT void SetCompiledPassData(TInlineArray<TShared<PassType>, 1> compiledPasses);

		/** Captures the compiled pass data of this variation into a serializable snapshot that can be cached and reconstructed later. */
		B3D_EXPORT TShared<PrecompiledVariationData> GetPrecompiledData() const;

		/** Sets the shader that owns this variation. */
		B3D_EXPORT void SetOwner(const WeakSPtr<ShaderType>& owner);

		/** @} */

	protected:
		/** Returns a reference to itself using the most derived type. */
		virtual TShared<VariationType> GetSelf() = 0;

		WeakSPtr<ShaderType> mOwner;
		TInlineArray<TShared<PassType>, 1> mPasses;
		bool mHasPassData = false;
		bool mIsCompiled = false;
	};

	/** @} */

	/** @addtogroup Material
	 *  @{
	 */

	/**
	 * Variation is a set of shading passes bindable to the GPU pipeline. Each shader has at least one variation, but many have multiple.
	 * Each variation is typically compiled with different set of preprocessor defines enabling or disabling specific features of the shader.
	 * A shader may also have multiple variations for different rendering backends (e.g. DirectX, OpenGL, Vulkan, etc.).
	 */
	class Variation : public IReflectable, public CoreObject, public TVariation<false>
	{
	public:
		B3D_EXPORT Variation(const WeakSPtr<Shader>& owner, const String& language, const ShaderVariationParameters& variationParameters, const TOptional<PrecompiledVariationPasses>& precompiledData);

		/**
		 * Creates a new variation.
		 *
		 * @param owner					Shader that owns the variation.
		 * @param language				Shading language used by the variation. The engine will not use this variation unless this language is supported by the render backend.
		 * @param variationParameters	Variation parameters used for compiling this variation.
		 * @param precompiledData		Optional set of precompiled variation data. If not provided, you must manually call Compile() on the variation before use.
		 * @return						Newly creted variation.
		 */
		B3D_EXPORT static TShared<Variation> Create(const WeakSPtr<Shader>& owner, const String& language, const ShaderVariationParameters& variationParameters, const TOptional<PrecompiledVariationPasses>& precompiledData = {});

	protected:
		B3D_EXPORT TShared<render::RenderProxy> CreateRenderProxy() const override;
		B3D_EXPORT void GetCoreDependencies(Vector<CoreObject*>& dependencies) override;
		B3D_EXPORT void MarkRenderProxyDirty(ShaderVariationDirtyFlags flags) override;
		B3D_EXPORT RenderProxySyncPacket* CreateRenderProxySyncPacket(FrameAllocator& allocator, u32 flags) override;
		B3D_EXPORT void SyncToRenderProxy() override;

		TShared<Variation> GetSelf() override { return std::static_pointer_cast<Variation>(GetShared()); }

		/**	Creates a new variation but doesn't initialize it. */
		B3D_EXPORT static TShared<Variation> CreateEmpty();

	private:
		struct SyncPacket;
		friend class render::Variation;

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/

		/** Serialization only constructor. */
		Variation();

	public:
		friend class VariationRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** @} */

	class VariationRenderProxyRTTI;

	namespace render
	{
		/** @addtogroup Material-Internal
		 *  @{
		 */

		/** Render thread version of b3d::Variation. */
		class Variation : public IReflectable, public RenderProxy, public TVariation<true>
		{
		public:
			B3D_EXPORT Variation(const WeakSPtr<Shader>& owner, const String& language, const ShaderVariationParameters& variationParameters, const TOptional<PrecompiledVariationPasses>& precompiledData);

			/** @copydoc b3d::Variation::Create(const WeakSPtr<Shader>&, const String&, const ShaderVariationParameters&, const Optional<PrecompiledVariationPasses>&) */
			B3D_EXPORT static TShared<Variation> Create(const WeakSPtr<Shader>& owner, const String& language, const ShaderVariationParameters& variationParameters, const TOptional<PrecompiledVariationPasses>& precompiledData = {});

			/**	Creates a new empty variation. */
			B3D_EXPORT static TShared<Variation> CreateEmpty();

		protected:
			friend class b3d::Variation;

			B3D_EXPORT void SyncFromCoreObject(const CoreSyncData& data, FrameAllocator& allocator) override;
			TShared<Variation> GetSelf() override { return std::static_pointer_cast<Variation>(GetShared()); }

		private:
			/************************************************************************/
			/* 								RTTI		                     		*/
			/************************************************************************/

			/** Serialization only constructor. */
			Variation();

		public:
			friend class b3d::VariationRenderProxyRTTI;
			B3D_EXPORT static RTTIType* GetRttiStatic();
			B3D_EXPORT RTTIType* GetRtti() const override;
		};

		/** @} */
	} // namespace render
} // namespace b3d
