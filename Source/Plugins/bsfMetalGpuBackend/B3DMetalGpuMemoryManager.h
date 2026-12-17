//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DMetalPrerequisites.h"
#include "B3DMetalHeapBackend.h"
#include "B3DMetalResidencySet.h"
#include "GpuBackend/B3DGpuMemoryManager.h"
#include "GpuBackend/Allocators/B3DGpuAllocator.h"
#include "GpuBackend/Allocators/B3DGpuLinearAllocator.h"
#include "GpuBackend/Allocators/B3DGpuTlsfAllocator.h"
#include "Threading/B3DThreading.h"

namespace b3d
{
	struct GpuBufferInformation;

	namespace render
	{
		class MetalGpuDevice;

		/** @addtogroup MetalGpuBackend
		 *  @{
		 */

		/**
		 * Metal implementation of GpuMemoryManager. Creates buffers and textures inside placement heaps, avoiding a driver
		 * allocation per resource. Per memory type it owns a persistent TLSF allocator for long-lived resources, and a page
		 * pool shared by the scratch linear allocators it creates for transient resources. Resources can be allocated from
		 * either, or placed at an allocation that already has memory. Aliased resources and the pages of virtual resources
		 * use the private memory type.
		 *
		 * Returned buffers and textures are owned by the caller. Their GpuAllocation must be freed through
		 * its allocator once the resource retires. Only requests the persistent allocators cannot satisfy fall back to a
		 * direct device allocation with an empty allocation. Scratch allocators never fall back, since a direct allocation
		 * would escape their frame retirement.
		 *
		 * @note	Thread safe.
		 */
		class MetalGpuMemoryManager final : public GpuMemoryManager
		{
		public:
			/**
			 * @param	device					Device whose memory the manager owns. Its capabilities must be initialized.
			 * @param	frameCompletionTracker	Tracker whose marker is the device's frame index. The transient heap pool and the page
			 *									pool defer the reuse of released memory against it.
			 */
			MetalGpuMemoryManager(MetalGpuDevice& device, IGpuCompletionTracker& frameCompletionTracker);

			/** Releases every heap. All resources placed in them must have been destroyed beforehand. */
			~MetalGpuMemoryManager() override;

			MetalGpuMemoryManager(const MetalGpuMemoryManager&) = delete;
			MetalGpuMemoryManager& operator=(const MetalGpuMemoryManager&) = delete;

			/** Returns the memory type a buffer described by @p information allocates from. */
			static MetalMemoryType GetBufferMemoryType(const GpuBufferInformation& information);

			/**
			 * Returns the residency set covering every allocation of the manager. The set must be attached to every queue
			 * and committed before the command buffers that depend on its changes, but its contents are managed by the
			 * manager.
			 */
			MetalResidencySet& GetResidencySet() { return mResidencySet; }

			/**
			 * Creates a buffer of @p length bytes in @p memoryType memory. If @p requestedAllocation already has memory the
			 * buffer is placed there, otherwise it is allocated from its allocator, which must provide heaps of
			 * @p memoryType. On success @p outAllocation receives the memory backing the buffer, or is left empty if the
			 * buffer was allocated directly from the device. Returns nil on failure. Release the buffer through FreeMemory().
			 */
			id<MTLBuffer> CreateBuffer(u64 length, MetalMemoryType memoryType, const GpuAllocation& requestedAllocation, GpuAllocation& outAllocation);

			/**
			 * Creates a texture described by @p descriptor, see CreateBuffer(). The memory type is derived from the
			 * descriptor's storage mode, and storage modes without a memory type are always allocated directly from the
			 * device. The descriptor must be untracked, like the heaps. Release the texture through FreeMemory().
			 */
			id<MTLTexture> CreateTexture(MTLTextureDescriptor* descriptor, const GpuAllocation& requestedAllocation, GpuAllocation& outAllocation);

			/**
			 * Creates storage for an acceleration structure of @p size bytes in private memory, placed in a heap of the persistent
			 * allocator if it fits, see CreateBuffer(). Returns nil on failure. Release the structure through FreeMemory().
			 */
			id<MTLAccelerationStructure> CreateAccelerationStructure(u64 size, GpuAllocation& outAllocation);

			/**
			 * Releases the memory of a resource created by CreateBuffer(), CreateTexture() or CreateAccelerationStructure(),
			 * given the allocation they output. The GPU must have finished every command buffer that accesses the resource.
			 */
			void FreeMemory(id<MTLResource> resource, GpuAllocation& allocation);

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

		private:
			using GpuMemoryAllocator = TGpuTlsfAllocator<MetalHeapBackend>;
			using LinearPagePool = TGpuLinearPagePool<MetalHeapBackend>;
			using ScratchAllocator = TGpuLinearAllocator<MetalHeapBackend>;
			using ThreadSafeScratchAllocator = TGpuLinearAllocator<MetalHeapBackend, ThreadSafe>;

			/** Returns the persistent allocator of @p memoryType. */
			IGpuAllocator& GetGpuMemoryAllocator(MetalMemoryType memoryType);

			/** Returns the scratch page pool for @p memoryType, creating it on first use. */
			LinearPagePool& GetOrCreateLinearPagePool(MetalMemoryType memoryType);

			/** Adds @p texture, placed in a heap, to the residency set if it can be bound as an attachment. */
			void AddHeapAttachmentResidency(id<MTLTexture> texture);

			MetalGpuDevice& mDevice;
			MetalResidencySet mResidencySet;
			MetalHeapBackend mHeapBackend;
			TUnique<GpuMemoryAllocator> mGpuMemoryAllocators[(u32)MetalMemoryType::Count];
			TUnique<LinearPagePool> mLinearPagePools[(u32)MetalMemoryType::Count];
			Mutex mLinearPagePoolMutex;

			/** Transient heap pool of the private memory type, owned by GpuMemoryManager. */
			IGpuTransientHeapPool* mTransientHeapPool = nullptr;

			/** Page pool of the private memory type, owned by GpuMemoryManager. Null without RSC_VIRTUAL_BUFFERS. */
			IGpuPagePool* mPagePool = nullptr;
		};

		/** @} */
	} // namespace render
} // namespace b3d
