//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DMetalTexture.h"
#include "B3DMetalGpuDevice.h"
#include "B3DMetalGpuMemoryManager.h"
#include "B3DMetalResourceManager.h"
#include "B3DMetalUtility.h"
#include "Image/B3DPixelUtility.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "Debug/B3DLog.h"
#include "Math/B3DMath.h"

namespace b3d
{
	namespace render
	{
		namespace
		{
			/**
			 * Builds the layout of the pages of @p texture, a placement sparse texture of @p device, from its sparse tiles. Its tail is the tail
			 * of each array layer. Returns false if the tiles don't fit the page order of GpuVirtualTextureLayout.
			 */
			bool TryGetSparseTextureLayout(id<MTLDevice> device, id<MTLTexture> texture, GpuVirtualTextureLayout& outLayout)
			{
				const MTLTextureType textureType = [texture textureType];
				const bool isCube = textureType == MTLTextureTypeCube || textureType == MTLTextureTypeCubeArray;
				if (textureType != MTLTextureType2D && textureType != MTLTextureType2DArray && !isCube)
					return false;

				// Sparse tiles are pages, see RSC_VIRTUAL_BUFFERS
				const MTLSize tileSize = [device sparseTileSizeWithTextureType:textureType pixelFormat:[texture pixelFormat] sampleCount:[texture sampleCount] sparsePageSize:MTLSparsePageSize64];
				if (tileSize.width == 0 || tileSize.height == 0 || tileSize.depth != 1)
					return false;

				GpuVirtualTextureLayout layout;
				layout.Size = Vector3I((i32)[texture width], (i32)[texture height], 1);
				layout.MipLevelCount = (u32)[texture mipmapLevelCount];
				layout.TileSize = Vector3I((i32)tileSize.width, (i32)tileSize.height, 1);
				layout.FirstTailMipLevel = std::min((u32)[texture firstMipmapInTail], layout.MipLevelCount);

				if (layout.FirstTailMipLevel < layout.MipLevelCount)
				{
					const u64 tailSize = (u64)[texture tailSizeInBytes];
					if (tailSize == 0)
						return false;

					layout.TailPageCount = GetGpuPageCount(tailSize);
				}

				layout.UpdatePageCounts((u32)[texture arrayLength] * (isCube ? 6 : 1));
				outLayout = layout;
				return true;
			}

			/** Determines the full aspect flags for a texture with the provided @p usage and @p format. */
			GpuTextureAspectFlags GetFullAspectFlags(TextureUsageFlags usage, PixelFormat format)
			{
				if (usage.IsSet(TextureUsageFlag::DepthStencil))
				{
					// PF_D32_S8X24 is the only combined depth-stencil format the Metal pixel-format
					// table maps (MTLPixelFormatDepth32Float_Stencil8); PF_D16 / PF_D32 are depth-only.
					const bool hasStencil = format == PF_D32_S8X24;

					return hasStencil ? (GpuTextureAspectFlag::Depth | GpuTextureAspectFlag::Stencil) : GpuTextureAspectFlags(GpuTextureAspectFlag::Depth);
				}

				return GpuTextureAspectFlag::Color;
			}
		}

		MetalImage::MetalImage(MetalResourceManager* owner, const MetalImageCreateInformation& createInformation, id<MTLTexture> texture, const GpuAllocation& allocation)
			: TMetalResource<IGpuImageResource>(owner, createInformation.DebugName, createInformation.FaceCount, createInformation.MipLevelCount, GetFullAspectFlags(createInformation.Usage, createInformation.Format)), mTexture(texture), mAllocation(allocation)
		{ }

		MetalSparseImage::MetalSparseImage(MetalResourceManager* owner, const MetalImageCreateInformation& createInformation, id<MTLTexture> texture, const GpuVirtualTextureLayout& pageLayout)
			: MetalImage(owner, createInformation, texture, GpuAllocation()), mPageLayout(pageLayout)
		{
			mIsSparse = true;
		}

