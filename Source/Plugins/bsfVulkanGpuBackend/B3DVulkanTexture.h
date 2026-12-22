//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DVulkanPrerequisites.h"
#include "B3DVulkanResource.h"
#include "B3DVulkanGpuDevice.h"
#include "Image/B3DTexture.h"

namespace b3d
{
	namespace render
	{
		/** @addtogroup Vulkan
		 *  @{
		 */

		/** Descriptor used for initializing a VulkanImage. */
		struct VulkanImageCreateInformation
		{
			VkImageCreateInfo CreateInfo{}; /**< Vulkan-level descriptor used to create the underlying VkImage. */
			VkImageLayout Layout = VK_IMAGE_LAYOUT_UNDEFINED; /**< Initial layout of the image. */
			TextureType Type = TEX_TYPE_2D; /**< Type of the image. */
			VkFormat Format = VK_FORMAT_UNDEFINED; /**< Pixel format of the image. */
			u32 FaceCount = 1; /**< Number of faces (array slices, or cube-map faces). */
			u32 DepthSliceCount = 1; /**< Number of depth slices (only relevant for 3D textures). */
			u32 MipLevelCount = 1; /**< Number of mipmap levels per face. */
			StringView DebugName; /**< Optional name of the resource, for debugging purposes. */
			TextureUsageFlags Usage; /** Determines how will the image be used. */
			bool OwnsImage = true; /**< If true, the wrapper releases the image and its memory on destruction. */
			bool IsShaderReadAllowed = true; /**< True if the image is allowed to be read in the shader. */
		};

		/** Wrapper around VkImageView. */
		struct VulkanImageView
		{
			VkImageView Handle = VK_NULL_HANDLE;
			VkImageViewType Type = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
		};

		class VulkanTexture;

		/** Wrapper around a Vulkan image object that manages its usage and lifetime. */
		class VulkanImage : public TVulkanResource<IGpuImageResource>
		{
		public:
			/**
			 * @param	owner					Resource manager that keeps track of lifetime of this resource.
			 * @param	createInformation		Describes the image being wrapped.
			 * @param	image					Internal Vulkan image handle that the wrapper takes ownership of (or refers to, if createInformation.OwnsImage is false).
			 * @param	allocation				Memory binding for this image, or a default-constructed VulkanAllocationResult for unowned 
			 *									wrappers (swapchain backbuffers etc.) whose memory is managed externally.
			 */
			VulkanImage(VulkanResourceManager* owner, const VulkanImageCreateInformation& createInformation, VkImage image, VulkanAllocationResult allocation);

			/**
			 * Wraps a sparse Vulkan image whose pages are mapped through the page mapping queue.
			 *
			 * @param	owner					Resource manager that keeps track of lifetime of this resource.
			 * @param	createInformation		Describes the image being wrapped.
			 * @param	image					Internal sparse Vulkan image handle the wrapper takes ownership of.
			 * @param	virtualLayout			How pages map to the image.
			 * @param	mipTailOffset			Opaque bind offset of the mip tail of the first array layer, or of the shared mip tail.
			 * @param	mipTailStride			Opaque bind stride between the mip tails of consecutive array layers. Unused with a shared mip tail.
			 */
			VulkanImage(VulkanResourceManager* owner, const VulkanImageCreateInformation& createInformation, VkImage image, const GpuVirtualTextureLayout& virtualLayout, VkDeviceSize mipTailOffset, VkDeviceSize mipTailStride);
			~VulkanImage();

			void Destroy() override;

			/** Returns the internal handle to the Vulkan object. */
			VkImage GetVulkanHandle() const { return mImage; }

			/** Assigns an name to the image, primarily used for easier debugging. */
			void SetName(const StringView& name);

			/** Returns true if the image can be read from a shader. If false, it may only be used as a framebuffer attachment. */
			bool IsShaderReadAllowed() const { return mIsShaderReadAllowed; }

			/** Returns true if the image stays in the general layout for all shader and transfer accesses, see VulkanTexture::UsesGeneralLayout(). */
			bool UsesGeneralLayout() const { return mUsesGeneralLayout; }

