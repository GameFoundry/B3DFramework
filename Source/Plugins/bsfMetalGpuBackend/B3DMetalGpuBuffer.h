//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DMetalPrerequisites.h"
#include "B3DMetalResource.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "Allocators/B3DPoolAlloc.h"
#include "Threading/B3DThreading.h"

namespace b3d
{
	namespace render
	{
		class MetalGpuDevice;

		/** @addtogroup MetalGpuBackend
		 *  @{
		 */

		/** Descriptor used to create a MetalBuffer. */
		struct MetalBufferCreateInformation
		{
			GpuBufferFlags Flags; /**< Flags that specify how the buffer is intended to be used. */
			StringView DebugName; /**< Optional name of the resource, for debugging purposes. */
		};

		/** Wrapper around a Metal buffer object that manages its usage and lifetime. */
		class MetalBuffer : public TMetalResource<IGpuBufferResource>
		{
		public:
			/**
			 * @param	owner				Manager that takes care of tracking and releasing of this object.
			 * @param	createInformation	Describes the buffer being wrapped.
			 * @param	buffer				Native MTLBuffer handle the wrapper takes ownership of.
			 * @param	allocation			Engine allocator span backing the buffer's memory, or an invalid allocation for
			 *								direct (non-sub-allocated) device allocations.
			 * @param	mappedMemory		CPU-visible contents pointer for shared-storage buffers, null otherwise.
			 */
			MetalBuffer(MetalResourceManager* owner, const MetalBufferCreateInformation& createInformation, id<MTLBuffer> buffer, const GpuAllocation& allocation, void* mappedMemory);
			~MetalBuffer();

			/** Assigns a name to the buffer, primarily used for easier debugging. */
			void SetName(const StringView& name);

			/** Returns a pointer to persistently mapped memory of the buffer, or null pointer if the buffer is not mappable. */
			void* GetMappedMemory() const { return mMappedMemory; }

			/** Returns the internal handle to the Metal object. */
			id<MTLBuffer> GetMetalHandle() const { return mBuffer; }

			/**
			 * Returns a lazily-created texture-buffer view interpreting the buffer's contents (or a
			 * sub-range of them, when @p range is non-zero) as elements of the provided format. Typed
			 * buffers (Buffer<T>/RWBuffer<T>) bind through such views since MSL models them as
			 * texture_buffer arguments. Views are cached for the wrapper's lifetime and retire with it.
			 */
			id<MTLTexture> GetTextureBufferView(GpuBufferFormat format, u32 offset, u32 range, bool writable);

		private:
			/** One cached texture-buffer view. Cardinality per buffer is tiny, so lookup is a linear scan. */
			struct TextureBufferView
			{
				GpuBufferFormat Format = BF_UNKNOWN;
				u32 Offset = 0;
				u32 Range = 0;
				bool Writable = false;
				id<MTLTexture> View = nullptr;
			};

			GpuBufferFlags mFlags;
			id<MTLBuffer> mBuffer = nullptr;
			GpuAllocation mAllocation;
			void* mMappedMemory = nullptr;
			Vector<TextureBufferView> mTextureBufferViews;

			/** Guards concurrent GetTextureBufferView calls racing to populate the view cache. */
			mutable Mutex mViewCacheMutex;
		};

		/** Metal implementation of a GPU buffer. */
		class MetalGpuBuffer : public GpuBuffer
		{
		public:
			/**
			 * @param	device				Device the buffer is created on.
			 * @param	createInformation	Describes the buffer to create.
			 * @param	allocation			Allocation the buffer's memory comes from, every time the internal buffer is
			 *								(re)created. See GpuDevice::CreateGpuBuffer(). Its allocator or heap must
			 *								outlive the buffer.
			 * @param	flags				Creation options. See GpuDevice::CreateGpuBuffer().
			 */
			MetalGpuBuffer(MetalGpuDevice& device, const GpuBufferCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags);
			~MetalGpuBuffer();

			void SetName(const StringView& name) override;
			GpuQueueMask GetUseMask(GpuAccessFlags accessFlags) override;
			u32 GetBoundCount() const override;
			u32 GetUseCount() const override;
			IGpuResource* GetGpuResource() const override { return mBuffer; }

#if B3D_BUILD_TYPE_DEVELOPMENT
			bool IsRangeBound(u32 offset, u32 size) const override;
			bool IsRangeInUse(u32 offset, u32 size) const override;
#endif

			/** Gets the resource wrapping the buffer object. */
			MetalBuffer* GetMetalResource() const { return mBuffer; }

			/** Returns the underlying MTLBuffer. May be nil before Initialize() has been called, or if creation failed. */
			id<MTLBuffer> GetMetalBuffer() const;

			/**
			 * Returns a lazily-created, wrapper-lifetime-cached texture-buffer view over the underlying
			 * buffer (see MetalBuffer::GetTextureBufferView). An unspecified @p format resolves to the
			 * buffer's own element format.
			 */
			id<MTLTexture> GetTextureBufferView(GpuBufferFormat format, u32 offset, u32 range, bool writable);

		protected:
			friend class MetalGpuDevice;

			void Initialize() override;
			void RecreateInternalBuffer() override;
			void SwapInternalBuffer(GpuBuffer& other) override;

		private:
			/**
			 * Creates a new low-level buffer wrapper matching the current buffer properties, and makes its memory the buffer's current
			 * allocation. Returns null on failure.
			 */
			MetalBuffer* CreateBuffer();

			MetalGpuDevice& mGpuDevice;
			MetalBuffer* mBuffer = nullptr;

			/** Memory type the buffer's backing memory allocates from. Pure function of the create information, resolved once. */
			MetalMemoryType mMemoryType = MetalMemoryType::Private;

			bool mDirectlyMappable : 1;
		};

		/** @} */
	} // namespace render
} // namespace b3d

namespace b3d
{
	B3D_IMPLEMENT_GLOBAL_POOL(render::MetalGpuBuffer, 32)
}