		MetalImage::~MetalImage()
		{
			{
				Lock lock(mViewCacheMutex);
				mShaderReadViews.clear();
				mSubresourceViews.clear();
			}

			GetDevice().GetMemoryManager().FreeMemory(mTexture, mAllocation);
			mTexture = nullptr;
		}

		void MetalImage::SetName(const StringView& name)
		{
			if (mTexture == nullptr)
				return;

			const String nameCopy(name.data(), name.size());
			[mTexture setLabel:[NSString stringWithUTF8String:nameCopy.c_str()]];
		}

		id<MTLTexture> MetalImage::GetShaderReadView(MTLPixelFormat viewFormat)
		{
			if (mTexture == nil)
				return nil;

			if (viewFormat == [mTexture pixelFormat])
				return mTexture;

			Lock lock(mViewCacheMutex);

			const u32 key = (u32)viewFormat;
			auto existing = mShaderReadViews.find(key);
			if (existing != mShaderReadViews.end())
				return existing->second;

			const MTLPixelFormat parentFormat = [mTexture pixelFormat];

			const bool parentIsCombinedDS = (parentFormat == MTLPixelFormatDepth32Float_Stencil8) || (parentFormat == MTLPixelFormatDepth24Unorm_Stencil8);
			const bool viewIsSingleAspect = (viewFormat == MTLPixelFormatDepth32Float) || (viewFormat == MTLPixelFormatDepth16Unorm)
				|| (viewFormat == MTLPixelFormatStencil8) || (viewFormat == MTLPixelFormatX24_Stencil8) || (viewFormat == MTLPixelFormatX32_Stencil8);

			id<MTLTexture> view = nil;
			if (parentIsCombinedDS && viewIsSingleAspect)
			{
				const MTLTextureType textureType = [mTexture textureType];
				const bool isCube = textureType == MTLTextureTypeCube || textureType == MTLTextureTypeCubeArray;
				const NSUInteger sliceCount = [mTexture arrayLength] * (isCube ? 6 : 1);

				view = [mTexture newTextureViewWithPixelFormat:viewFormat textureType:textureType levels:NSMakeRange(0, [mTexture mipmapLevelCount]) slices:NSMakeRange(0, sliceCount)];
			}
			else
				view = [mTexture newTextureViewWithPixelFormat:viewFormat];

			if (view == nil)
			{
				B3D_LOG(Warning, LogRenderBackend, "Failed to create MTLTexture view with format {0}.", (u32)viewFormat);
				return nil;
			}

			mShaderReadViews[key] = view;
			return view;
		}

