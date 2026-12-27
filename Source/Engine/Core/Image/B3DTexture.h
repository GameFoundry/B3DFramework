//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Resources/B3DResource.h"
#include "Resources/B3DIStreamable.h"
#include "Resources/B3DStreamingData.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/B3DGpuPageTable.h"
#include "GpuBackend/B3DGpuTextureSubresource.h"
#include "Image/B3DColor.h"
#include "Image/B3DPixelData.h"
#include "GpuBackend/B3DTextureView.h"
#include "Math/B3DVector3I.h"

namespace b3d
{
	/** @addtogroup Image
	 *  @{
	 */

	/** Flags that describe how a texture is used. */
	enum class B3D_SCRIPT_EXPORT(DocumentationGroup(Rendering)) TextureUsageFlag
	{
		/**
		 * Ensures the texture is placed into memory on the GPU device. This allows the GPU to access
		 * the texture quickly, but makes updating the texture slower. Required for GPU-writeable
		 * textures (render target, depth stencil or unordered access).
		 */
		StoreOnGPU B3D_SCRIPT_EXPORT(ExportName(Default)) = 1 << 0,

		/**
		 * Places the texture into CPU memory accessible to the GPU. This means the texture is faster
		 * to update from the CPU, but it's slower to access by the GPU. Not allowed for GPU-writeable
		 * textures (render target, depth stencil or unordered access).
		 */
		StoreOnCPUWithGPUAccess B3D_SCRIPT_EXPORT(ExportName(Dynamic)) = 1 << 1,

		/** Texture that can be rendered to by the GPU. Must be combined with StoreOnGPU flag. */
		RenderTarget B3D_SCRIPT_EXPORT(ExportName(Render)) = 1 << 9,

		/** Texture used as a depth/stencil buffer by the GPU. Must be combined with StoreOnGPU flag. */
		DepthStencil B3D_SCRIPT_EXPORT(ExportName(DepthStencil)) = 1 << 10,

		/**
		 * Ensures that the GPU can perform unordered write operations on the texture. Generally used
		 * for textures in compute operations. Must be combined with StoreOnGPU flag.
		 */
		AllowUnorderedAccessOnTheGPU B3D_SCRIPT_EXPORT(ExportName(LoadStore)) = 1 << 11,

		/**
		 * All texture data will also be cached in CPU memory for fast read access from the CPU. Only relevant for main
		 * thread textures, ignored for render thread textures.
		 */
		CPUCached B3D_SCRIPT_EXPORT(ExportName(CPUCached)) = 1 << 12,

		/**
		 * Indicates that the texture may be read by shaders on multiple GPU queues concurrently. Writes and transfer
		 * operations remain synchronized normally.
		 */
		AllowConcurrentQueueReads B3D_SCRIPT_EXPORT(ExportName(ConcurrentQueueReads)) = 1 << 13,

		/** Allows retrieving views of the texture using a different format than specified on creation. */
		MutableFormat B3D_SCRIPT_EXPORT(ExportName(MutableFormat)) = 1 << 14,

		/**
		 * Makes the texture readable by shaders through ResourceDescriptorHeap, at the index returned by render::Texture::GetBindlessIndex().
		 * The texture stays at rest: it cannot be aliased or transient, and CPU writes never discard its contents. GPU writes must return it
		 * to rest. Its index stays the same if GPU memory defragmentation moves it. Requires a device that supports bindless resources.
		 */
		Bindless B3D_SCRIPT_EXPORT(Exclude(true)) = 1 << 15,

		/**
		 * The texture is created without memory and only reserves its address range. Memory is committed by page through
		 * GpuDevice::GetPageMappingQueue(), passing render::Texture::GetPageTable(), laid out as render::Texture::GetVirtualLayout() describes.
		 * Contents of newly committed pages are undefined. Requires RSC_VIRTUAL_TEXTURES, a single sample 2D texture, cubemap or 3D texture (with
		 * GpuVirtualMemoryCapabilities::SupportsVolumeTextures) in a format the device supports for virtual textures, and no initial data. The
		 * texture cannot be transient.
		 */
		Virtual B3D_SCRIPT_EXPORT(Exclude(true)) = 1 << 16,

		/** Default setting suitable for majority of textures. */
		Default = StoreOnGPU
	};

	using TextureUsageFlags = Flags<TextureUsageFlag>;
	B3D_FLAGS_OPERATORS(TextureUsageFlag);

	/**	Texture mipmap options. */
	enum TextureMipmap
	{
		MIP_UNLIMITED = 0x7FFFFFFF /**< Create all mip maps down to 1x1. */
	};

	/** Information about a Texture. */
	struct TextureInformation
	{
		/** Optional name of the texture. Used primarily for easier debugging. */
		String Name;

		/** Type of the texture. */
		TextureType Type = TEX_TYPE_2D;

		/** Format of pixels in the texture. */
		PixelFormat Format = PF_RGBA8;

		/** Width of the texture in pixels. */
		u32 Width = 1;

		/** Height of the texture in pixels. */
		u32 Height = 1;

		/** Depth of the texture in pixels (Must be 1 for 2D textures). */
		u32 Depth = 1;

		/** Number of mip-maps the texture has. This number excludes the full resolution map. */
		u32 MipMapCount = 0;

		/** Describes how the caller plans on using the texture in the pipeline. */
		TextureUsageFlags Usage = TextureUsageFlag::Default;

		/** If true the texture data is assumed to be in SRGB space and will be converted back to linear space when sampled on GPU. */
		bool UseHardwareSRGB = false;

		/** Number of samples per pixel. Set to 1 or 0 to use the default of a single sample per pixel. */
		u32 SampleCount = 0;

		/** Number of texture slices to create if creating a texture array. Ignored for 3D textures. */
		u32 ArraySliceCount = 1;

		/**Color the texture is cleared to whenever it is cleared as a color attachment. Only relevant for textures with TextureUsageFlag::RenderTarget. */
		Color ClearColor = Color::kZero;

		/** Value the texture is cleared to whenever its depth is cleared. Only relevant for textures with TextureUsageFlag::DepthStencil. */
		float ClearDepth = 1.0f;

		/** Value the texture is cleared to whenever its stencil is cleared. Only relevant for textures with TextureUsageFlag::DepthStencil. */
		u8 ClearStencil = 0;
	};

	/** Descriptor structure used for initialization of a Texture. */
	struct TextureCreateInformation : TextureInformation
	{
		TextureCreateInformation() = default;
		TextureCreateInformation(const TextureInformation& other)
			:TextureInformation(other)
		{ }

		/** Describes a texture with the dimensions and format of @p pixelData. Pass the pixels separately to Texture::Create() to upload them. */
		B3D_EXPORT static TextureCreateInformation CreateFromPixelData(const PixelData& pixelData);