			/** Returns the layout shaders sample the image in, unless it is an attachment of the current render pass. */
			GpuImageLayout GetSampledLayout() const { return mUsesGeneralLayout ? GpuImageLayout::General : GpuImageLayout::ShaderReadOnly; }

			/** Returns the opaque bind offset of the mip tail of the first array layer, or of the shared mip tail. Zero for non-virtual images. */
			VkDeviceSize GetMipTailOffset() const { return mMipTailOffset; }

			/** Returns the opaque bind stride between consecutive array layers' mip tails. Unused with a shared mip tail or non-virtual images. */
			VkDeviceSize GetMipTailStride() const { return mMipTailStride; }

			/**
			 * Returns an image view that covers all faces and mip maps of the texture.
			 *
			 * @param[in]	isPartOfFramebuffer	Set to true if the view will be used as a framebuffer attachment. Ensures proper
			 *									attachment flags are set on the view.
			 */
			VulkanImageView GetView(bool isPartOfFramebuffer) const;

			/**
			 * Returns an image view that covers the specified faces and mip maps of the texture.
			 *
			 * @param[in]	surface				Surface that describes which faces and mip levels to retrieve the view for.
			 * @param[in]	isPartOfFramebuffer	Set to true if the view will be used as a framebuffer attachment. Ensures proper
			 *									attachment flags are set on the view.
			 */
			VulkanImageView GetView(const TextureSurface& surface, bool isPartOfFramebuffer) const;

			/**
			 * Returns an image view with a specific format.
			 *
			 * @param[in]	format				Format to view the texture pixels as.
			 * @param[in]	isPartOfFramebuffer	Set to true if the view will be used as a framebuffer attachment. Ensures proper
			 *									attachment flags are set on the view.
			 */
			VulkanImageView GetView(VkFormat format, bool isPartOfFramebuffer = false) const;

			/**
			 * Returns an image view that covers the specified faces and mip maps of the texture, with a specific format.
			 *
			 * @param[in]	format		Format to view the texture pixels as.
			 * @param[in]	surface		Surface that describes which faces and mip levels to retrieve the view for.
			 * @param[in]	isPartOfFrameBuffer	Set to true if the view will be used as a framebuffer attachment. Ensures proper
			 *							attachment flags are set on the view.
			 */
			VulkanImageView GetView(VkFormat format, const TextureSurface& surface, bool isPartOfFrameBuffer) const;

			/**
			 * Returns a sampled view of @p surface that samples resident mip level @p residentMipLevel and coarser ones only, or only the last mip
			 * level of @p surface if @p residentMipLevel is past it. The level counts from the image's first mip level, not the view's. Levels at
			 * or below the first mip level of @p surface don't clamp, and return GetView(). Needs VK_EXT_image_view_min_lod.
			 */
			VulkanImageView GetClampedView(const TextureSurface& surface, u32 residentMipLevel) const;

			/** Get aspect flags that represent the contents of this image. */
			VkImageAspectFlags GetAspectFlags() const;

			/** Returns a pointer to persistently mapped memory of the image, or null pointer if the image is not mappable. */
			void* GetMappedMemory() const { return mMappedMemory; }

			/**
			 * Returns a pointer to internal image memory for the specified sub-resource. Must be followed by Unmap(). Caller
			 * must ensure the image was created in CPU readable memory, and that image isn't currently being written to by the
			 * GPU.
			 *
			 * @param	mipLevel				Index of the mip level to map.
			 * @param	arrayLayer					Index of the array layer to map.
			 * @param	output					Output object containing the pointer to the sub-resource data.
			 * @param	isInvalidateRequired	Ensures any GPU writes are made visible to the CPU before mapping. This is required for image
			 *									allocated in non-coherent memory and will be ignored for ones allocated in coherent memory.
			 */
			void Map(u32 mipLevel, u32 arrayLayer, PixelData& output, bool isInvalidateRequired = false) const;

