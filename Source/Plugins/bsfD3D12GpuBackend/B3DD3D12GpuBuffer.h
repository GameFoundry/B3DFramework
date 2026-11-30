//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DD3D12Prerequisites.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "B3DD3D12Resource.h"

namespace b3d
{
	namespace render
	{
		/** @addtogroup D3D12GpuBackend
		 *  @{
		 */

		/**
		 * Wraps a native D3D12 buffer: a placed resource of its own in a native heap, or a reserved resource of a virtual buffer (see
		 * GpuBufferFlag::Virtual). Lifetime is owned by the device's resource manager and released via IGpuResource::Destroy(), deferred
		 * until the GPU is done with the resource.
		 */
		class D3D12Buffer : public TD3D12Resource<IGpuBufferResource>
		{
		public:
			/**
			 * Creates a buffer that owns @p resource, placed at @p allocation, or a reserved resource if @p allocation is empty. Owns
			 * @p allocation until its tracked GPU uses complete, if the allocation is owned. @p mappedData is the persistent CPU mapping of
			 * the resource, or null.
			 */
			D3D12Buffer(D3D12ResourceManager* owner, GpuAllocation allocation, ComPtr<ID3D12Resource> resource, void* mappedData, const StringView& name = "");
			~D3D12Buffer() override;

			/** Returns the native D3D12 resource. */
			ID3D12Resource* GetD3D12Resource() const { return mResource.Get(); }

			/** Returns the GPU virtual address of the buffer. */
			D3D12_GPU_VIRTUAL_ADDRESS GetGPUVirtualAddress() const { return mResource->GetGPUVirtualAddress(); }

			/** Returns the persistent CPU mapping of the buffer, or null for buffers in memory the CPU can't access. */
			void* GetMappedData() const { return mMappedData; }

		private:
			GpuAllocation mAllocation;
			ComPtr<ID3D12Resource> mResource;
			void* mMappedData = nullptr;
		};

		/** DirectX 12 implementation of a GPU buffer. */
		class D3D12GpuBuffer : public GpuBuffer
		{
			/** Type of shader-binding descriptor associated with a buffer view. */
			enum class ViewType
			{
				CBV, /**< Constant buffer view. */
				SRV, /**< Shader resource view. */
				UAV  /**< Unordered access view. */
			};

			/** Shader-binding descriptors viewing the buffer with a particular interpretation, element format and byte offset. */
			struct BufferViews
			{
				BufferViews() = default;
				BufferViews(GpuBufferViewType type, GpuBufferFormat format, u32 offset) : Type(type), Format(format), Offset(offset) { }

				GpuBufferViewType Type = GpuBufferViewType::Typed; /**< How these descriptors interpret the buffer contents. */
				GpuBufferFormat Format = BF_UNKNOWN; /**< Element format shared by these descriptors. */
				u32 Offset = 0; /**< Byte offset for constant buffer views; zero for storage buffer views. */
				D3D12_CPU_DESCRIPTOR_HANDLE Cbv{};   /**< Constant buffer view, when applicable. */
				D3D12_CPU_DESCRIPTOR_HANDLE Srv{};   /**< Shader resource view, when applicable. */
				D3D12_CPU_DESCRIPTOR_HANDLE Uav{};   /**< Unordered access view, when applicable. */
			};

		public:
			/** Creates an uninitialized D3D12 buffer whose native resource is placed at @p allocation. See GpuDevice::CreateGpuBuffer(). */
			D3D12GpuBuffer(const GpuBufferCreateInformation& createInformation, GpuDevice& device, const GpuAllocation& allocation);
			~D3D12GpuBuffer() override;

			void Initialize() override;
			void SetName(const StringView& name) override;
			GpuQueueMask GetUseMask(GpuAccessFlags accessFlags) override;
			u32 GetBoundCount() const override;
			u32 GetUseCount() const override;
			IGpuResource* GetGpuResource() const override { return mBuffer; }

#if B3D_BUILD_TYPE_DEVELOPMENT
			bool IsRangeBound(u32 offset, u32 size) const override;
			bool IsRangeInUse(u32 offset, u32 size) const override;
#endif

			/** Returns the low-level buffer resource wrapping the native D3D12 buffer. */
			D3D12Buffer* GetD3D12Buffer() const { return mBuffer; }

			/** Returns the D3D12 resource. */
			ID3D12Resource* GetD3D12Resource() const { return mBuffer != nullptr ? mBuffer->GetD3D12Resource() : nullptr; }

			/** Returns the GPU virtual address of the buffer. */
			D3D12_GPU_VIRTUAL_ADDRESS GetGPUVirtualAddress() const;