		/** Returns the information of a 2D texture with a single sample and no mipmaps. */
		B3D_EXPORT static TextureCreateInformation Create2D(PixelFormat format, u32 width, u32 height, TextureUsageFlags usage = TextureUsageFlag::Default);
	};

	/** Structure used for specifying information about a texture copy operation. */
	struct TextureCopyInformation
	{
		/**
		 * Face from which to copy. This can be an entry in an array of textures, or a single face of a cube map. If cubemap
		 * array, then each array entry takes up six faces.
		 */
		u32 SourceFace = 0;

		/** Mip level from which to copy. */
		u32 SourceMip = 0;

		/** Pixel volume from which to copy from. This defaults to all pixels of the face. */
		PixelVolume SourceVolume = PixelVolume(0, 0, 0, 0, 0, 0);

		/**
		 * Face to which to copy. This can be an entry in an array of textures, or a single face of a cube map. If cubemap
		 * array, then each array entry takes up six faces.
		 */
		u32 DestinationFace = 0;

		/** Mip level to which to copy. */
		u32 DestinationMip = 0;

		/** Number of faces to copy. */
		u32 FaceCount = 1; 

		/**
		 * Coordinates to write the source pixels to. The destination texture must have enough pixels to fit the entire
		 * source volume.
		 */
		Vector3I DestinationPosition;

		B3D_EXPORT static const TextureCopyInformation kDefault;
	};

	/** Structure used for specifying information about a texture blit operation. */
	struct TextureBlitInformation
	{
		/**
		 * Face from which to blit. This can be an entry in an array of textures, or a single face of a cube map. If cubemap
		 * array, then each array entry takes up six faces.
		 */
		u32 SourceFace = 0;

		/** Mip level from which to blit. */
		u32 SourceMip = 0;

		/** Pixel volume from which to blit from. This defaults to all pixels of the face. */
		PixelVolume SourceVolume = PixelVolume(0, 0, 0, 0, 0, 0);

		/**
		 * Face to which to blit. This can be an entry in an array of textures, or a single face of a cube map. If cubemap
		 * array, then each array entry takes up six faces.
		 */
		u32 DestinationFace = 0;

		/** Mip level to which to blit. */
		u32 DestinationMip = 0;

		/** Number of faces to blit. */
		u32 FaceCount = 1; 

		/** Pixel volume to which to blit to. This defaults to all pixels of the face. */
		PixelVolume DestinationVolume = PixelVolume(0, 0, 0, 0, 0, 0);

		B3D_EXPORT static const TextureBlitInformation kDefault;
	};

	/** Properties of a Texture. Shared between main and render thread counterparts of a Texture. */
	struct TextureProperties : TextureInformation
	{
	public:
		TextureProperties() = default;
		B3D_EXPORT TextureProperties(const TextureCreateInformation& createInformation);

		/**	Returns true if the texture has an alpha layer. */
		B3D_EXPORT bool HasAlpha() const;

		/**
		 * Returns the number of faces this texture has. This includes array slices (if texture is an array texture),
		 * as well as cube-map faces.
		 */
		B3D_EXPORT u32 GetFaceCount() const;

		/** Resolves @p surface of this texture. See ResolveSurface(const TextureSurface&, TextureType, u32, u32, bool). */
		TextureSurface ResolveSurface(const TextureSurface& surface, bool isStorage) const
		{
			return ResolveSurface(surface, Type, GetFaceCount(), MipMapCount + 1, isStorage);
		}

		/**
		 * Resolves @p surface into an explicit one: zero mip level and face counts become the remaining counts, and the default view type
		 * becomes the type it stands for (see TextureViewType::Default).
		 *
		 * @param	surface			Surface to resolve.
		 * @param	type			Type of the texture.
		 * @param	faceCount		Number of faces of the texture. See GetFaceCount().
		 * @param	mipLevelCount	Number of mip levels of the texture, including the full resolution one.
		 * @param	isStorage		True if the surface is viewed for storage (unordered access), rather than sampled.
		 */
		B3D_EXPORT static TextureSurface ResolveSurface(const TextureSurface& surface, TextureType type, u32 faceCount, u32 mipLevelCount, bool isStorage);

		/**
		 * Checks that GPU programs can access @p surface of this texture on every backend, and logs an error if not. The surface must be
		 * within the texture, and its resolved view type (see ResolveSurface()) must suit the texture:
		 *  - 1D views need a 1D texture, 2D views a 2D texture or a cube map, 3D views a 3D texture, and cube views a cube map.
		 *  - Non-array views (1D, 2D and cube) can only view the first slice or cube.
		 *  - Cube views must view whole cubes, and cannot be storage views.
		 *  - Textures with multiple samples can only have 2D views.
		 */
		B3D_EXPORT bool ValidateSurface(const TextureSurface& surface, bool isStorage) const;

		/**
		 * Allocates a buffer that exactly matches the format of the texture described by these properties, for the provided
		 * face and mip level. This is a helper function, primarily meant for creating buffers when reading from, or writing
		 * to a texture.
		 *
		 * @note	Thread safe.
		 */
		B3D_EXPORT TShared<PixelData> AllocBuffer(u32 face, u32 mipLevel) const;

		/**
		 * Maps a sub-resource index to an exact face and mip level. Sub-resource indexes are used when reading or writing
		 * to the resource.
		 */
		B3D_EXPORT void MapFromSubresourceIndex(u32 subresourceIndex, u32& outFace, u32& outMip) const;

		/** Map a face and a mip level to a sub-resource index you can use for updating or reading a specific sub-resource. */
		B3D_EXPORT u32 MapToSubresourceIndex(u32 face, u32 mip) const;

	protected:
		friend class TextureRTTI;
		friend class Texture;
	};

	/**
	 * Describes one subresource of an image, and the layout of its data in a buffer, for copies between native resources. See
	 * render::TextureUtility::GetImageCopyInformation().
	 */
	struct GpuImageCopyInformation
	{
		u32 MipLevel = 0;
		u32 ArrayLayer = 0;
		u32 Width = 1; /**< Width of the mip level, in texels. */
		u32 Height = 1; /**< Height of the mip level, in texels. */
		u32 Depth = 1; /**< Depth of the mip level, in texels. */
		PixelFormat Format = PF_UNKNOWN; /**< Format of the image's data. */
		TextureType Type = TEX_TYPE_2D;
		u32 SampleCount = 1;
		u32 BufferOffset = 0; /**< Offset of the data in the buffer, in bytes. */
		ImageSubresourcePitch BufferPitch; /**< Layout of the data in the buffer, see render::Texture::GetStagingBufferPitchForSubresource(). */
	};

