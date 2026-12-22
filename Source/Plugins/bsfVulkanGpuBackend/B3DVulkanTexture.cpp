//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DVulkanTexture.h"
#include "B3DVulkanGpuDevice.h"
#include "B3DVulkanFramebuffer.h"
#include "B3DVulkanGpuBackend.h"
#include "B3DVulkanUtility.h"
#include "B3DVulkanGpuBuffer.h"
#include "B3DVulkanGpuCommandBuffer.h"
#include "CoreObject/B3DRenderThread.h"
#include "Profiling/B3DRenderStats.h"
#include "Math/B3DMath.h"
#include "GpuBackend/B3DGpuBackendUtility.h"

using namespace b3d;
using namespace b3d::render;

namespace
{
	/** Determines the full aspect flags for a texture with the provided @p usage and @p format. */
	GpuTextureAspectFlags GetFullAspectFlags(TextureUsageFlags usage, VkFormat format)
	{
		if(usage.IsSet(TextureUsageFlag::DepthStencil))
		{
			const bool hasStencil = format == VK_FORMAT_D16_UNORM_S8_UINT ||
				format == VK_FORMAT_D24_UNORM_S8_UINT ||
				format == VK_FORMAT_D32_SFLOAT_S8_UINT;

			return hasStencil ? (GpuTextureAspectFlag::Depth | GpuTextureAspectFlag::Stencil) : GpuTextureAspectFlags(GpuTextureAspectFlag::Depth);
		}

		return GpuTextureAspectFlag::Color;
	}

	/**
	 * Returns true if images with @p usage stay in the general layout on @p device. Storage images are accessed in the general layout, and
	 * keeping CPU-accessible images in it lets them be mapped without a transition. Sampleable-only images stay in it where it is as fast as
	 * the other layouts, so a queue can copy from them while other queues sample them.
	 */
	bool IsGeneralLayoutUsage(const VulkanGpuDevice& device, TextureUsageFlags usage)
	{
		if(usage.IsSetAny(TextureUsageFlag::AllowUnorderedAccessOnTheGPU | TextureUsageFlag::StoreOnCPUWithGPUAccess))
			return true;

		return device.GetFeatures().SupportsUnifiedImageLayouts() && GpuBackendUtility::IsSampleableOnly(usage);
	}

	/** Returns the Vulkan image view type of a texture view of @p viewType. */
	VkImageViewType GetImageViewType(TextureViewType viewType)
	{
		switch(viewType)
		{
		case TextureViewType::Texture1D:
			return VK_IMAGE_VIEW_TYPE_1D;
		case TextureViewType::Texture1DArray:
			return VK_IMAGE_VIEW_TYPE_1D_ARRAY;
		case TextureViewType::Texture2DArray:
			return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
		case TextureViewType::Texture3D:
			return VK_IMAGE_VIEW_TYPE_3D;
		case TextureViewType::TextureCube:
			return VK_IMAGE_VIEW_TYPE_CUBE;
		case TextureViewType::TextureCubeArray:
			return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
		case TextureViewType::Texture2D:
		default:
			return VK_IMAGE_VIEW_TYPE_2D;
		}
	}