		id<MTLTexture> MetalImage::GetSubresourceView(const TextureSurface& surface, u32 residentMipLevel)
		{
			if (mTexture == nil)
				return nil;

			const u32 mipLevelCount = (u32)[mTexture mipmapLevelCount];
			const MTLTextureType parentType = [mTexture textureType];
			const bool isCube = parentType == MTLTextureTypeCube || parentType == MTLTextureTypeCubeArray;
			const u32 sliceCount = (u32)[mTexture arrayLength] * (isCube ? 6 : 1);

			B3D_ASSERT(surface.MipLevel + surface.MipLevelCount <= mipLevelCount && surface.Face + surface.FaceCount <= sliceCount);
			const u32 firstMip = surface.MipLevel;
			const u32 mipCount = surface.MipLevelCount;
			const u32 firstSlice = surface.Face;
			const u32 viewSliceCount = surface.FaceCount;

			const bool isMultisampled = parentType == MTLTextureType2DMultisample || parentType == MTLTextureType2DMultisampleArray;
			MTLTextureType viewType;
			switch (surface.ViewType)
			{
			case TextureViewType::Texture1D:
				viewType = MTLTextureType1D;
				break;
			case TextureViewType::Texture1DArray:
				viewType = MTLTextureType1DArray;
				break;
			case TextureViewType::Texture2DArray:
				viewType = isMultisampled ? MTLTextureType2DMultisampleArray : MTLTextureType2DArray;
				break;
			case TextureViewType::Texture3D:
				viewType = MTLTextureType3D;
				break;
			case TextureViewType::TextureCube:
				viewType = MTLTextureTypeCube;
				break;
			case TextureViewType::TextureCubeArray:
				viewType = MTLTextureTypeCubeArray;
				break;
			case TextureViewType::Texture2D:
			default:
				viewType = isMultisampled ? MTLTextureType2DMultisample : MTLTextureType2D;
				break;
			}

			// Views whose first mip level is resident don't clamp, and are cached with zero
			const u32 clampedMipLevel = residentMipLevel > firstMip ? residentMipLevel : 0;

			const bool coversWholeResource = firstMip == 0 && mipCount == mipLevelCount && firstSlice == 0 && viewSliceCount == sliceCount;
			if (coversWholeResource && viewType == parentType && clampedMipLevel == 0)
				return mTexture;

			Lock lock(mViewCacheMutex);

			B3D_ASSERT(clampedMipLevel < 256 && firstSlice < (1u << 18) && viewSliceCount < (1u << 18));
			const u64 key = ((u64)surface.ViewType << 60) | ((u64)firstMip << 52) | ((u64)mipCount << 44) | ((u64)clampedMipLevel << 36) | ((u64)firstSlice << 18) | (u64)viewSliceCount;
			auto existing = mSubresourceViews.find(key);
			if (existing != mSubresourceViews.end())
				return existing->second;

			id<MTLTexture> view = nil;
			if (clampedMipLevel == 0)
				view = [mTexture newTextureViewWithPixelFormat:[mTexture pixelFormat] textureType:viewType levels:NSMakeRange(firstMip, mipCount) slices:NSMakeRange(firstSlice, viewSliceCount)];
			else
			{
#if defined(__MAC_27_0) && __MAC_OS_X_VERSION_MAX_ALLOWED >= __MAC_27_0
				if (@available(macOS 27.0, *))
				{
					MTLTextureViewDescriptor* viewDescriptor = [[MTLTextureViewDescriptor alloc] init];
					viewDescriptor.pixelFormat = [mTexture pixelFormat];
					viewDescriptor.textureType = viewType;
					viewDescriptor.levelRange = NSMakeRange(firstMip, mipCount);
					viewDescriptor.sliceRange = NSMakeRange(firstSlice, viewSliceCount);

					// The minimum level of detail counts from the texture's first mip level, not the view's, and can't be past the view's last
					// mip level
					viewDescriptor.minLOD = (float)std::min(clampedMipLevel, firstMip + mipCount - 1);
					view = [mTexture newTextureViewWithDescriptor:viewDescriptor];
				}
#endif
			}

			if (view == nil)
			{
				B3D_LOG(Warning, LogRenderBackend, "Failed to create MTLTexture subresource view. Mips: [{0}, {1}), slices: [{2}, {3}).", firstMip, firstMip + mipCount, firstSlice, firstSlice + viewSliceCount);
				return nil;
			}

			mSubresourceViews[key] = view;
			return view;
		}

		MetalTexture::MetalTexture(MetalGpuDevice& gpuDevice, const TextureCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags)
			: Texture(createInformation, allocation, flags), mGpuDevice(gpuDevice)
		{ }

		MetalTexture::~MetalTexture()
		{
			if (mImage != nullptr)
				mImage->Destroy();
		}

		id<MTLTexture> MetalTexture::GetMetalTexture() const
		{
			return mImage != nullptr ? mImage->GetMetalHandle() : nil;
		}

		id<MTLTexture> MetalTexture::GetShaderReadView(MTLPixelFormat viewFormat)
		{
			return mImage != nullptr ? mImage->GetShaderReadView(viewFormat) : nil;
		}