	/**
	 * RAII wrapper returned by Texture::Map operation. Contains PixelData with mapped memory buffer.
	 * Automatically flushes on destruction for write operations. Move-only semantics.
	 * The render thread variant prevents the texture from moving to other memory and from having its native resource replaced
	 * while the scope is active (see GpuRelocationLock).
	 * Templated to support both main thread and render thread variants.
	 */
	template <bool IsRenderProxy>
	class TGpuTextureMappedScope
	{
	public:
		using TextureType = CoreVariantType<render::Texture, IsRenderProxy>;

		TGpuTextureMappedScope() = default;

		TGpuTextureMappedScope(PixelData pixelData, TShared<TextureType> texture, GpuTextureSubresource subresource, GpuMapOptions options)
			: mPixelData(std::move(pixelData)), mTexture(std::move(texture)), mSubresource(subresource), mOptions(options)
		{
			if constexpr(IsRenderProxy)
			{
				mRelocationLock = mTexture->LockRelocation();

				IGpuResource* const gpuResource = mTexture->GetGpuResource();
				if(mOptions.IsSet(GpuMapOption::Write) && gpuResource != nullptr)
					gpuResource->AsImage()->NotifySubresourceWrittenOutsideCommandBuffers(mSubresource.ArrayLayer, mSubresource.MipLevel);
			}
		}

		TGpuTextureMappedScope(TGpuTextureMappedScope&& other) noexcept
			: mPixelData(std::move(other.mPixelData)), mTexture(std::move(other.mTexture)), mSubresource(other.mSubresource), mOptions(other.mOptions), mRelocationLock(std::move(other.mRelocationLock))
		{
			other.mTexture = nullptr;
		}

		TGpuTextureMappedScope& operator=(TGpuTextureMappedScope&& other) noexcept
		{
			if(this != &other)
			{
				Unmap();
				mPixelData = std::move(other.mPixelData);
				mTexture = std::move(other.mTexture);
				mSubresource = other.mSubresource;
				mOptions = other.mOptions;
				mRelocationLock = std::move(other.mRelocationLock);
				other.mTexture = nullptr;
			}
			return *this;
		}

		TGpuTextureMappedScope(const TGpuTextureMappedScope&) = delete;
		TGpuTextureMappedScope& operator=(const TGpuTextureMappedScope&) = delete;

		~TGpuTextureMappedScope() { Unmap(); }

		/** Explicitly releases the mapping. Safe to call multiple times. Flushes if write mapping. */
		void Unmap()
		{
			if(mTexture != nullptr && mPixelData.GetData() != nullptr)
			{
				if(mOptions.IsSet(GpuMapOption::Write))
				{
					if constexpr(IsRenderProxy)
						mTexture->Flush(mSubresource.MipLevel, mSubresource.ArrayLayer);
					else
						mTexture->MarkRenderProxyDataDirty();
				}

				mTexture = nullptr;
				mPixelData.SetExternalBuffer(nullptr);
			}

			mRelocationLock.Release();
		}

		/** Returns the PixelData containing the mapped memory buffer. */
		PixelData& GetPixelData() { return mPixelData; }
		const PixelData& GetPixelData() const { return mPixelData; }

		/** Returns the texture being mapped. */
		const TShared<TextureType>& GetTexture() const { return mTexture; }

		/** Returns the subresource being mapped. */
		const GpuTextureSubresource& GetSubresource() const { return mSubresource; }

		/** Returns true if the mapping is valid. */
		bool IsValid() const { return mTexture != nullptr && mPixelData.GetData() != nullptr; }
		explicit operator bool() const { return IsValid(); }

	private:
		PixelData mPixelData;
		TShared<TextureType> mTexture;
		GpuTextureSubresource mSubresource;
		GpuMapOptions mOptions;
		GpuRelocationLock mRelocationLock; /**< Keeps the memory in mPixelData valid. Always empty on the main thread. */
	};

	using GpuTextureMappedScope = TGpuTextureMappedScope<false>;

	/**
	 * Abstract class representing a texture. Specific render systems have their own Texture implementations. Internally
	 * represented as one or more surfaces with pixels in a certain number of dimensions, backed by a hardware buffer.
	 *
	 * @note	Main thread.
	 */
	class B3D_SCRIPT_EXPORT(DocumentationGroup(Rendering)) Texture : public Resource, public IStreamable
	{
	public:
		/**
		 * Replaces one mip level of one face. Uploads may share @p data for reading. Do not modify the pixels until
		 * all writes have completed.
		 *
		 * With TextureUsageFlag::CPUCached the texture takes shared ownership of @p data as its read-only CPU copy.
		 * Make a deep copy first if you need to edit the pixels independently.
		 *
		 * @param	data				Pixels matching the size and format of the mip level.
		 * @param	face				Face or array layer to write.
		 * @param	mipLevel			Mip level to write, starting at zero for the largest.
		 * @param	discardEntireBuffer	Allow discarding the previous contents of the texture.
		 * @return						An operation that completes once the render thread has finished reading the pixels.
		 */
		B3D_EXPORT TAsyncOp<void> WriteData(const TShared<const PixelData>& data, u32 face = 0, u32 mipLevel = 0, bool discardEntireBuffer = false);

		/**
		 * Reads GPU data into @p data. The destination must match the resource and be available for exclusive use.
		 * Wait for the returned operation before accessing the destination.
		 */
		B3D_EXPORT TAsyncOp<void> ReadData(const TShared<PixelData>& data, u32 face = 0, u32 mipLevel = 0);

		/**
		 * Reads internal texture data into a newly allocated buffer.
		 *
		 * @param	face		Texture face to read from.
		 * @param	mipLevel	Mipmap level to read from.
		 * @return				Async operation object that will contain the buffer with the data once the operation
		 *						completes.
		 *
		 * @note This is an @ref asyncMethod "asynchronous method".
		 */
		B3D_SCRIPT_EXPORT(ExportName(GetGPUPixels))
		B3D_EXPORT TAsyncOp<TShared<PixelData>> ReadData(u32 face = 0, u32 mipLevel = 0);

		/**
		 * Returns the read-only CPU copy of a mip level, or null before its first write or without TextureUsageFlag::CPUCached.
		 * Writes replace this copy. Use ReadData() to see changes made directly on the render thread or GPU.
		 */
		B3D_EXPORT TShared<const PixelData> GetCachedData(u32 face = 0, u32 mipLevel = 0) const;

		/** Copies the cached pixels into a matching buffer. An unwritten mip level reads as zeroes. Requires TextureUsageFlag::CPUCached. */
		B3D_EXPORT void ReadCachedData(PixelData& data, u32 face = 0, u32 mipLevel = 0) const;