			/**
			 * Returns a pointer to internal image memory for the entire resource. Must be followed by Unmap(). Caller
			 * must ensure the image was created in CPU readable memory, and that image isn't currently being written to by the
			 * GPU.
			 *
			 * @param	offset					Offset into the allocation which to map from, in bytes.
			 * @param	size					Amount of bytes to map, starting with @p offset.
			 * @param	isInvalidateRequired	Ensures any GPU writes are made visible to the CPU before mapping. This is required for buffers
			 *									allocated in non-coherent memory and will be ignored for ones allocated in coherent memory.
			 */
			u8* Map(VkDeviceSize offset, VkDeviceSize size, bool isInvalidateRequired = false) const;

			/**
			 * Unmaps a buffer previously mapped with map().
			 *
			 * @param	isFlushRequired			Ensures any CPU writes are made visible to the GPU after unmapping. This is required for buffers
			 *									allocated in non-coherent memory and will be ignored for ones allocated in coherent memory.
			 */
			void Unmap(bool isFlushRequired = false);

			/** Flushes any CPU writes to the buffer to make them visible to the GPU. Only relevant for non-coherent memory. */
			void Flush(VkDeviceSize offset, VkDeviceSize size);

			/** Invalidates any GPU writes to the buffer to make them visible to the CPU. Only relevant for non-coherent memory. */
			void Invalidate(VkDeviceSize offset, VkDeviceSize size);

			/** Returns the subresource layout (pitch values in bytes) for a specific image subresource. */
			VkSubresourceLayout GetSubresourceLayout(u32 face, u32 mipLevel) const;

			/** Applies row and slice pitch from a VkSubresourceLayout to a PixelData object. */
			static void ApplyRowAndSlicePitch(const VkSubresourceLayout& layout, PixelData& pixelData);

		private:
			/**
			 * Creates a new view of the provided part (or entirety) of surface, and adds it to the view cache. A non-zero @p residentMipLevel
			 * clamps its minimum level of detail, see GetClampedView().
			 */
			VulkanImageView CreateView(const TextureSurface& surface, VkFormat format, VkImageAspectFlags aspectMask, bool isPartOfFramebuffer, u32 residentMipLevel) const;

			/**
			 * Resolves @p surface in place (see TextureProperties::ResolveSurface()), as a sampled view. Framebuffer attachments, if
			 * @p isPartOfFramebuffer is true, are 2D views or 2D arrays, of the depth slices of 3D textures. Returns @p surface, for convenience.
			 */
			const TextureSurface& CalculateExplicitSurface(TextureSurface& surface, bool isPartOfFramebuffer) const;

			/** Contains information about view for a specific surface(s) of this image. */
			struct ImageViewInformation
			{
				TextureSurface Surface;
				bool IsPartOfFramebuffer = false;
				VulkanImageView View;
				VkFormat Format = VK_FORMAT_UNDEFINED;
				u32 ResidentMipLevel = 0; /**< Zero unless GetClampedView() created the view. */
			};

			VkImage mImage;
			VulkanAllocationResult mAllocation;
			VulkanImageView mMainView;
			VulkanImageView mFramebufferMainView;
			TextureUsageFlags mUsage;
			bool mUsesGeneralLayout = false;
			void* mMappedMemory = nullptr;
			bool mOwnsImage;
			bool mIsShaderReadAllowed = true;
			VkDeviceSize mMipTailOffset = 0;
			VkDeviceSize mMipTailStride = 0;

			u32 mDepthSliceCount;
			TextureType mTextureType;

			mutable VkImageViewCreateInfo mImageViewCI;

			// TODO: Consider cleaning this up, especially for virtual textures each resident mip adds a new view
			mutable Vector<ImageViewInformation> mImageInfos;

			mutable VkDeviceSize mMappedOffset = 0;
			mutable VkDeviceSize mMappedSize = 0;
			mutable Mutex mViewsMutex;
		};

		/** Native image description derived from a texture's properties. */
		struct VulkanTextureDescription
		{
			/**
			 * Image create information, with the format resolved from InternalFormat. pQueueFamilyIndices points to the device's
			 * queue family list (VulkanGpuDevice::GetQueueFamilies()), if concurrent sharing is used.
			 */
			VkImageCreateInfo CreateInfo{};

