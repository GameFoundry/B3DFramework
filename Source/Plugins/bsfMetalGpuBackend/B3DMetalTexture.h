//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DMetalPrerequisites.h"
#include "B3DMetalGpuDevice.h"
#include "B3DMetalResource.h"
#include "GpuBackend/B3DGpuCommandBuffer.h"
#include "GpuBackend/B3DGpuVirtualMemory.h"
#include "Image/B3DTexture.h"
#include "Threading/B3DThreading.h"

namespace b3d
{
	namespace render
	{
		/** @addtogroup MetalGpuBackend
		 *  @{
		 */

		class MetalTexture;

		/** Descriptor used for initializing a MetalImage. */
		struct MetalImageCreateInformation
		{
			TextureType Type = TEX_TYPE_2D; /**< Type of the image. */
			PixelFormat Format = PF_UNKNOWN; /**< Engine pixel format of the image (used for aspect deduction). */
			u32 FaceCount = 1; /**< Number of faces (array slices; 6 per slice for cube maps). */
			u32 MipLevelCount = 1; /**< Number of mipmap levels per face. */
			TextureUsageFlags Usage; /**< Determines how the image will be used. */
			StringView DebugName; /**< Optional name of the resource, for debugging purposes. */
		};

		/** Wrapper around a Metal texture object that manages its usage and lifetime. */
		class MetalImage : public TMetalResource<IGpuImageResource>
		{
		public:
			/**
			 * @param	owner				Resource manager that keeps track of lifetime of this resource.
			 * @param	createInformation	Describes the image being wrapped.
			 * @param	texture				Native MTLTexture handle the wrapper takes ownership of.
			 * @param	allocation			Engine allocator span backing the image's memory, or an invalid allocation for
			 *								direct (non-sub-allocated) device allocations.
			 */
			MetalImage(MetalResourceManager* owner, const MetalImageCreateInformation& createInformation, id<MTLTexture> texture, const GpuAllocation& allocation);
			~MetalImage();

			/** Assigns a name to the image, primarily used for easier debugging. */
			void SetName(const StringView& name);

			/** Returns the internal handle to the Metal object. */
			id<MTLTexture> GetMetalHandle() const { return mTexture; }

			/**
			 * Returns a lazily-created @c MTLTexture view that reinterprets the storage with a
			 * different pixel format. Typical use is sampling the depth plane of a combined
			 * depth-stencil texture from a shader. Views are cached for the lifetime of the image
			 * and retire with it.
			 */
			id<MTLTexture> GetShaderReadView(MTLPixelFormat viewFormat);

			/**
			 * Returns a lazily-created @c MTLTexture view of @p surface, which must be resolved (see TextureProperties::ResolveSurface()).
			 * Returns the native texture itself when the view covers the entire resource with the resource's type. Views are cached for
			 * the lifetime of the image and retire with it.
			 *
			 * A view samples resident mip level @p residentMipLevel and coarser ones only, or only the last mip level of @p surface if
			 * @p residentMipLevel is past it. The level counts from the image's first mip level, not the view's. Levels at or below the first
			 * mip level of @p surface don't clamp. Clamping views need macOS 27 (see RSC_VIRTUAL_TEXTURES).
			 */
			id<MTLTexture> GetSubresourceView(const TextureSurface& surface, u32 residentMipLevel = 0);

			/** Returns true if the image is a MetalSparseImage, the placement sparse texture of a virtual texture. */
			bool IsSparse() const { return mIsSparse; }

		protected:
			bool mIsSparse = false;

		private:
			id<MTLTexture> mTexture = nullptr;
			GpuAllocation mAllocation;

			/** Lazily-created MTLPixelFormat -> view cache, used for depth-stencil / sRGB shader-read views. */
			UnorderedMap<u32, id<MTLTexture>> mShaderReadViews;

			/** Lazily-created subresource-range view cache, keyed by the packed explicit surface and resident mip level. */
			UnorderedMap<u64, id<MTLTexture>> mSubresourceViews;