	/**
	 * Returns how the pages of a virtual texture with @p properties map to its sparse image, or false if @p device can't create the texture
	 * as virtual.
	 */
	bool TryGetSparseImageLayout(const VulkanGpuDevice& device, const TextureProperties& properties, GpuVirtualTextureLayout& outLayout, VkDeviceSize& outMipTailOffset, VkDeviceSize& outMipTailStride)
	{
		const GpuDeviceCapabilities& capabilities = device.GetCapabilities();
		if(!capabilities.HasCapability(RSC_VIRTUAL_TEXTURES))
			return false;

		// 2D textures, arrays and cubemaps, and 3D textures where the device has standard 3D sparse blocks
		const bool is2D = properties.Type == TEX_TYPE_2D || properties.Type == TEX_TYPE_CUBE_MAP;
		const bool is3D = properties.Type == TEX_TYPE_3D && capabilities.VirtualMemory.SupportsVolumeTextures;
		if((!is2D && !is3D) || properties.SampleCount > 1 || properties.Usage.IsSetAny(TextureUsageFlag::RenderTarget | TextureUsageFlag::DepthStencil))
			return false;

		TextureProperties virtualProperties = properties;
		virtualProperties.Usage |= TextureUsageFlag::Virtual;

		VulkanTextureDescription description;
		VulkanTexture::BuildVulkanDescription(device, virtualProperties, description);

		const VkImageCreateInfo& createInfo = description.CreateInfo;
		if(createInfo.tiling != VK_IMAGE_TILING_OPTIMAL)
			return false;

		VkImageFormatProperties imageFormatProperties;
		const VkResult imageFormatResult = vkGetPhysicalDeviceImageFormatProperties(device.GetPhysical(), createInfo.format, createInfo.imageType, createInfo.tiling, createInfo.usage, createInfo.flags,
			&imageFormatProperties);
		if(imageFormatResult != VK_SUCCESS || createInfo.mipLevels > imageFormatProperties.maxMipLevels || createInfo.arrayLayers > imageFormatProperties.maxArrayLayers ||
			createInfo.extent.width > imageFormatProperties.maxExtent.width || createInfo.extent.height > imageFormatProperties.maxExtent.height || createInfo.extent.depth > imageFormatProperties.maxExtent.depth)
		{
			return false;
		}

		// Formats with non-standard blocks or metadata can't be virtual, since pages map to standard blocks only
		TInlineArray<VkSparseImageFormatProperties, 4> sparseFormatProperties;
		u32 sparseFormatPropertyCount = 0;
		vkGetPhysicalDeviceSparseImageFormatProperties(device.GetPhysical(), createInfo.format, createInfo.imageType, createInfo.samples, createInfo.usage, createInfo.tiling, &sparseFormatPropertyCount, nullptr);
		
		sparseFormatProperties.Resize(sparseFormatPropertyCount);
		vkGetPhysicalDeviceSparseImageFormatProperties(device.GetPhysical(), createInfo.format, createInfo.imageType, createInfo.samples, createInfo.usage, createInfo.tiling, &sparseFormatPropertyCount, sparseFormatProperties.Data());

		if(sparseFormatPropertyCount == 0)
			return false;

		for(const VkSparseImageFormatProperties& entry : sparseFormatProperties)
		{
			if((entry.aspectMask & VK_IMAGE_ASPECT_METADATA_BIT) != 0 || (entry.flags & VK_SPARSE_IMAGE_FORMAT_NONSTANDARD_BLOCK_SIZE_BIT) != 0)
				return false;
		}

		VkDeviceImageMemoryRequirements query{};
		query.sType = VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS;
		query.pCreateInfo = &createInfo;
		query.planeAspect = VK_IMAGE_ASPECT_COLOR_BIT;

		VkMemoryRequirements2 memoryRequirements{};
		memoryRequirements.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
		b3d::vkGetDeviceImageMemoryRequirements(device.GetLogical(), &query, &memoryRequirements);

		VulkanGpuMemoryManager& memoryManager = device.GetMemoryManager();

		// Textures take pages from the pool of their memory type, and a page must be one sparse block
		const u32 memoryTypeIndex = memoryManager.PickMemoryTypeIndex(memoryRequirements.memoryRequirements.memoryTypeBits, description.MemoryFlags);
		if(memoryTypeIndex == VK_MAX_MEMORY_TYPES || memoryManager.GetPagePool(memoryTypeIndex) == nullptr || memoryRequirements.memoryRequirements.alignment != kGpuPageSize)
			return false;

		TInlineArray<VkSparseImageMemoryRequirements2, 4> sparseRequirements;
		u32 sparseRequirementCount = 0;
		b3d::vkGetDeviceImageSparseMemoryRequirements(device.GetLogical(), &query, &sparseRequirementCount, nullptr);

		VkSparseImageMemoryRequirements2 emptyRequirements{};
		emptyRequirements.sType = VK_STRUCTURE_TYPE_SPARSE_IMAGE_MEMORY_REQUIREMENTS_2;
		sparseRequirements.Resize(sparseRequirementCount, emptyRequirements);
		b3d::vkGetDeviceImageSparseMemoryRequirements(device.GetLogical(), &query, &sparseRequirementCount, sparseRequirements.Data());

		const VkSparseImageMemoryRequirements* colorRequirements = nullptr;
		for(const VkSparseImageMemoryRequirements2& entry : sparseRequirements)
		{
			if((entry.memoryRequirements.formatProperties.aspectMask & VK_IMAGE_ASPECT_COLOR_BIT) != 0)
				colorRequirements = &entry.memoryRequirements;
		}

		if(colorRequirements == nullptr)
			return false;

		// The granularity is in texels, also for compressed formats, and covers one page
		const VkExtent3D& granularity = colorRequirements->formatProperties.imageGranularity;
		const Vector2I blockDimensions = PixelUtility::GetBlockDimensions(description.InternalFormat);
		const u64 blockCount = (u64)(granularity.width / blockDimensions.X) * (granularity.height / blockDimensions.Y) * granularity.depth;
		if(blockCount * PixelUtility::GetBlockSize(description.InternalFormat) != kGpuPageSize || colorRequirements->imageMipTailSize % kGpuPageSize != 0)
			return false;

		GpuVirtualTextureLayoutDescription layoutDescription;
		layoutDescription.Size = Vector3I((i32)createInfo.extent.width, (i32)createInfo.extent.height, (i32)createInfo.extent.depth);
		layoutDescription.MipLevelCount = createInfo.mipLevels;
		layoutDescription.ArrayLayerCount = createInfo.arrayLayers;
		layoutDescription.TileSize = Vector3I((i32)granularity.width, (i32)granularity.height, (i32)granularity.depth);
		layoutDescription.FirstTailMipLevel = std::min(colorRequirements->imageMipTailFirstLod, createInfo.mipLevels);

		const bool hasTail = layoutDescription.FirstTailMipLevel < layoutDescription.MipLevelCount;
		layoutDescription.TailPageCount = hasTail ? GetGpuPageCount(colorRequirements->imageMipTailSize) : 0;
		layoutDescription.HasSharedTail = hasTail && (colorRequirements->formatProperties.flags & VK_SPARSE_IMAGE_FORMAT_SINGLE_MIPTAIL_BIT) != 0;

		outLayout = GpuVirtualTextureLayout(layoutDescription);
		outMipTailOffset = colorRequirements->imageMipTailOffset;
		outMipTailStride = colorRequirements->imageMipTailStride;
		return true;
	}
}

