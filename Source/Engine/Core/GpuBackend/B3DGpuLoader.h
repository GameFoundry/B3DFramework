//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "GpuBackend/B3DGpuAsyncUploader.h"

namespace b3d
{
	class IGpuBufferResource;
	class IGpuImageResource;

	/** @addtogroup GpuBackend
	 *  @{
	 */

	/**
	 * Per-device transport for independent uploads. Calls may overlap.
	 *
	 * A loader can refuse an upload it doesn't support by returning false. It then leaves the destination unchanged and never invokes the
	 * callback. Otherwise it returns true, and invokes the callback exactly once, on any thread, after the last access or on failure. The
	 * source, copy descriptions and destination remain valid until then. A source that can't be read is a failure, not a reason to refuse.
	 * A loader must refuse every source whose GpuUploadSource::Format it doesn't know, as it would write wrong data otherwise.
	 *
	 * Other loaders can write other ranges of the destination at the same time. GPU work submitted earlier, such as an upload through
	 * GpuTransferQueue or a move to other memory, can still use the destination. The loader must write it after that work, or refuse.
	 *
	 * Virtual destination pages are committed but their mappings may still be queued. Submit any required mappings
	 * before the GPU writes to those pages. A non-null mapped pointer is ready for CPU writes and caller guarantees it's not used on the GPU.
	 */
	class IGpuLoader
	{
	public:
		virtual ~IGpuLoader() = default;

		/** Writes at @p destinationOffset bytes into @p destination. A non-null @p mappedMemory points to the first byte to write. The caller must flush mapped writes after completion. */
		virtual bool TryLoadBuffer(const GpuUploadSource& source, IGpuBufferResource& destination, u32 destinationOffset, void* mappedMemory, Function<void(Result)> fnDoOnComplete) = 0;

		/**
		 * Writes mip levels in @p sourceFormat to @p subresourceRange. GpuUploadSource::Format defines how they are stored.
		 * The loader must check that the source has the right format and byte count. Supply one entry in @p copies per mip level of a
		 * single face, in increasing mip order. On success leave just this range ready for sampling.
		 */
		virtual bool TryLoadTexture(const GpuUploadSource& source, PixelFormat sourceFormat, IGpuImageResource& destination, const GpuTextureSubresourceRange& subresourceRange, TArrayView<const GpuImageCopyInformation> copies, Function<void(Result)> fnDoOnComplete) = 0;
	};

	/** Portable loader for devices that support ordinary buffer and image copies. */
	class GpuGenericLoader final : public IGpuLoader
	{
	public:
		/** Uses the transfer queue of @p device and falls back to compute or graphics if needed. */
		B3D_EXPORT explicit GpuGenericLoader(GpuDevice& device);
		B3D_EXPORT ~GpuGenericLoader() override;

		B3D_EXPORT bool TryLoadBuffer(const GpuUploadSource& source, IGpuBufferResource& destination, u32 destinationOffset, void* mappedMemory, Function<void(Result)> fnDoOnComplete) override;
		B3D_EXPORT bool TryLoadTexture(const GpuUploadSource& source, PixelFormat sourceFormat, IGpuImageResource& destination, const GpuTextureSubresourceRange& subresourceRange, TArrayView<const GpuImageCopyInformation> copies, Function<void(Result)> fnDoOnComplete) override;

	private:
		struct State;
		TUnique<State> mState;
	};

	/** @} */
}