			/**
			 * Returns a number that changes whenever the native resource is created or recreated. Recreation releases the views of the
			 * previous native resource, so view handles obtained before the number changed are no longer valid.
			 */
			u32 GetResourceGeneration() const { return mResourceGeneration; }

			/** Returns the vertex buffer view (only valid for vertex buffers). */
			const D3D12_VERTEX_BUFFER_VIEW& GetVertexBufferView() const { return mVertexBufferView; }

			/** Returns the index buffer view (only valid for index buffers). */
			const D3D12_INDEX_BUFFER_VIEW& GetIndexBufferView() const { return mIndexBufferView; }

			/**
			 * Returns a CPU descriptor handle for a constant buffer view (CBV) covering one suballocation's size at
			 * @p offset bytes. Only valid for uniform buffers. Returns a zeroed handle if the view is invalid or
			 * descriptor allocation failed. Descriptors are cached by offset.
			 *
			 * @param	offset	Byte offset from the start of the buffer, aligned to 256 bytes.
			 */
			D3D12_CPU_DESCRIPTOR_HANDLE GetCBVHandle(u32 offset = 0) const;

			/**
			 * Returns a CPU descriptor handle for a shader resource view (SRV) of the buffer, viewing it as a read-only
			 * storage buffer. Returns a zeroed handle if the buffer cannot be viewed this way.
			 *
			 * @param	viewType	How the view interprets the buffer contents. Structured storage, vertex and index buffers can be viewed as raw,
			 *						and index buffers only as raw.
			 * @param	format		Element format of a typed view of a simple storage buffer, or BF_UNKNOWN for the buffer's own
			 *						format. Ignored by other views.
			 */
			D3D12_CPU_DESCRIPTOR_HANDLE GetSRVHandle(GpuBufferViewType viewType = GpuBufferViewType::Typed, GpuBufferFormat format = BF_UNKNOWN) const;

			/**
			 * Returns a CPU descriptor handle for an unordered access view (UAV) of the buffer, viewing it as a writable
			 * storage buffer. Returns a zeroed handle if the buffer cannot be viewed this way, or was not created with
			 * GpuBufferFlag::GpuWrite.
			 *
			 * @param	viewType	How the view interprets the buffer contents. Structured storage, vertex and index buffers can be viewed as raw,
			 *						and index buffers only as raw.
			 * @param	format		Element format of a typed view of a simple storage buffer, or BF_UNKNOWN for the buffer's own
			 *						format. Ignored by other views.
			 */
			D3D12_CPU_DESCRIPTOR_HANDLE GetUAVHandle(GpuBufferViewType viewType = GpuBufferViewType::Typed, GpuBufferFormat format = BF_UNKNOWN) const;

			/** Returns the size of the native resource of a buffer described by @p information, of @p totalSize bytes. */
			static u32 GetResourceSize(const GpuBufferInformation& information, u32 totalSize);

			/**
			 * Returns the description of a buffer resource of @p size bytes with @p flags. The same description must be
			 * used to query the resource's size and alignment, and to create it.
			 *
			 * @param	size				Size of the buffer, in bytes.
			 * @param	flags				Native resource flags of the buffer.
			 * @param	useTightAlignment	True to request tight alignment for the resource. Must only be set if the device
			 *								supports it.
			 */
			static D3D12_RESOURCE_DESC GetResourceDescription(u64 size, D3D12_RESOURCE_FLAGS flags, bool useTightAlignment);

		protected:
			void RecreateInternalBuffer() override;
			void SwapInternalBuffer(GpuBuffer& other) override;

		private:
			/** Queues the current D3D12Buffer for deferred destruction after dropping its mapped pointer and descriptors. */
			void ReleaseBuffer();

			/**
			 * Returns a cached descriptor of @p type, creating it if needed. Descriptors are keyed by @p viewType and @p format,
			 * where typed views of simple storage buffers use @p format or the buffer's own format if BF_UNKNOWN, and other views
			 * use BF_UNKNOWN. Constant buffer views also use @p offset in bytes; other views use zero. Returns a zeroed handle
			 * when the requested view isn't valid.
			 */
			D3D12_CPU_DESCRIPTOR_HANDLE GetOrCreateView(GpuBufferViewType viewType, GpuBufferFormat format, ViewType type, u32 offset = 0) const;

			D3D12Buffer* mBuffer = nullptr;

			D3D12_VERTEX_BUFFER_VIEW mVertexBufferView{};
			D3D12_INDEX_BUFFER_VIEW mIndexBufferView{};

			mutable TInlineArray<BufferViews, 2> mViews; /**< Default descriptors plus format and constant-buffer offset views created on demand. */
			mutable Mutex mViewMutex; /**< Guards descriptor lookup, creation, and release. */
			u32 mResourceGeneration = 0;
		};

		/** @} */
	} // namespace render
} // namespace b3d
