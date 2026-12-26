//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DD3D12Prerequisites.h"
#include "GpuBackend/B3DGpuLoader.h"

namespace b3d::render
{
	/** @addtogroup D3D12GpuBackend
	 *  @{
	 */

	/**
	 * Loads uncompressed file data through DirectStorage. Refuses uploads from memory, uploads larger than DirectStorage's staging memory and
	 * destinations with unfinished GPU work that must run before the upload. Also refuses depth formats, and mip levels that need a format
	 * conversion or whose row size isn't a multiple of the row alignment of D3D12 copies.
	 */
	class D3D12DirectStorageLoader final : public IGpuLoader
	{
		struct State;

	public:
		/** Takes ownership of @p state, which must be initialized. Use TryCreate() to create a loader. */
		explicit D3D12DirectStorageLoader(TUnique<State> state);
		~D3D12DirectStorageLoader() override;

		bool TryLoadBuffer(const GpuUploadSource& source, IGpuBufferResource& destination, u32 destinationOffset, void* mappedMemory, Function<void(Result)> fnDoOnComplete) override;
		bool TryLoadTexture(const GpuUploadSource& source, PixelFormat sourceFormat, IGpuImageResource& destination, const GpuTextureSubresourceRange& subresourceRange, TArrayView<const GpuImageCopyInformation> copies, Function<void(Result)> fnDoOnComplete) override;

		/** Creates a loader for @p device. Returns null if DirectStorage is turned off, or if it can't be initialized, which is logged. */
		static TUnique<IGpuLoader> TryCreate(D3D12GpuDevice& device);

	private:
		TUnique<State> mState;
	};

	/** @} */
} // namespace b3d::render
