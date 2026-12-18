//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "FileSystem/B3DPath.h"
#include "GpuBackend/B3DGpuTextureSubresource.h"
#include "Image/B3DTexture.h"
#include "Utility/B3DResult.h"

namespace b3d
{
	class IGpuLoader;

	/** @addtogroup GpuBackend
	 *  @{
	 */

	/** The immutable bytes of an upload. Keep the memory or file contents unchanged until the batch completes. */
	struct B3D_EXPORT GpuUploadSource
	{
		/** Keeps @p memory alive until the upload completes. It must contain at least @p byteCount bytes. */
		GpuUploadSource(TShared<const void> memory, u32 byteCount)
			: Memory(std::move(memory)), ByteCount(byteCount) { }

		/** Reads @p byteCount bytes starting at @p fileOffset. A short read fails the batch. */
		GpuUploadSource(Path filePath, u64 fileOffset, u32 byteCount)
			: FilePath(std::move(filePath)), FileOffset(fileOffset), ByteCount(byteCount) { }

		TShared<const void> Memory; /**< First byte of the source, or null for a file region. */
		Path FilePath; /**< File containing the source region, or empty for memory. */
		u64 FileOffset = 0; /**< Byte offset from the beginning of the file. */
		u32 ByteCount; /**< Number of bytes to upload. Must be nonzero. */
	};

	/** Controls which waiting uploads are started first. Work in progress is never interrupted. */
	enum class GpuUploadPriority
	{
		Normal, /**< Background work. */
		High /**< Starts before waiting normal uploads, e.g. for a blocking load. */
	};

	/** A set of disjoint writes whose destinations become usable together. See GpuAsyncUploader::QueueBatch(). */
	class B3D_EXPORT GpuAsyncUploadBatch
	{
	public:
		GpuAsyncUploadBatch() = default;
		GpuAsyncUploadBatch(GpuAsyncUploadBatch&&) noexcept = default;
		GpuAsyncUploadBatch& operator=(GpuAsyncUploadBatch&&) noexcept = default;

		/** Writes a range starting at @p destinationOffset bytes from the start of the buffer. */
		void AddBufferUpload(TShared<render::GpuBuffer> destination, u32 destinationOffset, GpuUploadSource source);

		/**
		 * Writes consecutive mip levels of one face, starting with @p firstMipLevel. Pack the levels tightly in increasing
		 * mip index order, in @p sourceFormat. If either format is block-compressed, @p sourceFormat must match the native texture format. Faces use Texture::WriteData() numbering.
		 */
		void AddTextureUpload(TShared<render::Texture> destination, u32 face, u32 firstMipLevel, u32 mipLevelCount, PixelFormat sourceFormat, GpuUploadSource source);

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

			u32 BufferOffset = 0;
			GpuTextureSubresourceRange SubresourceRange;
			PixelFormat Format = PF_UNKNOWN;

			TInlineArray<GpuImageCopyInformation, 4> Copies;
			IGpuResource* Resource = nullptr;
			GpuRelocationLock RelocationLock; /**< Held by the first write to each destination. */
		};

		TArray<Upload> mUploads;
	};

	/** Fills new GPU resources in the background. All public operations are render thread only. */
	class B3D_EXPORT GpuAsyncUploader
	{
	public:
		/** Takes ownership of @p loader. The device must outlive the uploader. */
		GpuAsyncUploader(GpuDevice& device, TUnique<IGpuLoader> loader);

		/** Fails queued uploads, drains work in flight and waits for all callbacks. */
		~GpuAsyncUploader();

		/**
		 * Queues a nonempty @p batch without blocking. Each destination must be initialized on this device with AsyncInitialUpload
		 * and belong to exactly one batch. The batch retains its sources and destinations through the callback.
		 * Destinations are locked against relocation until just before @p onComplete runs.
		 *
		 * @p onComplete runs once on the render thread, even if validation fails. On success all queues may use the uploaded
		 * regions and the requested bindless slots are registered. Unwritten regions remain undefined. On failure discard
		 * the destinations. Neither completion nor a blocking wait requires a frame.
		 */
		void QueueBatch(GpuAsyncUploadBatch&& batch, GpuUploadPriority priority, Function<void(Result)> onComplete);

		/** Waits for queued batches and their callbacks. Do not call from a completion callback. */
		void WaitForAllBatches();

	private:
		struct State;
		TUnique<State> mState;
	};

	/** @} */
}