VulkanImage::VulkanImage(VulkanResourceManager* owner, const VulkanImageCreateInformation& createInformation, VkImage image, VulkanAllocationResult allocation)
	: TVulkanResource<IGpuImageResource>(owner, createInformation.CreateInfo.sharingMode == VK_SHARING_MODE_CONCURRENT, createInformation.DebugName, createInformation.FaceCount, createInformation.MipLevelCount, GetFullAspectFlags(createInformation.Usage, createInformation.Format)), mImage(image), mAllocation(allocation), mMappedMemory(allocation.MappedMemory), mUsage(createInformation.Usage), mUsesGeneralLayout(IsGeneralLayoutUsage(owner->GetDevice(), createInformation.Usage)), mOwnsImage(createInformation.OwnsImage), mIsShaderReadAllowed(createInformation.IsShaderReadAllowed), mDepthSliceCount(createInformation.DepthSliceCount), mTextureType(createInformation.Type)
{
	mImageViewCI.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	mImageViewCI.pNext = nullptr;
	mImageViewCI.flags = 0;
	mImageViewCI.image = image;
	mImageViewCI.format = createInformation.Format;
	mImageViewCI.components = {
		VK_COMPONENT_SWIZZLE_R,
		VK_COMPONENT_SWIZZLE_G,
		VK_COMPONENT_SWIZZLE_B,
		VK_COMPONENT_SWIZZLE_A
	};

	TextureSurface completeSurface(0, 0, 0, 0);

	// For depth stencil attachments we need a special view for shader reads and for framebuffer attachment, so we create two main views
	if(mUsage.IsSet(TextureUsageFlag::DepthStencil))
	{
		mFramebufferMainView = CreateView(completeSurface, createInformation.Format, GetAspectFlags(), true, 0);
		mMainView = CreateView(completeSurface, createInformation.Format, VK_IMAGE_ASPECT_DEPTH_BIT, false, 0);
	}
	else
	{
		// For 3D render attachments we also require a special view for framebuffer attachments
		if(mDepthSliceCount > 1 && mUsage.IsSet(TextureUsageFlag::RenderTarget))
			mFramebufferMainView = CreateView(completeSurface, createInformation.Format, VK_IMAGE_ASPECT_COLOR_BIT, true, 0);

		// For all other cases (non-framebuffer attachment, or a non-3D non-depth-stencil attachment) regular view will suffice.
		mMainView = CreateView(completeSurface, createInformation.Format, VK_IMAGE_ASPECT_COLOR_BIT, false, 0);
	}

	InitializeNativeLayout(mFullRange.AspectMask, (u32)createInformation.Layout);
}

VulkanImage::VulkanImage(VulkanResourceManager* owner, const VulkanImageCreateInformation& createInformation, VkImage image, const GpuVirtualTextureLayout& virtualLayout, VkDeviceSize mipTailOffset, VkDeviceSize mipTailStride)
	: VulkanImage(owner, createInformation, image, VulkanAllocationResult())
{
	SetVirtualLayout(virtualLayout);
	mMipTailOffset = mipTailOffset;
	mMipTailStride = mipTailStride;
}

VulkanImage::~VulkanImage()
{
	VulkanGpuDevice& device = mOwner->GetDevice();
	VkDevice vkDevice = device.GetLogical();

	{
		Lock lock(mViewsMutex);

		for(auto& entry : mImageInfos)
			vkDestroyImageView(vkDevice, entry.View.Handle, gVulkanAllocator);
	}

	if(mOwnsImage)
	{
		vkDestroyImage(vkDevice, mImage, gVulkanAllocator);
		device.GetMemoryManager().FreeMemory(mAllocation);
	}
}

void VulkanImage::Destroy()
{
	const bool isUsedAsRenderTarget = mUsage.IsSetAny(TextureUsageFlag::RenderTarget | TextureUsageFlag::DepthStencil);
	if(isUsedAsRenderTarget && VulkanFramebufferCache::IsStarted())
	{
		VulkanFramebufferCache::Instance().NotifyImageDestroyed(*this);
	}

	IGpuResource::Destroy();
}

void VulkanImage::SetName(const StringView& name)
{
	SetDebugName(name);

	if(vkSetDebugUtilsObjectNameEXT == nullptr)
		return;

	VkDebugUtilsObjectNameInfoEXT objectNameInfo;
	objectNameInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
	objectNameInfo.pNext = nullptr;
	objectNameInfo.objectType = VK_OBJECT_TYPE_IMAGE;
	objectNameInfo.objectHandle = (uint64_t)mImage;
	objectNameInfo.pObjectName = name.data();

	vkSetDebugUtilsObjectNameEXT(mOwner->GetDevice().GetLogical(), &objectNameInfo);
}

