//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DD3D12Prerequisites.h"
#include "B3DD3D12HeapBackend.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/B3DGpuMemoryManager.h"
#include "GpuBackend/Allocators/B3DGpuResource.h"
#include "GpuBackend/Allocators/B3DGpuLinearAllocator.h"
#include "GpuBackend/Allocators/B3DGpuTlsfAllocator.h"

namespace b3d
{
	namespace render
	{
		/** @addtogroup D3D12GpuBackend
		 *  @{
		 */

		class D3D12GpuDevice;

		/**
		 * D3D12 implementation of GpuMemoryManager. The memory types it reports are heap classes (see ToGpuMemoryType()). Places native
		 * resources in heaps created by its D3D12HeapBackend.
		 */
		class D3D12GpuMemoryManager final : public GpuMemoryManager
		{
		public:
			/**
			 * @param	device					Device whose memory the manager owns. Its capabilities must be initialized.
			 * @param	frameCompletionTracker	Tracker whose marker is the device's frame index. The pools defer the reuse of released memory
			 *									against it.
			 */
			D3D12GpuMemoryManager(D3D12GpuDevice& device, IGpuCompletionTracker& frameCompletionTracker);
			~D3D12GpuMemoryManager() override;

			/**
			 * @name GpuMemoryManager Interface
			 *  @{
			 */

			GpuMemoryRequirements GetMemoryRequirements(const TextureCreateInformation& createInformation) const override;
			GpuMemoryRequirements GetMemoryRequirements(const GpuBufferCreateInformation& createInformation) const override;
			TOptional<u64> GetDeviceMemoryUsage() const override;
			IGpuAllocator& GetPersistentAllocator(GpuMemoryType memoryType) override;
			void GetPersistentAllocators(TArray<IGpuAllocator*>& outAllocators) override;
			TUnique<IGpuAllocator> CreateScratchAllocator(GpuMemoryType memoryType, IGpuCompletionTracker& completionTracker, GpuScratchAllocatorFlags flags) override;
			IGpuTransientHeapPool* GetTransientHeapPool(GpuMemoryType memoryType) override;
			IGpuPagePool* GetPagePool(GpuMemoryType memoryType) override;

			/** @} */

			/**
			 * Returns true if buffers use tight alignment. Without it, every buffer is at least 64 KB in size and aligned to 64 KB, since each
			 * buffer is a placed resource of its own.
			 */
			bool IsTightAlignmentSupported() const { return mIsTightAlignmentSupported; }

			/**
			 * Returns true if the CPU can write the GPU's memory directly while the GPU still reads it at full speed: GPU upload heaps on
			 * discrete GPUs (Resizable BAR), cache-coherent unified memory (or any unified memory, with gpu.ForceDirectGpuBufferWrites).
			 */
			bool HasFullSpeedMappableGpuMemory() const { return mHasFullSpeedMappableGpuMemory; }

			/**
			 * Returns the class of heaps a buffer of @p type, @p memory and @p flags is placed in, following GpuBackendUtility::GetBufferPlacement().
			 * Mapped GPU memory is the memory of a GPU upload heap: GPU memory with Resizable BAR, and system memory on unified memory. Mapped
			 * system memory and staging buffers are in the memory of upload and readback heaps, which unlike those heaps GPU copies can both
			 * read and write. Once GPU memory is close to its budget, mapped GPU memory holding GpuBufferMemory::Device buffers falls back to
			 * default memory, and mapped GPU memory holding GpuBufferMemory::Mapped buffers to the memory of an upload heap (see
			 * D3D12HeapBackend::CreateHeap()), so the memory of a buffer can differ. Virtual buffers (GpuBufferFlag::Virtual) are always in
			 * D3D12HeapClass::DefaultBuffer, since the CPU never maps them.
			 */
			D3D12HeapClass GetBufferHeapClass(GpuBufferType type, GpuBufferMemory memory, GpuBufferFlags flags) const;