			/**
			 * Guards concurrent GetShaderReadView calls from multiple worker fibers populating the
			 * cache for the same image. View construction stays inside the lock so two callers
			 * racing on a miss for the same format don't both pay the allocation cost (or leave two
			 * live views for the same key).
			 */
			mutable Mutex mViewCacheMutex;
		};

		/** Placement sparse texture of a virtual texture. It has no memory of its own, and page mappings map memory to its tiles. */
		class MetalSparseImage final : public MetalImage
		{
		public:
			/** See MetalImage::MetalImage(). @p pageLayout is the layout MetalGpuDevice::TryGetSparseTextureLayout() reads from @p texture. */
			MetalSparseImage(MetalResourceManager* owner, const MetalImageCreateInformation& createInformation, id<MTLTexture> texture, const GpuVirtualTextureLayout& pageLayout);

			/** Returns how pages map to the image's tiles. */
			const GpuVirtualTextureLayout& GetPageLayout() const { return mPageLayout; }

		private:
			GpuVirtualTextureLayout mPageLayout;
		};

		/** Metal implementation of a texture. */
		class MetalTexture : public Texture
		{
		public:
			MetalTexture(MetalGpuDevice& gpuDevice, const TextureCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags);
			~MetalTexture();

			void SetName(const StringView& name) override;
			GpuDevice& GetDevice() const override { return mGpuDevice; }
			GpuQueueMask GetUseMask(u32 mipLevel, u32 arrayLayer, GpuAccessFlags accessFlags = GpuAccessFlag::Read | GpuAccessFlag::Write) const override;
			u32 GetBoundCount(u32 subresourceIdx = 0) const override;
			u32 GetUseCount(u32 subresourceIdx = 0) const override;
			IGpuResource* GetGpuResource() const override { return mImage; }
			void Flush(u32 mipLevel, u32 arrayLayer) override;
			void Invalidate(u32 mipLevel, u32 arrayLayer) override;

			/** Gets the resource wrapping the Metal texture object. */
			MetalImage* GetMetalResource() const { return mImage; }

			/** Returns the underlying MTLTexture. May be nil if Initialize() failed or has not been called yet. */
			id<MTLTexture> GetMetalTexture() const;

			/** Returns a cached reinterpret view of the backing image (see MetalImage::GetShaderReadView), or nil when no image exists. */
			id<MTLTexture> GetShaderReadView(MTLPixelFormat viewFormat);

			/**
			 * Returns a cached view of @p surface of the backing image (see MetalImage::GetSubresourceView), as a storage view if @p isStorage
			 * is true, or nil when no image exists.
			 */
			id<MTLTexture> GetSubresourceView(const TextureSurface& surface, bool isStorage);

			/**
			 * Returns the view shaders sample @p surface through, or nil when no image exists. Views of a virtual texture clamp their minimum
			 * level of detail to the resident mip level, see GetResidentMipLevel().
			 */
			id<MTLTexture> GetSampledView(const TextureSurface& surface);

			/**
			 * Creates the descriptor of a native texture with @p properties on @p device. Logs an error and returns nil if the
			 * texture cannot be represented.
			 */
			static MTLTextureDescriptor* CreateDescriptor(id<MTLDevice> device, const TextureProperties& properties);

		protected:
			friend class MetalGpuDevice;
			friend class MetalImage;

			void Initialize() override;
			void RecreateInternalTexture() override;
			void SwapInternalTexture(Texture& other) override;
			GpuTextureMappedScope Map(u32 mipLevel, u32 arrayLayer, GpuMapOptions options) override;

		private:
			/**
			 * Creates a new image wrapper matching the current texture properties, and makes its memory the texture's current allocation.
			 * Returns null on failure.
			 */
			MetalImage* CreateImage();

			MetalGpuDevice& mGpuDevice;
			MetalImage* mImage = nullptr;
		};

		/** @} */
	} // namespace render
} // namespace b3d