		/**	Returns properties that contain information about the texture. */
		const TextureProperties& GetProperties() const { return mProperties; }

		/************************************************************************/
		/* 								STATICS		                     		*/
		/************************************************************************/

		/**
		 * Creates a texture and optionally writes @p initialData to mip zero of the first face. Virtual textures require
		 * memory to be committed before writing, so create them without initial data.
		 *
		 * Treat the pixels as read-only during upload. With TextureUsageFlag::CPUCached the texture retains them as its
		 * CPU copy. Make a deep copy first if you need to edit them independently. See WriteData().
		 */
		B3D_EXPORT static HTexture Create(const TextureCreateInformation& createInformation, const TShared<const PixelData>& initialData = nullptr);

		/** Creates a texture matching @p initialData and uploads it. Treat the pixels as read-only until the upload completes. */
		B3D_EXPORT static HTexture Create(const TShared<const PixelData>& initialData);

		/** @name Internal
		 *  @{
		 */

		/** @copydoc Create(const TextureCreateInformation&, const TShared<const PixelData>&) */
		B3D_EXPORT static TShared<Texture> CreateShared(const TextureCreateInformation& createInformation, const TShared<const PixelData>& initialData = nullptr);

		/** @copydoc Create(const TShared<const PixelData>&) */
		B3D_EXPORT static TShared<Texture> CreateShared(const TShared<const PixelData>& initialData);

		/** Creates an empty texture with default parameters. Requires an explicit call to Initialize() before use. Primarily intended for deserialization. */
		B3D_EXPORT static TShared<Texture> CreateEmpty();

		/**
		 * @copydoc IStreamable::CreateStreamingData
		 *
		 * Creates a TextureStreamingData for each face and mip level, except that each face's mip levels smaller than
		 * kStreamingDataMipTailByteCountThreshold bytes share one. Reads the pixels from the CPU copy if the texture keeps one
		 * (TextureUsageFlag::CPUCached), otherwise from the GPU. Must not be called on the render thread.
		 */
		B3D_EXPORT Vector<TShared<StreamingData>> CreateStreamingData(const Vector<StreamingDataPackageEntry>& previousStreamingData) override;

		/**
		 * @copydoc IStreamable::LoadStreamingData
		 *
		 * With StreamingDataLoadFlag::StreamIn, supply disjoint mip levels. For a virtual texture, supply the same consecutive
		 * levels on every face, down to the coarsest level or up to the start of the resident chain. The load commits their
		 * pages and makes the levels resident on success. Finish one load before changing residency again.
		 *
		 * @note	Data that isn't in the generic format only loads with StreamingDataLoadFlag::StreamIn, into a single-sample texture that is only
		 *			used for sampling and has no CPU copy.
		 */
		B3D_EXPORT TAsyncOp<Result> LoadStreamingData(TArrayView<const StreamingDataSource> sources, StreamingDataLoadFlags flags) override;

		/** @} */

	protected:
		friend class TextureManager;

		/**
		 * A face's mip levels smaller than this many bytes are stored together, in one TextureStreamingData (see CreateStreamingData()). The
		 * page size of partially resident textures: the GPU keeps their levels smaller than a page together too, in the packed mip tail.
		 */
		static constexpr u32 kStreamingDataMipTailByteCountThreshold = kGpuPageSize;

		B3D_EXPORT Texture(const TextureCreateInformation& createInformation);

		B3D_EXPORT TShared<render::RenderProxy> CreateRenderProxy() const override;

		/** Calculates the size of the texture, in bytes. */
		B3D_EXPORT u32 CalculateSize() const;

		/** Retains the latest CPU copy of a face and mip level. */
		B3D_EXPORT void CacheCPUPixelData(const TShared<const PixelData>& data, u32 face, u32 mipLevel);

		Vector<TShared<const PixelData>> mCPUSubresourceData;
		TextureProperties mProperties;

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		Texture() = default; // Serialization only

		friend class TextureRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** StreamingData of a Texture: the pixels of one face's consecutive mip levels. Its TextureStreamingMetaData describes which. */
	class TextureStreamingData : public StreamingData
	{
	public:
		/** Creates StreamingData that holds @p data, which @p metaData describes. */
		B3D_EXPORT static TShared<TextureStreamingData> CreateShared(TShared<TextureStreamingMetaData> metaData, TShared<MemoryDataStream> data);

	private:
		TextureStreamingData(TShared<TextureStreamingMetaData> metaData, TShared<MemoryDataStream> data);

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		friend class TextureStreamingDataRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/**
	 * Describes one TextureStreamingData: consecutive mip levels of one face of a texture. Its bytes are those mip levels in order, largest
	 * first, each laid out as a PixelData of that level's size in PixelFormat, with no padding between them.
	 */
	class TextureStreamingMetaData : public StreamingMetaData
	{
	public:
		TextureStreamingMetaData() = default;
		B3D_EXPORT TextureStreamingMetaData(u32 face, u32 firstMipLevel, u32 mipLevelCount, b3d::PixelFormat pixelFormat);

		u32 Face = 0; /**< Face of the texture, numbered as Texture::ReadData() and Texture::WriteData() number them. */
		u32 FirstMipLevel = 0; /**< Largest mip level held. */
		u32 MipLevelCount = 1; /**< Number of mip levels held, from FirstMipLevel down. */

		/** Format of the pixels. Can differ from the format of a loaded texture: a load changes the texture's format to one the GPU supports. */
		b3d::PixelFormat PixelFormat = PF_UNKNOWN;

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		friend class TextureStreamingMetaDataRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** @} */

	namespace render
	{
		class FrameGraph;

		/** @addtogroup Renderer
		 *  @{
		 */

		using GpuTextureMappedScope = TGpuTextureMappedScope<true>;

		/**
		 * Render thread counterpart of a b3d::Texture.
		 *
		 * @note	Render thread.
		 */
		class Texture : public RenderProxy
		{
		public:
			/**
			 * Constructs a texture whose native resource is created at @p allocation, with the creation @p flags. See
			 * GpuDevice::CreateTexture(const TextureCreateInformation&, const GpuAllocation&, GpuObjectCreateFlags).
			 */
			B3D_EXPORT Texture(const TextureCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags);
			virtual ~Texture() {}

			/**
			 * Creates a texture on the primary GPU device with the dimensions and format of @p initialData.
			 * The pixels can be reused on return. Returns null if the device is unavailable or creation fails.
			 */
			B3D_EXPORT static TShared<Texture> Create(const PixelData& initialData);

			B3D_EXPORT void Initialize() override;
			B3D_EXPORT void Destroy() override;