			/** Returns the class of heaps a texture described by @p resourceDesc is placed in. */
			static D3D12HeapClass GetTextureHeapClass(const D3D12_RESOURCE_DESC& resourceDesc);

			/**
			 * @name Resource Creation
			 * @{
			 */

			/**
			 * Creates a resource in a heap of @p heapClass. When valid, @p outAllocation owns the suballocation and must be released with
			 * FreeMemory after the native resource is destroyed.
			 */
			HRESULT CreateResource(const D3D12_RESOURCE_DESC& resourceDesc, D3D12HeapClass heapClass, D3D12_BARRIER_LAYOUT initialLayout, const D3D12_CLEAR_VALUE* optimizedClearValue, ComPtr<ID3D12Resource>& outResource, GpuAllocation& outAllocation);

			/**
			 * Creates a resource placed at @p requestedAllocation. A pending allocation suballocates from its allocator, which must
			 * serve the resource's heap pool. An allocation with memory is used as is. @p outAllocation receives the memory
			 * the resource is placed at, and must be released with FreeMemory after the native resource is destroyed.
			 */
			HRESULT CreateResource(const D3D12_RESOURCE_DESC& resourceDesc, const GpuAllocation& requestedAllocation, D3D12_BARRIER_LAYOUT initialLayout, const D3D12_CLEAR_VALUE* optimizedClearValue, ComPtr<ID3D12Resource>& outResource, GpuAllocation& outAllocation);

			/** Releases a suballocation if it is owned. The native resource using it must already have been destroyed. */
			void FreeMemory(GpuAllocation& allocation);

			/** @} */

		private:
			using GpuMemoryAllocator = TGpuTlsfAllocator<D3D12HeapBackend>;
			using LinearPagePool = TGpuLinearPagePool<D3D12HeapBackend>;
			using ScratchAllocator = TGpuLinearAllocator<D3D12HeapBackend>;
			using ThreadSafeScratchAllocator = TGpuLinearAllocator<D3D12HeapBackend, ThreadSafe>;

			/** Returns how heaps of @p heapClass are created. */
			D3D12HeapCreateInformation GetHeapCreateInformation(D3D12HeapClass heapClass) const;

			/** Lazily creates and returns the allocator of heaps of @p heapClass. */
			GpuMemoryAllocator& GetOrCreateGpuMemoryAllocator(D3D12HeapClass heapClass);

			/** Lazily creates and returns the scratch page pool of heaps of @p heapClass, which must be a buffer class. */
			LinearPagePool& GetOrCreateLinearPagePool(D3D12HeapClass heapClass);

			D3D12GpuDevice& mDevice;
			bool mIsTightAlignmentSupported = false;
			bool mHasFullSpeedMappableGpuMemory = false;
			D3D12HeapMemory mDefaultHeapMemory; /**< Memory of a default heap. */
			D3D12HeapMemory mGpuUploadHeapMemory; /**< Memory of a GPU upload heap: GPU memory the CPU writes, or system memory on unified memory. */
			D3D12HeapMemory mUploadHeapMemory; /**< Memory of an upload heap. */
			D3D12HeapMemory mReadbackHeapMemory; /**< Memory of a readback heap. */

			TUnique<D3D12HeapBackend> mHeapBackend;
			TUnique<GpuMemoryAllocator> mGpuMemoryAllocators[(u32)D3D12HeapClass::Count];
			TUnique<LinearPagePool> mLinearPagePools[(u32)D3D12HeapClass::Count];

			/** Guards lazy creation of persistent allocators and scratch page pools. */
			Mutex mGpuMemoryAllocatorMutex;

			/** Transient heap pool of every GPU-only buffer and texture memory type, owned by GpuMemoryManager. */
			IGpuTransientHeapPool* mTransientHeapPool = nullptr;

			/** Page pool of virtual buffers and textures, owned by GpuMemoryManager. Null without RSC_VIRTUAL_BUFFERS. */
			IGpuPagePool* mPagePool = nullptr;
		};

		/** @} */
	} // namespace render
} // namespace b3d