VulkanImageView VulkanImage::GetView(bool isPartOfFramebuffer) const
{
	if(isPartOfFramebuffer)
	{
		if(mUsage.IsSetAny(TextureUsageFlag::DepthStencil))
			return mFramebufferMainView;

		if(mDepthSliceCount > 1 && mUsage.IsSet(TextureUsageFlag::RenderTarget))
			return mFramebufferMainView;
	}

	return mMainView;
}

VulkanImageView VulkanImage::GetView(const TextureSurface& surface, bool isPartOfFramebuffer) const
{
	return GetView(mImageViewCI.format, surface, isPartOfFramebuffer);
}

VulkanImageView VulkanImage::GetView(VkFormat format, bool isPartOfFramebuffer) const
{
	TextureSurface completeSurface(0, mMipLevelCount, 0, mFaceCount);
	return GetView(format, completeSurface, isPartOfFramebuffer);
}

VulkanImageView VulkanImage::GetView(VkFormat format, const TextureSurface& surface, bool isPartOfFrameBuffer) const
{
	TextureSurface explicitSurface = surface;
	CalculateExplicitSurface(explicitSurface, isPartOfFrameBuffer);

	Lock lock(mViewsMutex);
	for(auto& entry : mImageInfos)
	{
		// Check if framebuffer field matches, but only if this is a depth-stencil framebuffer attachment or a 3D render texture attachment. For all other
		// cases we're free to use the regular view.
		const bool isFramebufferFieldMatching =
			isPartOfFrameBuffer == entry.IsPartOfFramebuffer ||
			(!mUsage.IsSet(TextureUsageFlag::DepthStencil) && (!mUsage.IsSet(TextureUsageFlag::RenderTarget) || mDepthSliceCount <= 1));

		if(explicitSurface == entry.Surface && format == entry.Format && isFramebufferFieldMatching && entry.ResidentMipLevel == 0)
			return entry.View;
	}

	VulkanImageView view;
	if(mUsage.IsSet(TextureUsageFlag::DepthStencil))
	{
		if(isPartOfFrameBuffer)
			view = CreateView(explicitSurface, format, GetAspectFlags(), isPartOfFrameBuffer, 0);
		else
			view = CreateView(explicitSurface, format, VK_IMAGE_ASPECT_DEPTH_BIT, isPartOfFrameBuffer, 0);
	}
	else
	{
		view = CreateView(explicitSurface, format, VK_IMAGE_ASPECT_COLOR_BIT, isPartOfFrameBuffer, 0);
	}

	return view;
}

VulkanImageView VulkanImage::GetClampedView(const TextureSurface& surface, u32 residentMipLevel) const
{
	B3D_ASSERT(!mUsage.IsSet(TextureUsageFlag::DepthStencil) && "Views of depth-stencil images can't clamp their minimum level of detail.");

	TextureSurface explicitSurface = surface;
	CalculateExplicitSurface(explicitSurface, false);

	if(residentMipLevel <= explicitSurface.MipLevel)
		return GetView(explicitSurface, false);

	Lock lock(mViewsMutex);
	for(const ImageViewInformation& entry : mImageInfos)
	{
		if(explicitSurface == entry.Surface && mImageViewCI.format == entry.Format && !entry.IsPartOfFramebuffer && residentMipLevel == entry.ResidentMipLevel)
			return entry.View;
	}

	return CreateView(explicitSurface, mImageViewCI.format, VK_IMAGE_ASPECT_COLOR_BIT, false, residentMipLevel);
}

VulkanImageView VulkanImage::CreateView(const TextureSurface& surface, VkFormat format, VkImageAspectFlags aspectMask, bool isPartOfFramebuffer, u32 residentMipLevel) const
{
	TextureSurface explicitSurface = surface;
	CalculateExplicitSurface(explicitSurface, isPartOfFramebuffer);

	VkImageViewCreateInfo viewCreateInfo = mImageViewCI;
	viewCreateInfo.viewType = GetImageViewType(explicitSurface.ViewType);
	viewCreateInfo.subresourceRange.aspectMask = aspectMask;
	viewCreateInfo.subresourceRange.baseMipLevel = explicitSurface.MipLevel;
	viewCreateInfo.subresourceRange.levelCount = explicitSurface.MipLevelCount;
	viewCreateInfo.subresourceRange.baseArrayLayer = explicitSurface.Face;
	viewCreateInfo.subresourceRange.layerCount = explicitSurface.FaceCount;
	viewCreateInfo.format = format;

	// The minimum level of detail counts from the image's first mip level, not the view's, and can't be past the view's last mip level
	VkImageViewMinLodCreateInfoEXT minLodCreateInfo{};
	if(residentMipLevel > 0)
	{
		minLodCreateInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_MIN_LOD_CREATE_INFO_EXT;
		minLodCreateInfo.pNext = viewCreateInfo.pNext;
		minLodCreateInfo.minLod = (float)std::min(residentMipLevel, explicitSurface.MipLevel + explicitSurface.MipLevelCount - 1);

		viewCreateInfo.pNext = &minLodCreateInfo;
	}

	VulkanImageView view;
	view.Type = viewCreateInfo.viewType;

	VkResult result = vkCreateImageView(mOwner->GetDevice().GetLogical(), &viewCreateInfo, gVulkanAllocator, &view.Handle);
	B3D_ASSERT(result == VK_SUCCESS);

	ImageViewInformation viewInformation;
	viewInformation.Surface = explicitSurface;
	viewInformation.IsPartOfFramebuffer = isPartOfFramebuffer;
	viewInformation.View = view;
	viewInformation.Format = format;
	viewInformation.ResidentMipLevel = residentMipLevel;

	mImageInfos.push_back(viewInformation);

	return view;
}