			/** Assigns an name to the image, primarily used for easier debugging. */
			virtual void SetName(const StringView& name) { mName = name; }

			/** Returns the name of the image. Primarily used for debugging purposes. */
			const String& GetName() const { return mName; }
			
			/** Returns the pixel format this texture is using. This may be different from the requested format in case the device doesn't support it. */
			virtual PixelFormat GetSupportedFormat() const { return mProperties.Format; }

			/**
			 * Maps a texture subresource for CPU access.
			 *
			 * @param mipLevel		Mipmap level to map.
			 * @param arrayLayer	Texture array layer (or cubemap face, or depth slice) to map.
			 * @param options		Specifies read/write intent for the mapping.
			 * @return				RAII scope containing PixelData with mapped memory.
			 *
			 * @note Only works for directly mappable textures (StoreOnCPUWithGPUAccess with LINEAR tiling).
			 * @note Returns invalid scope if texture is not directly mappable, see IsMappable().
			 */
			virtual GpuTextureMappedScope Map(u32 mipLevel, u32 arrayLayer, GpuMapOptions options) = 0;

			/** Returns the GPU device this texture belongs to. */
			virtual GpuDevice& GetDevice() const = 0;

			/**
			 * Flushes CPU writes to the specified subresource to make them visible to the GPU.
			 * Only relevant for directly mappable textures with non-coherent memory.
			 *
			 * @param mipLevel		Mipmap level to flush.
			 * @param arrayLayer	Array layer (or cubemap face, or depth slice) to flush.
			 */
			virtual void Flush(u32 mipLevel, u32 arrayLayer) {}

			/**
			 * Invalidates GPU writes to the specified subresource to make them visible to the CPU.
			 * Only relevant for directly mappable textures with non-coherent memory.
			 *
			 * @param mipLevel		Mipmap level to invalidate.
			 * @param arrayLayer	Array layer (or cubemap face, or depth slice) to invalidate.
			 */
			virtual void Invalidate(u32 mipLevel, u32 arrayLayer) {}

			/** Returns true if Map() can give the CPU access to the texture's memory. */
			bool IsMappable() const { return mMappedMemory != nullptr; }

			/**
			 * Returns which GPU queues are currently using the specified subresource.
			 * @param mipLevel		Mipmap level.
			 * @param arrayLayer	Texture array layer (or cubemap face, or depth slice).
			 * @param accessFlags	Filter by read/write access type.
			 */
			virtual GpuQueueMask GetUseMask(u32 mipLevel, u32 arrayLayer, GpuAccessFlags accessFlags = GpuAccessFlag::Read | GpuAccessFlag::Write) const = 0;

			/**
			 * Number of recorded-but-not-yet-submitted command buffers currently referencing the given subresource.
			 * Subresource index can be retrieved via TextureProperties::MapToSubresourceIndex.
			 */
			virtual u32 GetBoundCount(u32 subresourceIdx = 0) const = 0;

			/** Number of in-flight submissions currently referencing the given subresource. */
			virtual u32 GetUseCount(u32 subresourceIdx = 0) const = 0;

			/** Returns the resource that tracks the GPU use of the whole texture, or null if the backend tracks none. */
			virtual IGpuResource* GetGpuResource() const { return nullptr; }

			/** Returns the page table of a virtual texture (see TextureUsageFlag::Virtual), or null if the texture isn't virtual or initialized. */
			GpuPageTable* GetPageTable() const { return mPageTable.get(); }

			/** Returns how the pages of a virtual texture map to its mip levels, array layers and tiles, or null if the texture isn't virtual or initialized. */
			B3D_EXPORT const GpuVirtualTextureLayout* GetVirtualLayout() const;

			/** Returns the finest mip level shaders sample, see SetResidentMipLevel(). */
			u32 GetResidentMipLevel() const { return mResidentMipLevel; }

			/**
			 * Sets the finest mip level that shaders sample a virtual texture at. Sampling clamps the level of detail to it, through parameter
			 * sets and bindless slots, while the mip levels and dimensions shaders see stay those of the whole texture. Loads of a texel aren't
			 * clamped: shaders that load from a virtual texture must clamp the mip level themselves. Storage views ignore the level.
			 *
			 * Every page of @p mipLevel and the coarser mip levels, in every array layer, must be committed. A virtual texture starts at its
			 * coarsest mip level, and textures that aren't virtual stay at mip level 0.
			 *
			 * Parameter sets bound after the call sample with the new level. Bindless slots change at the end of the frame, and work recorded
			 * before then reads with the previous level, so the pages of a mip level this call stops sampling may be decommitted in the same
			 * frame (see GpuPageMappingQueue::Decommit()).
			 */
			B3D_EXPORT void SetResidentMipLevel(u32 mipLevel);

			/**
			 * Returns the finest mip level that work of the current frame may sample. Same as GetResidentMipLevel(), except in a frame in which
			 * SetResidentMipLevel() stopped sampling finer mip levels, since work of that frame may still sample those.
			 *
			 * @note Render thread only.
			 */
			B3D_EXPORT u32 GetFinestSampledMipLevel() const;

			/**
			 * Returns true if the texture is fixed to the memory it was created at. Such a texture never recreates its native resource or
			 * moves to other memory.
			 */
			bool HasFixedLocation() const { return !mRequestedAllocation.IsPending(); }

			/** Returns true if the texture shares its memory with other resources over time. See GpuObjectCreateFlag::Aliased. */
			bool IsAliased() const { return mIsAliased; }

			/** Prevents relocation and native resource replacement while the returned lock is held. See GpuRelocationLock. */
			[[nodiscard]] GpuRelocationLock LockRelocation() { return GpuRelocationLock(GetDevice(), GetShared(), mRelocationLockCount); }

			/** Returns true while at least one relocation lock is held. */
			bool IsRelocationLocked() const { return mRelocationLockCount.load() != 0; }

			/**
			 * Returns the index of a view of the whole texture in the bindless resource heap, or kGpuBindlessInvalidIndex if the texture
			 * wasn't created with TextureUsageFlag::Bindless or isn't initialized. The index is valid until the texture is destroyed.
			 */
			u32 GetBindlessIndex() const { return mBindlessSlots.GetDefaultIndex(); }

			/**
			 * Returns the bindless resource heap index of a view of @p surface, allocating it on first request. Returns
			 * kGpuBindlessInvalidIndex if the texture isn't bindless or the heap is full.
			 *
			 * @note	Render thread only.
			 */
			u32 GetOrCreateBindlessIndex(const TextureSurface& surface) { return mBindlessSlots.GetOrCreateIndex(GpuBindlessResourceView(*this, surface)); }

			/**
			 * @name Internal
			 * @{
			 */

