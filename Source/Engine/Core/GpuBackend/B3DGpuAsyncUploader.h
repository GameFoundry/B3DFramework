//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "FileSystem/B3DPath.h"
#include "GpuBackend/B3DGpuTextureSubresource.h"
#include "Image/B3DTexture.h"
#include "Resources/B3DStreamingDataFormat.h"
#include "Utility/B3DResult.h"

namespace b3d
{
	class IGpuLoader;

	/** @addtogroup GpuBackend
	 *  @{
	 */

	/** The immutable bytes of an upload. Keep the memory or file contents unchanged until the batch completes. */
	struct GpuUploadSource
	{
		/** Keeps @p memory alive until the upload completes. It must contain at least @p byteCount bytes. */
		GpuUploadSource(TShared<const void> memory, u32 byteCount)
			: Memory(std::move(memory)), ByteCount(byteCount) { }

		/** Reads @p byteCount bytes starting at @p fileOffset, stored in @p format. A short read fails the batch. */
		GpuUploadSource(Path filePath, u64 fileOffset, u32 byteCount, const StreamingDataFormat& format = StreamingDataFormat())
			: FilePath(std::move(filePath)), FileOffset(fileOffset), ByteCount(byteCount), Format(format) { }

		TShared<const void> Memory; /**< First byte of the source, or null for a file region. */
		Path FilePath; /**< File containing the source region, or empty for memory. */
		u64 FileOffset = 0; /**< Byte offset from the beginning of the file. */
		u32 ByteCount; /**< Number of bytes to upload. Must be nonzero. */
		StreamingDataFormat Format; /**< Format of the bytes. Always generic for memory. */
	};

	/** Controls which waiting uploads are started first. Work in progress is never interrupted. */
	enum class GpuUploadPriority
	{
		Normal, /**< Background work. */
		High /**< Starts before waiting normal uploads, e.g. for a blocking load. */
	};

	/** A set of disjoint writes whose destinations become usable together. See GpuAsyncUploader::QueueBatch(). */
	class GpuAsyncUploadBatch
	{
	public:
		GpuAsyncUploadBatch() = default;
		GpuAsyncUploadBatch(GpuAsyncUploadBatch&&) noexcept = default;
		GpuAsyncUploadBatch& operator=(GpuAsyncUploadBatch&&) noexcept = default;

		/** Writes a range starting at @p destinationOffset bytes from the start of the buffer. */
		B3D_EXPORT void AddBufferUpload(TShared<render::GpuBuffer> destination, u32 destinationOffset, GpuUploadSource source);

		/**
		 * Writes consecutive mip levels of one face, starting with @p firstMipLevel. Pack the levels tightly in increasing
		 * mip index order, in @p sourceFormat. If either format is block-compressed, @p sourceFormat must match the native texture format. Faces use Texture::WriteData() numbering.
		 */
		B3D_EXPORT void AddTextureUpload(TShared<render::Texture> destination, u32 face, u32 firstMipLevel, u32 mipLevelCount, PixelFormat sourceFormat, GpuUploadSource source);

		/** Returns true if no uploads were added. GpuAsyncUploader::QueueBatch() fails an empty batch. */
		bool IsEmpty() const { return mUploads.Empty(); }

	private:
		friend class GpuAsyncUploader;

		/** A write to one buffer range or one face of a texture. */
		struct Upload
		{
			explicit Upload(GpuUploadSource source) : Source(std::move(source)) { }

			/** Identifies the destination before its native resource is locked against relocation. */
			const render::RenderProxy* GetDestination() const
			{
				if(Buffer)
					return Buffer.get();

				return Texture.get();
			}

			GpuUploadSource Source;
			TShared<render::GpuBuffer> Buffer;
			TShared<render::Texture> Texture;

			render::GpuBufferMappedScope Mapping; /**< Destination range in Buffer, or empty if the upload is staged. */
			u32 BufferOffset = 0;
			GpuTextureSubresourceRange SubresourceRange;
			PixelFormat Format = PF_UNKNOWN;

			TInlineArray<GpuImageCopyInformation, 4> Copies;
			IGpuResource* Resource = nullptr;
		};

		TArray<Upload> mUploads;
	};

	/** Uploads buffer ranges and texture mip levels in the background. All public operations are render thread only. */
	class GpuAsyncUploader
	{
	public:
		/**
		 * Takes ownership of the loaders. The device must outlive the uploader.
		 *
		 * @param	device			Device that owns the destinations.
		 * @param	genericLoader	Loads the uploads that @p nativeLoader refuses, or all of them if there is none.
		 * @param	nativeLoader	Loader that is offered each upload first. Can be null.
		 */
		B3D_EXPORT GpuAsyncUploader(GpuDevice& device, TUnique<IGpuLoader> genericLoader, TUnique<IGpuLoader> nativeLoader = nullptr);

		/** Fails queued uploads, drains work in flight and waits for all callbacks. */
		B3D_EXPORT ~GpuAsyncUploader();

		/**
		 * Queues a nonempty batch of writes to non-staging buffers in device memory and single-sample, sample-only textures.
		 * Destinations must be initialized on this device, non-aliased and outside the frame graph.
		 * Writes must be disjoint. No recorded or in-flight work may access the destination ranges from queuing until
		 * completion. GPU copies synchronize across queues for the entire buffer, even for disjoint ranges. For virtual resources,
		 * commit all pages of each destination range first and keep them mapped through completion.
		 *
		 * The batch keeps sources and destinations alive through @p fnDoOnComplete and prevents relocation until just before
		 * it runs. The callback runs once on the render thread, including on failure. On success the uploaded ranges
		 * are ready for use. On failure their contents are undefined. Other ranges retain their contents.
		 */
		B3D_EXPORT void QueueBatch(GpuAsyncUploadBatch&& batch, GpuUploadPriority priority, Function<void(Result)> fnDoOnComplete);

		/** Waits for queued batches and their callbacks. Do not call from a completion callback. */
		B3D_EXPORT void WaitForAllBatches();

	private:
		struct State;
		TUnique<State> mState;
	};

	/** @} */
}