const TextureSurface& VulkanImage::CalculateExplicitSurface(TextureSurface& surface, bool isPartOfFramebuffer) const
{
	if(!isPartOfFramebuffer)
	{
		surface = TextureProperties::ResolveSurface(surface, mTextureType, mFaceCount, mMipLevelCount, false);
		return surface;
	}

	// 3D textures are attached as 2D arrays of their depth slices
	const bool is3D = mTextureType == TEX_TYPE_3D;
	surface = TextureProperties::ResolveSurface(surface, mTextureType, is3D ? mDepthSliceCount : mFaceCount, mMipLevelCount, false);

	const bool is1D = surface.ViewType == TextureViewType::Texture1D || surface.ViewType == TextureViewType::Texture1DArray;
	if(!is1D)
		surface.ViewType = surface.FaceCount > 1 ? TextureViewType::Texture2DArray : TextureViewType::Texture2D;

	return surface;
}

VkImageAspectFlags VulkanImage::GetAspectFlags() const
{
	return VulkanUtility::GetAspectMask(GetFullAspectFlags(mUsage, mImageViewCI.format));
}

VkSubresourceLayout VulkanImage::GetSubresourceLayout(u32 face, u32 mipLevel) const
{
	VulkanGpuDevice& device = mOwner->GetDevice();

	VkImageSubresource subresourceRange;
	subresourceRange.mipLevel = mipLevel;
	subresourceRange.arrayLayer = face;

	if(!mUsage.IsSet(TextureUsageFlag::DepthStencil))
		subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	else
		subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT; // Ignoring stencil

	VkSubresourceLayout layout;
	vkGetImageSubresourceLayout(device.GetLogical(), mImage, &subresourceRange, &layout);
	
	return layout;
}

void VulkanImage::ApplyRowAndSlicePitch(const VkSubresourceLayout& layout, PixelData& pixelData)
{
	u32 slicePitch = (u32)layout.depthPitch;
	if(slicePitch == 0)
		slicePitch = (u32)layout.rowPitch * pixelData.GetHeight();

	pixelData.SetRowPitch((u32)layout.rowPitch);
	pixelData.SetSlicePitch(slicePitch);
}

void VulkanImage::Map(u32 mipLevel, u32 arrayLayer, PixelData& output, bool isInvalidateRequired) const
{
	VkSubresourceLayout layout = GetSubresourceLayout(arrayLayer, mipLevel);
	ApplyRowAndSlicePitch(layout, output);

	u8 *const data = Map(layout.offset, layout.size, isInvalidateRequired);
	output.SetExternalBuffer(data);
}

u8* VulkanImage::Map(VkDeviceSize offset, VkDeviceSize size, bool isInvalidateRequired) const
{
	VulkanGpuMemoryManager& memoryManager = mOwner->GetDevice().GetMemoryManager();

	if(isInvalidateRequired)
		memoryManager.InvalidateMemory(mAllocation, offset, size);

	mMappedOffset = offset;
	mMappedSize = size;

	return memoryManager.MapMemory(mAllocation, offset);
}

void VulkanImage::Unmap(bool isFlushRequired)
{
	VulkanGpuMemoryManager& memoryManager = mOwner->GetDevice().GetMemoryManager();

	memoryManager.UnmapMemory(mAllocation);

	if(isFlushRequired)
		memoryManager.FlushMemory(mAllocation, mMappedOffset, mMappedSize);
}

void VulkanImage::Flush(VkDeviceSize offset, VkDeviceSize size)
{
	VulkanGpuDevice& device = mOwner->GetDevice();
	device.GetMemoryManager().FlushMemory(mAllocation, offset, size);
}

void VulkanImage::Invalidate(VkDeviceSize offset, VkDeviceSize size)
{
	VulkanGpuDevice& device = mOwner->GetDevice();
	device.GetMemoryManager().InvalidateMemory(mAllocation, offset, size);
}

VulkanTexture::VulkanTexture(VulkanGpuDevice& gpuDevice, const TextureCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags)
	: Texture(createInformation, allocation, flags), mGpuDevice(gpuDevice), mDirectlyMappable(false), mSupportsGPUWrites(false), mUsesGeneralLayout(false)
{
	// The supported format is valid before the image exists, such as while the transient resource allocator has not placed the texture
	mInternalFormat = GetInternalFormat(gpuDevice, mProperties);
}

VulkanTexture::~VulkanTexture()
{
	if (mImage != nullptr)
		mImage->Destroy();

	B3D_INCREMENT_RENDER_STATISTIC_CATEGORY(ResDestroyed, RenderStatObject_Texture);
}