		id<MTLTexture> MetalTexture::GetSubresourceView(const TextureSurface& surface, bool isStorage)
		{
			return mImage != nullptr ? mImage->GetSubresourceView(mProperties.ResolveSurface(surface, isStorage)) : nil;
		}

		id<MTLTexture> MetalTexture::GetSampledView(const TextureSurface& surface)
		{
			if (mImage == nullptr)
				return nil;

			const TextureSurface resolvedSurface = mProperties.ResolveSurface(surface, false);
			if (GetPageTable() == nullptr)
				return mImage->GetSubresourceView(resolvedSurface);

#if B3D_BUILD_TYPE_DEVELOPMENT
			ValidateResidentMipLevel(resolvedSurface);
#endif

			return mImage->GetSubresourceView(resolvedSurface, GetResidentMipLevel());
		}

		void MetalTexture::SetName(const StringView& name)
		{
			Texture::SetName(name);

			if (mImage != nullptr)
				mImage->SetName(name);
		}

		void MetalTexture::Initialize()
		{
			mImage = CreateImage();

			if (mImage == nullptr)
			{
				B3D_LOG(Error, LogRenderBackend, "MetalTexture allocation failed; skipping pixel upload for texture '{0}'. Texture is unusable.", GetName());
				return;
			}

			if (mImage->IsSparse())
				CreatePageTable(static_cast<MetalSparseImage*>(mImage)->GetPageLayout());

			Texture::Initialize();
		}

		void MetalTexture::RecreateInternalTexture()
		{
			MetalImage* newImage = CreateImage();

			if (mImage != nullptr)
				mImage->Destroy();

			mImage = newImage;
		}

		void MetalTexture::SwapInternalTexture(Texture& other)
		{
			std::swap(mImage, static_cast<MetalTexture&>(other).mImage);
		}