			PixelFormat InternalFormat = PF_UNKNOWN; /**< Closest pixel format supported by the device. */
			VulkanMemoryFlags MemoryFlags; /**< Flags that choose the memory type of the image. */
			bool DirectlyMappable = false; /**< True if the image uses linear tiling, and can be mapped by the CPU. */
			bool SupportsGPUWrites = false; /**< True if the GPU can write to the image. */
			bool UsesGeneralLayout = false; /**< True if the image stays in the general layout. */
		};

		/**	Vulkan implementation of a texture. */
		class VulkanTexture : public Texture
		{
		public:
			~VulkanTexture();

			/** Gets the resource wrapping the Vulkan image object. */
			VulkanImage* GetVulkanResource() const { return mImage; }

			/** Returns true if the buffer can be mapped by directly by the CPU. */
			bool IsDirectlyMappable() const { return mDirectlyMappable; }

			/** Returns true if the image stays in the general layout for all shader and transfer accesses, rather than transitioning between access-specific layouts. */
			bool UsesGeneralLayout() const { return mUsesGeneralLayout; }

			/**
			 * Returns the view shaders sample @p surface through. Views of a virtual texture clamp their minimum level of detail to the resident
			 * mip level, see GetResidentMipLevel().
			 */
			VulkanImageView GetSampledView(const TextureSurface& surface) const;

			void SetName(const StringView& name) override;
			PixelFormat GetSupportedFormat() const override { return mInternalFormat; }
			GpuTextureMappedScope Map(u32 mipLevel, u32 arrayLayer, GpuMapOptions options) override;
			GpuDevice& GetDevice() const override { return mGpuDevice; }
			GpuQueueMask GetUseMask(u32 mipLevel, u32 arrayLayer, GpuAccessFlags accessFlags) const override;
			u32 GetBoundCount(u32 subresourceIdx = 0) const override;
			u32 GetUseCount(u32 subresourceIdx = 0) const override;
			IGpuResource* GetGpuResource() const override { return mImage; }
			void Flush(u32 mipLevel, u32 arrayLayer) override;
			void Invalidate(u32 mipLevel, u32 arrayLayer) override;
			void RecreateInternalTexture() override;
			void SwapInternalTexture(Texture& other) override;

			/** Builds the native image description of a texture with properties @p properties, on device @p device. */
			static void BuildVulkanDescription(const VulkanGpuDevice& device, const TextureProperties& properties, VulkanTextureDescription& outDescription);

			/**
			 * Returns the format of the native image of a texture with properties @p properties, on device @p device. Differs from the
			 * requested format when the device does not support it.
			 */
			static PixelFormat GetInternalFormat(const VulkanGpuDevice& device, const TextureProperties& properties);

		protected:
			friend class VulkanGpuDevice;
			friend class VulkanImage;

			/** Returns true if a texture with properties @p properties gets a linearly tiled image, which the CPU maps directly. */
			static bool UsesLinearTiling(const TextureProperties& properties);

			VulkanTexture(VulkanGpuDevice& gpuDevice, const TextureCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags);

			void Initialize() override;

		private:
			/** Creates a new image at the texture's allocation, matching the current properties, and makes its memory the texture's current allocation. */
			VulkanImage* CreateImage();

			/**
			 * Builds a VulkanImageCreateInformation reflecting this texture's current shape (CreateInfo, Layout,
			 * Type, Format, etc.). 
			 */
			VulkanImageCreateInformation BuildImageCreateInformation() const;

			VulkanGpuDevice& mGpuDevice;
			VulkanImage* mImage = nullptr;
			PixelFormat mInternalFormat = PF_UNKNOWN;

			VkImageCreateInfo mImageCreateInformation;
			bool mDirectlyMappable : 1;
			bool mSupportsGPUWrites : 1;
			bool mUsesGeneralLayout : 1;
		};

		/** @} */
	} // namespace render
} // namespace b3d