bool VulkanTexture::UsesLinearTiling(const TextureProperties& properties)
{
	// Dynamic textures use linear tiling, so they can be mapped and modified directly. Only 2D textures with one sample, one mip level and
	// one face qualify, and only for shader reads, not render targets or storage textures. (Optionally check
	// vkGetPhysicalDeviceFormatProperties & vkGetPhysicalDeviceImageFormatProperties for additional supported configs, but right now there
	// doesn't seem to be any additional support)
	const TextureUsageFlags gpuWriteUsage = TextureUsageFlag::RenderTarget | TextureUsageFlag::DepthStencil | TextureUsageFlag::AllowUnorderedAccessOnTheGPU;
	return properties.Usage.IsSet(TextureUsageFlag::StoreOnCPUWithGPUAccess) && !properties.Usage.IsSetAny(gpuWriteUsage) && properties.Type == TEX_TYPE_2D &&
		properties.SampleCount <= 1 && properties.MipMapCount == 0 && properties.GetFaceCount() == 1;
}

PixelFormat VulkanTexture::GetInternalFormat(const VulkanGpuDevice& device, const TextureProperties& properties)
{
	return VulkanUtility::GetClosestSupportedPixelFormat(device, properties.Format, properties.Type, properties.Usage, !UsesLinearTiling(properties), properties.UseHardwareSRGB);
}