		MTLTextureDescriptor* MetalTexture::CreateDescriptor(id<MTLDevice> device, const TextureProperties& properties)
		{
			bool useSRGB = properties.UseHardwareSRGB;
			MTLPixelFormat mtlFormat = MetalUtility::GetPixelFormat(properties.Format, useSRGB);
			if (mtlFormat == MTLPixelFormatInvalid && useSRGB)
			{
				// Retry without sRGB; match the Vulkan backend's behavior where the linear variant
				// is used if the hardware cannot honor the sRGB request.
				B3D_LOG(Warning, LogRenderBackend, "MTLPixelFormat for format {0} unavailable in sRGB variant; falling back to linear.", (u32)properties.Format);
				useSRGB = false;
				mtlFormat = MetalUtility::GetPixelFormat(properties.Format, false);
			}

			if (mtlFormat == MTLPixelFormatInvalid)
			{
				B3D_LOG(Error, LogRenderBackend, "Cannot create MTLTexture: unsupported pixel format {0}.", (u32)properties.Format);
				return nil;
			}

			if (PixelUtility::IsCompressed(properties.Format) && ![device supportsBCTextureCompression])
			{
				B3D_LOG(Error, LogRenderBackend, "Cannot create compressed MTLTexture: this Apple GPU does not support BC texture compression.");
				return nil;
			}

			if (properties.Width == 0 || (properties.Type != TEX_TYPE_1D && properties.Height == 0) || (properties.Type == TEX_TYPE_3D && properties.Depth == 0))
			{
				B3D_LOG(Error, LogRenderBackend, "Cannot create an MTLTexture with a zero relevant dimension.");
				return nil;
			}

			const u32 width = properties.Width;
			const u32 height = properties.Type == TEX_TYPE_1D ? 1u : properties.Height;
			const u32 depth = properties.Type == TEX_TYPE_3D ? properties.Depth : 1u;
			const u32 mipCount = properties.MipMapCount + 1;
			const u32 sampleCount = std::max(1u, properties.SampleCount);

			if (properties.ArraySliceCount == 0)
			{
				B3D_LOG(Error, LogRenderBackend, "Cannot create MTLTexture with zero array slices.");
				return nil;
			}

			if ((properties.Type == TEX_TYPE_1D && (properties.Height > 1 || properties.Depth > 1)) ||
				((properties.Type == TEX_TYPE_2D || properties.Type == TEX_TYPE_CUBE_MAP) && properties.Depth > 1))
			{
				B3D_LOG(Error, LogRenderBackend, "MTLTexture dimensions do not match the requested texture type.");
				return nil;
			}

			if (properties.Type == TEX_TYPE_CUBE_MAP && width != height)
			{
				B3D_LOG(Error, LogRenderBackend, "Cannot create a non-square Metal cube texture ({0}x{1}).", width, height);
				return nil;
			}

			u32 maximumMipCount = 1;
			for (u32 maximumDimension = std::max(width, std::max(height, depth)); maximumDimension > 1; maximumDimension >>= 1)
				maximumMipCount++;

			if (mipCount > maximumMipCount)
			{
				B3D_LOG(Error, LogRenderBackend, "Cannot create MTLTexture with {0} mip levels; dimensions allow at most {1}.", mipCount, maximumMipCount);
				return nil;
			}

			if (sampleCount > 1 && ![device supportsTextureSampleCount:sampleCount])
			{
				B3D_LOG(Error, LogRenderBackend, "MTLDevice does not support texture sample count {0}.", sampleCount);
				return nil;
			}

			if (sampleCount > 1 && mipCount > 1)
			{
				B3D_LOG(Error, LogRenderBackend, "Metal does not support multisampled textures with mipmaps.");
				return nil;
			}

			if (sampleCount > 1 && properties.Type != TEX_TYPE_2D)
			{
				B3D_LOG(Error, LogRenderBackend, "Metal multisampling is supported only for 2D textures.");
				return nil;
			}

			MTLTextureDescriptor* descriptor = [[MTLTextureDescriptor alloc] init];
			descriptor.textureType = MetalUtility::GetTextureType(properties.Type, sampleCount, properties.ArraySliceCount);
			descriptor.pixelFormat = mtlFormat;
			descriptor.width = width;
			descriptor.height = height;
			descriptor.depth = depth;
			descriptor.mipmapLevelCount = mipCount;
			descriptor.sampleCount = sampleCount;
			descriptor.arrayLength = (properties.Type == TEX_TYPE_3D) ? 1 : properties.ArraySliceCount;

			MTLTextureUsage usage = MTLTextureUsageShaderRead;
			if (properties.Usage.IsSet(TextureUsageFlag::MutableFormat) || properties.Format == PF_D32_S8X24)
				usage |= MTLTextureUsagePixelFormatView;

			if (properties.Usage & TextureUsageFlag::RenderTarget)
				usage |= MTLTextureUsageRenderTarget;

			if (properties.Usage & TextureUsageFlag::DepthStencil)
				usage |= MTLTextureUsageRenderTarget;

			if (properties.Usage & TextureUsageFlag::AllowUnorderedAccessOnTheGPU)
				usage |= MTLTextureUsageShaderWrite;

			descriptor.usage = usage;
			descriptor.storageMode = MTLStorageModePrivate;
			descriptor.hazardTrackingMode = MTLHazardTrackingModeUntracked;

			if (properties.Usage.IsSet(TextureUsageFlag::Virtual))
				descriptor.placementSparsePageSize = MTLSparsePageSize64;

			return descriptor;
		}