			/**
			 * Moves the texture to @p allocation. An initialized texture recreates its native resource there and loses its contents, and
			 * views of the old native resource are no longer valid. The old native resource is released once the GPU finishes using it.
			 * An uninitialized texture is created there once initialized. The texture must have no relocation locks.
			 *
			 * @param	allocation	Memory to create the native resource at. Rules match GpuDevice::CreateTexture(const TextureCreateInformation&,
			 *						const GpuAllocation&, GpuObjectCreateFlags), except that the memory requirements are not checked.
			 * @param	flags		GpuObjectCreateFlag::Aliased if the memory is shared with other resources over time. Other flags are ignored.
			 */
			B3D_EXPORT void SetAllocation(const GpuAllocation& allocation, GpuObjectCreateFlags flags);

			/**
			 * Returns a number that changes whenever native descriptors created from the texture go out of date: its native resource is
			 * created or replaced, or a property its views depend on changes, such as the resident mip level. A descriptor is current for as
			 * long as the number equals the one read when the descriptor was resolved.
			 */
			u32 GetChangeStamp() const { return mChangeStamp; }

#if B3D_BUILD_TYPE_DEVELOPMENT
			/**
			 * Marks the texture as unplaced: a transient resource allocator returned it without memory for its next use. Accessing a marked texture
			 * on the GPU is invalid. Development builds only.
			 */
			void SetUnplaced(bool unplaced) { mIsUnplaced.store(unplaced, std::memory_order_relaxed); }

			/** Returns true if the texture is marked with SetUnplaced(). Development builds only. */
			bool IsUnplaced() const { return mIsUnplaced.load(std::memory_order_relaxed); }
#endif

			/**
			 * Registers the texture as resource @p resourceIndex of a frame graph, or unregisters it if @p resourceIndex is ~0u. The texture
			 * is a resource of at most one frame graph. See FrameGraph.
			 */
			void SetFrameGraphResourceIndex(u32 resourceIndex) { mFrameGraphResourceIndex = resourceIndex; }

			/** Returns the index of the texture among the resources of its frame graph, or ~0u if it is a resource of none. */
			u32 GetFrameGraphResourceIndex() const { return mFrameGraphResourceIndex; }

#if B3D_BUILD_TYPE_DEVELOPMENT
			/** Sets the id of the frame graph the texture is a resource of, or zero if none, so graphs detect resources of other graphs. */
			void SetFrameGraphId(u32 graphId) { mFrameGraphId = graphId; }

			/** Returns the id set by SetFrameGraphId(). */
			u32 GetFrameGraphId() const { return mFrameGraphId; }
#endif

			/** @} */

			/**	Returns properties that contain information about the texture. */
			const TextureProperties& GetProperties() const { return mProperties; }

			/**
			 * Returns the pitch (in pixels, see ImageSubresourcePitch) that staging buffers must be laid out with when
			 * transferring data to or from the specified subresource via GpuCommandBuffer::CopyBufferToTexture or
			 * CopyTextureToBuffer. Defaults to tightly packed rows; backends whose copy operations mandate padded row
			 * placement override this.
			 */
			B3D_EXPORT virtual ImageSubresourcePitch GetStagingBufferPitchForSubresource(u32 face, u32 mipLevel) const;

			/************************************************************************/
			/* 								TEXTURE VIEW                      		*/
			/************************************************************************/

			/**
			 * Requests a texture view for the specified mip and array ranges. Returns an existing view of one for the specified
			 * ranges already exists, otherwise creates a new one. You must release all views by calling ReleaseView() when done.
			 *
			 * @param	surface		Texture surface to create a view for.
			 * @param	usage		Usage of the texture view.
			 *
			 * @note	Render thread only.
			 */
			B3D_EXPORT TShared<TextureView> RequestView(const TextureSurface& surface, GpuViewUsage usage);

			/** Returns a plain white texture. */
			B3D_EXPORT static TShared<Texture> kWhite;

			/** Returns a plain black texture. */
			B3D_EXPORT static TShared<Texture> kBlack;

			/** Returns a plain pink texture. */
			B3D_EXPORT static TShared<Texture> kPink;

			/** Returns a plain normal map texture with normal pointing up (in Y direction). */
			B3D_EXPORT static TShared<Texture> kNormal;

		protected:
			friend class b3d::GpuTransferQueue;
			friend class GpuCommandBuffer;

			/** Recreates the underlying texture. Note this will clear all currently written data. Old texture will be released once its done being used. */
			virtual void RecreateInternalTexture() = 0;

			/** Exchanges the native texture, and all state derived from it, with @p other, a texture of the same description. See Relocate(). */
			virtual void SwapInternalTexture(Texture& other) = 0;

			/**
			 * Sets the allocation the native texture lives in. Backends call it after creating a native texture, before destroying the previous
			 * one. If the texture can move (see HasFixedLocation()) and the allocator supports defragmentation, registers the texture as the
			 * allocation's owner, see GpuMemoryDefragmenter.
			 */
			B3D_EXPORT void SetCurrentAllocation(const GpuAllocation& allocation);

			/**
			 * Changes the change stamp (see GetChangeStamp()) and updates the bindless slots, after the native descriptors created from the
			 * texture went out of date. Render thread only, unless it leaves the bindless slots as they are.
			 *
			 * @param	flags					What changed. GpuDescriptorChangeFlag::ViewProperties rewrites the bindless slots from their views.
			 * @param	previousNativeResource	With GpuDescriptorChangeFlag::NativeResource, the native resource that was replaced, if the
			 *									bindless slots should move from it to the current one. Null leaves the slots as they are, which
			 *									is only valid for a texture without bindless slots.
			 */
			B3D_EXPORT void NotifyDescriptorsChanged(GpuDescriptorChangeFlags flags, IGpuResource* previousNativeResource = nullptr);

#if B3D_BUILD_TYPE_DEVELOPMENT
			/**
			 * Returns true if the texels of @p volume, in mip level @p mipLevel of @p arrayLayerCount array layers from @p firstArrayLayer,
			 * have memory. Always true for a texture that isn't virtual. Logs an error if it returns false.
			 */
			B3D_EXPORT bool ValidateCommitted(u32 mipLevel, u32 firstArrayLayer, u32 arrayLayerCount, const PixelVolume& volume) const;

			/** Same as ValidateCommitted(u32, u32, u32, const PixelVolume&), for the whole mip level @p mipLevel of array layer @p arrayLayer. */
			B3D_EXPORT bool ValidateCommitted(u32 mipLevel, u32 arrayLayer) const;

