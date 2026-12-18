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
	 * Per-device transport for independent uploads. Calls may overlap. The source, copy descriptions and pinned destination
	 * remain valid until completion. Invoke the callback exactly once, on any thread, after the last access or on failure.
	 */
	class B3D_EXPORT IGpuLoader
	{
	public:
		virtual ~IGpuLoader() = default;

		/** Writes at @p destinationOffset bytes into @p destination. A non-null @p mappedMemory points to byte zero of the buffer. The caller must flush mapped writes after completion. */
		virtual void LoadBuffer(const GpuUploadSource& source, IGpuBufferResource& destination, u32 destinationOffset, void* mappedMemory, Function<void(Result)> onComplete) = 0;

		/**
		 * Writes tightly packed mip levels in @p sourceFormat to @p subresourceRange. Supply one entry in @p copies per
		 * mip level of a single face, in increasing mip order. On success leave the range in the transfer destination layout.
		 */
		virtual void LoadTexture(const GpuUploadSource& source, PixelFormat sourceFormat, IGpuImageResource& destination, const GpuTextureSubresourceRange& subresourceRange, TArrayView<const GpuImageCopyInformation> copies, Function<void(Result)> onComplete) = 0;
	};

	/** Portable loader for devices that support ordinary buffer and image copies. */
	class B3D_EXPORT GpuGenericLoader final : public IGpuLoader
	{
	public:
		/** Uses the transfer queue of @p device and falls back to compute or graphics if needed. */
		explicit GpuGenericLoader(GpuDevice& device);
		~GpuGenericLoader() override;

		void LoadBuffer(const GpuUploadSource& source, IGpuBufferResource& destination, u32 destinationOffset, void* mappedMemory, Function<void(Result)> onComplete) override;
		void LoadTexture(const GpuUploadSource& source, PixelFormat sourceFormat, IGpuImageResource& destination, const GpuTextureSubresourceRange& subresourceRange, TArrayView<const GpuImageCopyInformation> copies, Function<void(Result)> onComplete) override;

	private:
		struct State;
		TUnique<State> mState;
	};

	/** @} */
}