		MetalImage* MetalTexture::CreateImage()
		{
			id<MTLDevice> device = mGpuDevice.GetMetalDevice();
			if (device == nil)
				return nullptr;

			MTLTextureDescriptor* descriptor = CreateDescriptor(device, mProperties);
			if (descriptor == nil)
				return nullptr;

			MetalGpuMemoryManager& memoryManager = mGpuDevice.GetMemoryManager();
			const bool isVirtual = mProperties.Usage.IsSet(TextureUsageFlag::Virtual);

			GpuAllocation allocation;
			id<MTLTexture> handle = nil;
			if (isVirtual)
			{
				handle = [device newTextureWithDescriptor:descriptor];

				if (handle != nil)
					memoryManager.GetResidencySet().Add(handle);
			}
			else
				handle = memoryManager.CreateTexture(descriptor, mRequestedAllocation, allocation);

			SetCurrentAllocation(allocation);

			if (handle == nil)
			{
				B3D_LOG(Error, LogRenderBackend, "Failed to create MTLTexture (format {0}, {1}x{2}).", (u32)mProperties.Format, mProperties.Width, mProperties.Height);
				return nullptr;
			}

			// The pages of a virtual texture are its sparse tiles
			GpuVirtualTextureLayout pageLayout;
			if (isVirtual && !TryGetSparseTextureLayout(mGpuDevice.GetMetalDevice(), handle, pageLayout))
			{
				B3D_LOG(Error, LogRenderBackend, "The tiles of virtual texture '{0}' don't fit the page order of virtual textures.", GetName());
				memoryManager.FreeMemory(handle, allocation);

				return nullptr;
			}

			const u32 mipCount = mProperties.MipMapCount + 1;

			MetalImageCreateInformation imageCreateInformation;
			imageCreateInformation.Type = mProperties.Type;
			imageCreateInformation.Format = mProperties.Format;
			imageCreateInformation.FaceCount = mProperties.Type == TEX_TYPE_3D ? 1u : mProperties.GetFaceCount();
			imageCreateInformation.MipLevelCount = mipCount;
			imageCreateInformation.Usage = mProperties.Usage;
			imageCreateInformation.DebugName = GetName();

			MetalImage* image;
			if (isVirtual)
				image = mGpuDevice.GetResourceManager().Create<MetalSparseImage>(imageCreateInformation, handle, pageLayout);
			else
				image = mGpuDevice.GetResourceManager().Create<MetalImage>(imageCreateInformation, handle, allocation);

			if (!GetName().empty())
				image->SetName(GetName());

			return image;
		}

		GpuQueueMask MetalTexture::GetUseMask(u32 mipLevel, u32 arrayLayer, GpuAccessFlags accessFlags) const
		{
			if (mImage == nullptr || mipLevel > mProperties.MipMapCount || arrayLayer >= (mProperties.Type == TEX_TYPE_3D ? 1u : mProperties.GetFaceCount()))
				return GpuQueueMask::kNone;

			return mImage->GetSubresourceUseInfo(arrayLayer, mipLevel, accessFlags);
		}

		u32 MetalTexture::GetBoundCount(u32 subresourceIdx) const
		{
			if (mImage == nullptr)
				return 0;

			u32 face, mipLevel;
			mProperties.MapFromSubresourceIndex(subresourceIdx, face, mipLevel);

			if (mProperties.Type == TEX_TYPE_3D)
				face = 0;

			return mImage->GetSubresourceBoundCount(face, mipLevel);
		}

		u32 MetalTexture::GetUseCount(u32 subresourceIdx) const
		{
			if (mImage == nullptr)
				return 0;

			u32 face, mipLevel;
			mProperties.MapFromSubresourceIndex(subresourceIdx, face, mipLevel);
			if (mProperties.Type == TEX_TYPE_3D)
				face = 0;

			return mImage->GetSubresourceUseCount(face, mipLevel);
		}

		GpuTextureMappedScope MetalTexture::Map(u32, u32, GpuMapOptions)
		{
			// Metal textures are always private-storage and therefore not directly mappable.
			return GpuTextureMappedScope();
		}

		void MetalTexture::Flush(u32, u32)
		{
			// No-op: private textures have no CPU-visible cache to flush.
		}

		void MetalTexture::Invalidate(u32, u32)
		{
			// No-op: private textures have no CPU-visible cache to invalidate.
		}
	} // namespace render
} // namespace b3d