			/**
			 * Logs an error if no mip level of @p surface is resident (see SetResidentMipLevel()), so its sampled views read mip levels without
			 * memory. Backends call it when they resolve a sampled view. @p surface must be resolved (see TextureProperties::ResolveSurface()).
			 * Development builds only.
			 */
			B3D_EXPORT void ValidateResidentMipLevel(const TextureSurface& surface) const;
#endif

			/************************************************************************/
			/* 								TEXTURE VIEW                      		*/
			/************************************************************************/

			/**	Creates a view of a specific subresource in a texture. */
			B3D_EXPORT virtual TShared<TextureView> CreateView(const TextureViewInformation& desc);

			/** Releases all internal texture view references. */
			B3D_EXPORT void ClearBufferViews();

			UnorderedMap<TextureViewInformation, TShared<TextureView>, TextureView::HashFunction, TextureView::EqualFunction> mTextureViews;
			GpuBindlessResourceSlots mBindlessSlots;
			String mName;
			TextureProperties mProperties;
			void* mMappedMemory = nullptr; /**< Persistently mapped memory, or null if the texture isn't mappable. */

			/**
			 * Allocation requested at creation, reused every time the native resource is (re)created. Either memory the native
			 * resource is placed at, or a pending allocation naming the allocator each (re)creation allocates from. Never owned
			 * by the proxy itself.
			 */
			GpuAllocation mRequestedAllocation;

			GpuAllocation mCurrentAllocation; /**< See SetCurrentAllocation(). */
			bool mIsAllocationOwner = false; /**< True if the texture is registered as the owner of mCurrentAllocation. */

			/**
			 * True if mRequestedAllocation is memory shared with other resources over time (see GpuObjectCreateFlag::Aliased), so creating the
			 * native resource must not write to it.
			 */
			bool mIsAliased = false;

			/**
			 * Returns true if the native images created for the texture start at rest (see GpuBackendUtility::GetRestingState()). Backends then
			 * request a resting transition of every image they create for the texture (see IGpuImageResource::RequestRestingTransition()),
			 * unless its native layout is already the resting one. Images on memory other resources share get their state from whoever
			 * places them, and images created while the texture is a frame graph resource (see SetFrameGraphResourceIndex()) from the
			 * graph's first barrier of it, so they never start at rest.
			 */
			B3D_EXPORT bool StartsAtRest() const;

			u32 mFrameGraphResourceIndex = ~0u; /**< See SetFrameGraphResourceIndex(). */
			TUnique<GpuPageTable> mPageTable; /**< See GetPageTable(). */
			u32 mResidentMipLevel = 0; /**< See SetResidentMipLevel(). */
			u32 mFinestSampledMipLevel = 0; /**< Finest level sampled in frame mFinestSampledMipLevelFrameIndex. See GetFinestSampledMipLevel(). */
			u64 mFinestSampledMipLevelFrameIndex = 0; /**< Frame of the last SetResidentMipLevel() call that changed the level. */
			u32 mChangeStamp = 1; /**< See GetChangeStamp(). */

#if B3D_BUILD_TYPE_DEVELOPMENT
			u32 mFrameGraphId = 0; /**< See SetFrameGraphId(). */
			std::atomic<bool> mIsUnplaced = false;
#endif

		private:
			/**
			 * Moves the texture to the memory of @p target, an initialized texture of the same description created at a fixed allocation,
			 * holding a copy of this texture's contents. Exchanges the native textures, so @p target holds the old one, moves the allocation
			 * ownership, and points the bindless slots at the new native texture. Commands recorded earlier keep using the native texture
			 * they recorded. See GpuMemoryDefragmenter.
			 */
			void Relocate(Texture& target);

			std::atomic<u32> mRelocationLockCount{0};
		};

		/** Flags controlling texture write behavior. */
		enum class TextureWriteFlag
		{
			/**
			 * Default flag. The write runs after the GPU work submitted before it. A command buffer that uses the image subresource and is
			 * recorded, but not submitted, before the write sees the written contents instead of the ones it was recorded after, unless the
			 * write goes through an explicit command buffer.
			 */
			Normal = 0,

			/**
			 * Allows the write to discard the previous contents of the entire texture, including its other subresources. If the image
			 * subresource is currently being used on the GPU the system may internally allocate new memory for the texture and write to the
			 * new memory. Old memory will then remain for whatever purpose it was used for until execution finishes, at which point it will
			 * be freed. Anything not written by the caller is undefined. Useful if you don't care about previous image contents.
			 *
			 * The write behaves the same as Normal if the memory can't be replaced, e.g. if the texture is bindless, has an open mapping, a
			 * relocation lock, a fixed location or queued transfers, or if an explicit command buffer is provided.
			 */
			Discard = 1 << 0,

			/**
			 * If the image subresource is currently being used on the GPU the system will still let you update it. It's up to the
			 * caller not to update the same  region as the GPU is operating on, while respecting any other rules required
			 * by the low-level render API when doing such an operation (such as issuing memory barriers, flushing* memory and
			 * respecting granularity). Use only when you know what you are doing.
			 */
			NoOverwrite = 1 << 1
		};

		using TextureWriteFlags = Flags<TextureWriteFlag>;
		B3D_FLAGS_OPERATORS(TextureWriteFlag)

		/** Render-thread helpers for texture memory, staging and data transfers. */
		struct TextureUtility
		{
			/**
			 * Returns pixel data without a buffer, laid out as a staging buffer holding one subresource of @p texture: in the texture's supported
			 * format, with the pitch returned by Texture::GetStagingBufferPitchForSubresource(). Its size is the size of that staging buffer.
			 *
			 * @param texture		Texture whose subresource the staging buffer holds.
			 * @param mipLevel		Mip level of the subresource.
			 * @param arrayLayer	Array layer (or cubemap face or depth slice) of the subresource.
			 */
			B3D_EXPORT static TShared<PixelData> CreateStagingPixelData(const TShared<Texture>& texture, u32 mipLevel, u32 arrayLayer);

			/**
			 * Describes one subresource of @p texture, laid out in a staging buffer as returned by
			 * Texture::GetStagingBufferPitchForSubresource(), for copies between native resources (see GpuCommandBuffer::CopyBufferToTexture()).
			 *
			 * @param texture		Texture to describe.
			 * @param mipLevel		Mip level of the subresource.
			 * @param arrayLayer	Array layer (or cubemap face) of the subresource.
			 */
			B3D_EXPORT static GpuImageCopyInformation GetImageCopyInformation(const Texture& texture, u32 mipLevel, u32 arrayLayer);