void VulkanTexture::BuildVulkanDescription(const VulkanGpuDevice& device, const TextureProperties& properties, VulkanTextureDescription& outDescription)
{
	VkImageCreateInfo& createInfo = outDescription.CreateInfo;
	createInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	createInfo.pNext = nullptr;
	createInfo.flags = 0;

	TextureType texType = properties.Type;
	switch(texType)
	{
	case TEX_TYPE_1D:
		createInfo.imageType = VK_IMAGE_TYPE_1D;
		break;
	case TEX_TYPE_2D:
		createInfo.imageType = VK_IMAGE_TYPE_2D;
		break;
	case TEX_TYPE_3D:
		createInfo.imageType = VK_IMAGE_TYPE_3D;

		if(properties.Usage.IsSet(TextureUsageFlag::RenderTarget))
			createInfo.flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;

		break;
	case TEX_TYPE_CUBE_MAP:
		createInfo.imageType = VK_IMAGE_TYPE_2D;
		createInfo.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
		break;
	}

	// Note: I force rendertarget and depthstencil types to be readable in shader. Depending on performance impact
	// it might be beneficial to allow the user to enable this explicitly only when needed.

	createInfo.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

	TextureUsageFlags usage = properties.Usage;
	if(usage.IsSet(TextureUsageFlag::RenderTarget))
	{
		createInfo.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
		outDescription.SupportsGPUWrites = true;
	}
	else if(usage.IsSet(TextureUsageFlag::DepthStencil))
	{
		createInfo.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
		outDescription.SupportsGPUWrites = true;
	}

	if(usage.IsSet(TextureUsageFlag::AllowUnorderedAccessOnTheGPU))
	{
		createInfo.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
		outDescription.SupportsGPUWrites = true;
	}

	outDescription.UsesGeneralLayout = IsGeneralLayoutUsage(device, usage);

	VkImageTiling tiling = VK_IMAGE_TILING_OPTIMAL;
	VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
	if(UsesLinearTiling(properties))
	{
		outDescription.DirectlyMappable = true;
		tiling = VK_IMAGE_TILING_LINEAR;
		layout = VK_IMAGE_LAYOUT_PREINITIALIZED;
	}

	if(usage.IsSet(TextureUsageFlag::MutableFormat))
		createInfo.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;

	// Virtual textures are sparse images, whose pages page mappings bind to memory
	const GpuDeviceCapabilities& capabilities = device.GetCapabilities();
	if(usage.IsSet(TextureUsageFlag::Virtual) && capabilities.HasCapability(RSC_VIRTUAL_TEXTURES))
	{
		createInfo.flags |= VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT;

		if(capabilities.VirtualMemory.SupportsPageAliasing)
			createInfo.flags |= VK_IMAGE_CREATE_SPARSE_ALIASED_BIT;
	}

	u32 width = properties.Width;
	u32 height = properties.Height;
	u32 depth = properties.Depth;

	// 0-sized textures aren't supported by the API
	width = std::max(width, 1U);
	height = std::max(height, 1U);
	depth = std::max(depth, 1U);

	createInfo.extent = { width, height, depth };
	createInfo.mipLevels = properties.MipMapCount + 1;
	createInfo.arrayLayers = properties.GetFaceCount();
	createInfo.samples = VulkanUtility::GetSampleFlags(properties.SampleCount);
	createInfo.tiling = tiling;
	createInfo.initialLayout = layout;

	// Concurrently readable textures are shared so that reads on any queue need no ownership transfer
	const TInlineArray<u32, GQT_COUNT>& queueFamilies = device.GetQueueFamilies();
	const bool isShared = GpuBackendUtility::IsConcurrentlyReadable(usage);
	const bool usesConcurrentSharing = isShared && queueFamilies.Size() > 1;
	createInfo.sharingMode = usesConcurrentSharing ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE;
	createInfo.queueFamilyIndexCount = usesConcurrentSharing ? (u32)queueFamilies.Size() : 0;
	createInfo.pQueueFamilyIndices = usesConcurrentSharing ? queueFamilies.data() : nullptr;

	outDescription.InternalFormat = GetInternalFormat(device, properties);
	createInfo.format = VulkanUtility::GetPixelFormat(outDescription.InternalFormat, properties.UseHardwareSRGB);

	// Linearly-tiled images are CPU-accessible by spec and route through host-visible memory; optimally-tiled
	// images live exclusively in DEVICE_LOCAL memory and are populated via staging copies.
	if(outDescription.DirectlyMappable)
	{
		outDescription.MemoryFlags = VulkanMemoryFlags(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	}
	else
	{
		outDescription.MemoryFlags = VulkanMemoryFlags(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
	}
}

void VulkanTexture::Initialize()
{
	ASSERT_IF_NOT_RENDER_THREAD;

	VulkanTextureDescription description;
	BuildVulkanDescription(mGpuDevice, mProperties, description);

	mImageCreateInformation = description.CreateInfo;
	mInternalFormat = description.InternalFormat;
	mDirectlyMappable = description.DirectlyMappable;
	mSupportsGPUWrites = description.SupportsGPUWrites;
	mUsesGeneralLayout = description.UsesGeneralLayout;

	mImage = CreateImage();

	// Device-local memory is also mapped on some devices, but the CPU can't access optimally tiled images through it
	if(mImage != nullptr && mDirectlyMappable)
		mMappedMemory = mImage->GetMappedMemory();

	B3D_INCREMENT_RENDER_STATISTIC_CATEGORY(ResCreated, RenderStatObject_Texture);
	Texture::Initialize();
}

void VulkanTexture::SetName(const StringView& name)
{
	Texture::SetName(name);

	if(mImage != nullptr)
		mImage->SetName(name);
}

GpuQueueMask VulkanTexture::GetUseMask(u32 mipLevel, u32 arrayLayer, GpuAccessFlags accessFlags) const
{
	return mImage->GetSubresourceUseInfo(arrayLayer, mipLevel, accessFlags);
}

u32 VulkanTexture::GetBoundCount(u32 subresourceIdx) const
{
	u32 face, mip;
	mProperties.MapFromSubresourceIndex(subresourceIdx, face, mip);

	return mImage->GetSubresourceBoundCount(face, mip);
}

u32 VulkanTexture::GetUseCount(u32 subresourceIdx) const
{
	u32 face, mip;
	mProperties.MapFromSubresourceIndex(subresourceIdx, face, mip);

	return mImage->GetSubresourceUseCount(face, mip);
}

void VulkanTexture::Flush(u32 mipLevel, u32 arrayLayer)
{
	if(mImage == nullptr || !mDirectlyMappable)
		return;

	VkSubresourceLayout layout = mImage->GetSubresourceLayout(arrayLayer, mipLevel);
	mImage->Flush(layout.offset, layout.size);
}

void VulkanTexture::Invalidate(u32 mipLevel, u32 arrayLayer)
{
	if(mImage == nullptr || !mDirectlyMappable)
		return;

	VkSubresourceLayout layout = mImage->GetSubresourceLayout(arrayLayer, mipLevel);
	mImage->Invalidate(layout.offset, layout.size);
}

VulkanImage* VulkanTexture::CreateImage()
{
	const VulkanImageCreateInformation imageInfo = BuildImageCreateInformation();
	const bool isSparse = (imageInfo.CreateInfo.flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT) != 0;

	GpuAllocation allocation;
	VulkanImage* vulkanImage = nullptr;
	if(isSparse)
	{
		B3D_ASSERT(!mRequestedAllocation.HasMemory() && !mRequestedAllocation.IsPending() && "A sparse image cannot be created at an allocation.");

		// Only descriptions with a sparse image layout can be virtual. An unsupported one is a caller error, and would be invalid usage of vkCreateImage.
		GpuVirtualTextureLayout virtualLayout;
		VkDeviceSize mipTailOffset = 0;
		VkDeviceSize mipTailStride = 0;
		if(!B3D_ENSURE_LOG(TryGetSparseImageLayout(mGpuDevice, mProperties, virtualLayout, mipTailOffset, mipTailStride), "Vulkan: The device cannot create texture '{0}' as a virtual texture.", mName))
			return nullptr;

		vulkanImage = mGpuDevice.GetMemoryManager().CreateSparseImage(imageInfo, virtualLayout, mipTailOffset, mipTailStride);
	}
	else
		vulkanImage = mGpuDevice.GetMemoryManager().CreateImage(imageInfo, mRequestedAllocation, allocation);

	SetCurrentAllocation(allocation);

	if (vulkanImage != nullptr)
		vulkanImage->SetName(mName);

	if (vulkanImage != nullptr && StartsAtRest())
		vulkanImage->RequestRestingTransition(vulkanImage->GetSampledLayout());

	return vulkanImage;
}

VulkanImageCreateInformation VulkanTexture::BuildImageCreateInformation() const
{
	VulkanImageCreateInformation imageInfo;
	imageInfo.Layout = mImageCreateInformation.initialLayout;
	imageInfo.Type = mProperties.Type;
	imageInfo.Format = mImageCreateInformation.format;
	imageInfo.FaceCount = mProperties.GetFaceCount();
	imageInfo.DepthSliceCount = mProperties.Depth;
	imageInfo.MipLevelCount = mProperties.MipMapCount + 1;
	imageInfo.Usage = mProperties.Usage;
	imageInfo.CreateInfo = mImageCreateInformation;
	imageInfo.OwnsImage = true;
	imageInfo.IsShaderReadAllowed = true;
	imageInfo.DebugName = mName;

	return imageInfo;
}

VulkanImageView VulkanTexture::GetSampledView(const TextureSurface& surface) const
{
	if(GetPageTable() == nullptr)
		return mImage->GetView(surface, false);

	const TextureSurface resolvedSurface = mProperties.ResolveSurface(surface, false);
#if B3D_BUILD_TYPE_DEVELOPMENT
	ValidateResidentMipLevel(resolvedSurface);
#endif

	return mImage->GetClampedView(resolvedSurface, GetResidentMipLevel());
}

void VulkanTexture::RecreateInternalTexture()
{
	VulkanImage* const newImage = CreateImage();
	mImage->Destroy();
	mImage = newImage;

	if(mDirectlyMappable)
		mMappedMemory = mImage->GetMappedMemory();
}

void VulkanTexture::SwapInternalTexture(Texture& other)
{
	VulkanTexture& vulkanOther = static_cast<VulkanTexture&>(other);
	std::swap(mImage, vulkanOther.mImage);
	std::swap(mMappedMemory, vulkanOther.mMappedMemory);
}

render::GpuTextureMappedScope VulkanTexture::Map(u32 mipLevel, u32 arrayLayer, GpuMapOptions options)
{
	ASSERT_IF_NOT_RENDER_THREAD;

	if(mipLevel > mProperties.MipMapCount)
	{
		B3D_LOG(Error, LogTexture, "Invalid mip level: {0}. Min is 0, max is {1}", mipLevel, mProperties.MipMapCount);
		return GpuTextureMappedScope();
	}

	if(arrayLayer >= mProperties.GetFaceCount())
	{
		B3D_LOG(Error, LogTexture, "Invalid face index: {0}. Min is 0, max is {1}", mipLevel, mProperties.GetFaceCount());
		return GpuTextureMappedScope();
	}

	if(mImage == nullptr || !mDirectlyMappable || mMappedMemory == nullptr)
		return GpuTextureMappedScope();

	const TextureProperties& props = GetProperties();

	if(props.SampleCount > 1)
	{
		B3D_LOG(Error, LogRenderBackend, "Multisampled textures cannot be accessed from the CPU directly.");
		return GpuTextureMappedScope();
	}

#if B3D_PROFILING_ENABLED
	if(options.IsSet(GpuMapOption::Read))
		B3D_INCREMENT_RENDER_STATISTIC_CATEGORY(ResRead, RenderStatObject_Texture);

	if(options.IsSet(GpuMapOption::Write))
		B3D_INCREMENT_RENDER_STATISTIC_CATEGORY(ResWrite, RenderStatObject_Texture);
#endif

	// GPU should never be allowed to write to a directly mappable texture, since only linear tiling is supported
	// for direct mapping, and we don't support using it with either storage textures or render targets.
	B3D_ASSERT(!mSupportsGPUWrites);

	const bool isReadRequired = options.IsSet(GpuMapOption::Read);
	const bool isWriteRequired = options.IsSet(GpuMapOption::Write);

	// Check GPU usage unless NoOverwrite is set. CPU writes conflict with any GPU access, CPU reads only with GPU writes.
	if(!options.IsSet(GpuMapOption::NoOverwrite))
	{
		const GpuAccessFlags conflictingAccess = isWriteRequired ? GpuAccessFlag::Read | GpuAccessFlag::Write : GpuAccessFlags(GpuAccessFlag::Write);
		const GpuQueueMask useMask = mImage->GetSubresourceUseInfo(arrayLayer, mipLevel, conflictingAccess);

		if(!useMask.IsEmpty())
		{
			B3D_LOG(Error, LogRenderBackend, "Cannot map texture '{0}': subresource is currently being used by the GPU.", mName);
			return GpuTextureMappedScope();
		}
	}

	// Calculate mip dimensions
	const u32 mipWidth = std::max(1u, props.Width >> mipLevel);
	const u32 mipHeight = std::max(1u, props.Height >> mipLevel);
	const u32 mipDepth = std::max(1u, props.Depth >> mipLevel);

	// Get subresource layout and apply pitches
	VkSubresourceLayout layout = mImage->GetSubresourceLayout(arrayLayer, mipLevel);

	PixelData pixelData(mipWidth, mipHeight, mipDepth, mInternalFormat);
	VulkanImage::ApplyRowAndSlicePitch(layout, pixelData);

	// Invalidate memory if read is required (makes GPU writes visible to CPU)
	if(isReadRequired)
		mImage->Invalidate(layout.offset, layout.size);

	// Set external buffer to persistently mapped memory + offset
	pixelData.SetExternalBuffer(static_cast<u8*>(mMappedMemory) + layout.offset);

	return GpuTextureMappedScope(pixelData, std::static_pointer_cast<Texture>(GetShared()), GpuTextureSubresource(mipLevel, arrayLayer), options);
}