			/**
			 * Converts @p pitch, expressed in pixels as returned by Texture::GetStagingBufferPitchForSubresource(), to bytes.
			 *
			 * @param pitch				Pitch to convert.
			 * @param format			Format of the data.
			 * @param outRowPitch		Bytes from the start of one row (of blocks, for compressed formats) to the next.
			 * @param outSlicePitch		Bytes from the start of one depth slice to the next.
			 */
			B3D_EXPORT static void GetPitchInBytes(const ImageSubresourcePitch& pitch, PixelFormat format, u32& outRowPitch, u32& outSlicePitch);

			/**
			 * Calculates the row and slice pitch, in bytes, of the data that a copy between a buffer and a texture of @p format transfers, laid
			 * out with @p pitch. Copies of depth-stencil textures transfer only depth, so a PF_D32_S8X24 texture takes 4 bytes per pixel.
			 *
			 * @param pitch				Pitch of the data in the buffer, in pixels, as returned by Texture::GetStagingBufferPitchForSubresource().
			 * @param format			Format of the texture.
			 * @param outRowPitch		Bytes from the start of one row (of blocks, for compressed formats) to the next.
			 * @param outSlicePitch		Bytes from the start of one depth slice to the next.
			 */
			B3D_EXPORT static void GetBufferCopyPitchInBytes(const ImageSubresourcePitch& pitch, PixelFormat format, u32& outRowPitch, u32& outSlicePitch);

			/**
			 * Commits pages on the device's page mapping queue for @p mipLevelCount consecutive mip levels of the virtual
			 * texture @p texture, starting at @p firstMipLevel on every array layer. The range must reach the coarsest level
			 * or end just before the current resident level. Returns false for an invalid range or if memory couldn't be
			 * committed. On failure, some pages may already have been committed.
			 *
			 * Sampling stays at the current level. Call Texture::SetResidentMipLevel() once the new levels have been written.
			 * Render thread only.
			 */
			B3D_EXPORT static bool TryCommitMipLevels(Texture& texture, u32 firstMipLevel, u32 mipLevelCount);

			/**
			 * Writes pixel data to a texture subresource.
			 *
			 * This method automatically chooses the optimal path:
			 * - For directly mappable textures: Uses Map() + BulkPixelConversion
			 * - For non-mappable textures: Uses staging buffer + CopyBufferToTexture
			 *
			 * Without an explicit command buffer, the staging copy is queued on the device's GpuTransferQueue. It then runs before the first
			 * command buffer submitted after this call that uses the texture, and at the latest at the end of the frame. Command buffers
			 * submitted before this call don't see it. Writing a subresource that a recorded command buffer which isn't submitted yet uses,
			 * without an explicit command buffer, logs a warning unless the write gives the texture new memory (see TextureWriteFlag::Discard):
			 * that command buffer would see the write instead of the contents it was recorded after.
			 *
			 * @param texture		Texture to write data to.
			 * @param source		Pixel data to write. Must be compatible with texture format and dimensions.
			 * @param mipLevel		Destination mipmap level.
			 * @param arrayLayer	Destination array layer (or cubemap face or depth slice).
			 * @param flags			Optional flags controlling write behavior.
			 * @param commandBuffer	Command buffer to record the staging copy on. If null, the copy is queued on the device's GpuTransferQueue.
			 *
			 * @note Render thread only.
			 */
			B3D_EXPORT static void Write(const TShared<Texture>& texture, const PixelData& source, u32 mipLevel = 0, u32 arrayLayer = 0, TextureWriteFlags flags = TextureWriteFlag::Normal,
				const TShared<GpuCommandBuffer>& commandBuffer = nullptr);

			/**
			 * Reads data from the texture subresource into the provided buffer.
			 *
			 * This method automatically chooses the optimal path:
			 *  - For directly mappable textures: Uses Map() + BulkPixelConversion
			 *  - For non-mappable textures: Uses staging buffer + CopyTextureToBuffer
			 *
			 * Either way the read sees the uploads queued to the texture (see GpuTransferQueue), and the GPU work submitted before this call. This
			 * method blocks until the GPU has executed the read, and the work submitted before it that writes the texture.
			 *
			 * @param	texture			Texture to read the data from.
			 * @param	destination		Previously allocated buffer to read data into.
			 * @param	mipLevel		Mipmap level to read from.
			 * @param	arrayLayer		Array layer (or cubemap face or depth slice) to read from.
			 */
			B3D_EXPORT static void Read(const TShared<Texture>& texture, PixelData& destination, u32 mipLevel = 0, u32 arrayLayer = 0);

			/**
			 * Performs a non-blocking read operation. The GPU will execute the read when the command buffer reaches the execution point
			 * and the asynchronous operation will be signaled with the return value.
			 *
			 * @param	texture			Texture to read the data from.
			 * @param	commandBuffer	Command buffer to queue the operation on.
			 * @param	mipLevel		Mipmap level to read from.
			 * @param	arrayLayer		Texture array layer (or cubemap face or depth slice) to read from.
			 * @return					Operation that will be signaled when the data is ready to be read.
			 */
			B3D_EXPORT static TAsyncOp<TShared<PixelData>> ReadAsync(const TShared<Texture>& texture, GpuCommandBuffer& commandBuffer, u32 mipLevel = 0, u32 arrayLayer = 0);

			/**
			 * Performs a non-blocking read operation inside @p graph. The GPU will execute the read when the command buffer 
			 * reaches the execution point and the asynchronous operation will be signaled with the return value.
			 *
			 * @param	graph			Graph to add the copy pass to.
			 * @param	texture			Texture to read the data from. Must be a resource of @p graph.
			 * @param	mipLevel		Mipmap level to read from.
			 * @param	arrayLayer		Texture array layer (or cubemap face or depth slice) to read from.
			 * @return					Operation that will be signaled when the command buffer of the copy pass completes. Signaled with
			 *							null if the command buffer is destroyed without being submitted.
			 */
			B3D_EXPORT static TAsyncOp<TShared<PixelData>> ReadAsync(FrameGraph& graph, const TShared<Texture>& texture, u32 mipLevel = 0, u32 arrayLayer = 0);

			/**
			 * Sets all the pixels of the specified face and mip level to the provided value. See Write().
			 *
			 * @param	texture			Texture to write data to.
			 * @param	value			Color to clear the pixels to.
			 * @param	mipLevel		Mip level to clear.
			 * @param	arrayLayer		Array layer (or cubemap face or depth slice) to clear.
			 * @param	commandBuffer	Command buffer on which to encode the staging texture copy, in case the texture is not directly writeable.
			 *							If not provided the copy is queued on the device's GpuTransferQueue.
			 */
			B3D_EXPORT static void Clear(const TShared<Texture>& texture, const Color& value, u32 mipLevel = 0, u32 arrayLayer = 0, const TShared<GpuCommandBuffer>& commandBuffer = nullptr);
		};

		/** @} */
	} // namespace render
} // namespace b3d
