//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DVulkanPrerequisites.h"
#include "B3DVulkanHeapBackend.h"
#include "GpuBackend/B3DGpuMemoryManager.h"
#include "GpuBackend/Allocators/B3DGpuAllocator.h"
#include "GpuBackend/Allocators/B3DGpuResource.h"
#include "GpuBackend/Allocators/B3DGpuTlsfAllocator.h"
#include "GpuBackend/Allocators/B3DGpuLinearAllocator.h"

namespace b3d
{
	namespace render
	{
		/** @addtogroup Vulkan
		 *  @{
		 */

		class VulkanBuffer;
		class VulkanGpuDevice;
		class VulkanImage;
		struct VulkanBufferCreateInformation;
		struct VulkanImageCreateInformation;

		/**
		 * Memory a native resource is bound to. Wraps a GPU allocation (offset within a VkDeviceMemory heap)
		 * plus an optional persistent map. MappedMemory is non-null when the allocation lives in a
		 * persistently-mapped, host-visible heap and points to the start of the allocation's memory range.
		 */
		struct VulkanAllocationResult
		{
			GpuAllocation Allocation; /**< Allocator slot — heap, offset, size, owning allocator, allocator-private bookkeeping. */
			void* MappedMemory = nullptr; /**< Heap.Mapped + Allocation.Offset for host-visible heaps; null otherwise. */
		};

		/**
		 * Each value represents a distinct persistent allocator heap. Index of each heap is
		 * GpuMemoryRequirements::MemoryType as reported by VulkanGpuMemoryManager.
		 *
		 * We keep heaps with optimal tiling separate from regular heaps, as their resources require a different alignment
		 * (and also the educated guess is that separation between buffers and textures will help fragmentation). Finally
		 * different memory types can have different fallbacks, so each gets its own allocator as well.
		 */
		struct VulkanMemoryType
		{
			VulkanMemoryType(u32 index, u32 fallbackIndex, bool isOptimallyTiled)
				: Index(index), FallbackIndex(fallbackIndex), IsOptimallyTiled(isOptimallyTiled)
			{ }

			/** Returns the memory type @p memoryType stands for, a GpuMemoryRequirements::MemoryType reported by VulkanGpuMemoryManager. */
			static VulkanMemoryType Decode(GpuMemoryType memoryType)
			{
				return VulkanMemoryType(memoryType.Value & kIndexMask, (memoryType.Value >> kFallbackIndexShift) & kFallbackIndexMask, (memoryType.Value & kOptimallyTiledBit) != 0);
			}

			/** Returns the GpuMemoryRequirements::MemoryType reported for this memory type. */
			GpuMemoryType Encode() const { return GpuMemoryType(Index | (FallbackIndex << kFallbackIndexShift) | (IsOptimallyTiled ? kOptimallyTiledBit : 0)); }

			u32 Index; /**< Index of the Vulkan memory type in VkPhysicalDeviceMemoryProperties::memoryTypes. */

			/** Type the persistent heaps are in once the Vulkan heap of Index is close to full, or VK_MAX_MEMORY_TYPES for none. */
			u32 FallbackIndex;

			/**
			 * Whether the memory holds optimally tiled images, which never share a persistent heap with other resources, so
			 * VkPhysicalDeviceLimits::bufferImageGranularity doesn't apply between them. Every memory type of one Index maps to one
			 * transient heap pool, which rounds its placements to that granularity.
			 */
			bool IsOptimallyTiled;

		private:
			static constexpr u32 kIndexMask = 0x1F; /**< Index takes the low 5 bits, enough for VK_MAX_MEMORY_TYPES - 1. */
			static constexpr u32 kFallbackIndexShift = 5;
			static constexpr u32 kFallbackIndexMask = 0x3F; /**< FallbackIndex takes the next 6 bits, enough for VK_MAX_MEMORY_TYPES. */
			static constexpr u32 kOptimallyTiledBit = 1u << 11;

			static_assert(VK_MAX_MEMORY_TYPES <= kIndexMask + 1 && VK_MAX_MEMORY_TYPES <= kFallbackIndexMask, "Memory type indices don't fit the encoding.");
		};

		/**
		 * Vulkan implementation of GpuMemoryManager. The memory types it reports are encoded VulkanMemoryType values. Places native resources
		 * in VkDeviceMemory heaps created by its VulkanHeapBackend.
		 */
		class VulkanGpuMemoryManager final : public GpuMemoryManager
		{
		public:
			/**
			 * @param	device					Device whose memory the manager owns. Its capabilities must be initialized.
			 * @param	frameCompletionTracker	Tracker whose marker is the device's frame index. The pools defer the reuse of released memory
			 *									against it.
			 */
			B3D_VULKAN_EXPORT VulkanGpuMemoryManager(VulkanGpuDevice& device, IGpuCompletionTracker& frameCompletionTracker);
			B3D_VULKAN_EXPORT ~VulkanGpuMemoryManager() override;

			/**
			 * @name GpuMemoryManager Interface
			 *  @{
			 */

			B3D_VULKAN_EXPORT GpuMemoryRequirements GetMemoryRequirements(const TextureCreateInformation& createInformation) const override;
			B3D_VULKAN_EXPORT GpuMemoryRequirements GetMemoryRequirements(const GpuBufferCreateInformation& createInformation) const override;
			B3D_VULKAN_EXPORT TOptional<u64> GetDeviceMemoryUsage() const override;
			B3D_VULKAN_EXPORT IGpuAllocator& GetPersistentAllocator(GpuMemoryType memoryType) override;
			B3D_VULKAN_EXPORT void GetPersistentAllocators(TArray<IGpuAllocator*>& outAllocators) override;
			B3D_VULKAN_EXPORT TUnique<IGpuAllocator> CreateScratchAllocator(GpuMemoryType memoryType, IGpuCompletionTracker& completionTracker, GpuScratchAllocatorFlags flags) override;
			B3D_VULKAN_EXPORT IGpuTransientHeapPool* GetTransientHeapPool(GpuMemoryType memoryType) override;
			B3D_VULKAN_EXPORT IGpuPagePool* GetPagePool(GpuMemoryType memoryType) override;

			/** @} */

			/** Returns the index of the memory type in @p typeBits that @p flags choose, or VK_MAX_MEMORY_TYPES if none qualifies. Thread safe. */
			B3D_VULKAN_EXPORT u32 PickMemoryTypeIndex(u32 typeBits, const VulkanMemoryFlags& flags) const;

			/**
			 * Returns the page pool of the Vulkan memory type at @p memoryTypeIndex, or null if virtual buffers and textures can't be in that
			 * memory type. Thread safe.
			 */
			B3D_VULKAN_EXPORT IGpuPagePool* GetPagePool(u32 memoryTypeIndex) const;

			/** Returns a set of properties describing the memory of the physical device. */
			const VkPhysicalDeviceMemoryProperties& GetMemoryProperties() const { return mMemoryProperties; }

			/**
			 * Returns true if the CPU can write the GPU's memory directly while the GPU still reads it at full speed: Resizable BAR on discrete
			 * GPUs, unified memory whose CPU-visible part the GPU reads at full speed (or any, with gpu.ForceDirectGpuBufferWrites). Decides
			 * buffer placement, see GpuBackendUtility::GetBufferPlacement().
			 */
			bool HasFullSpeedMappableGpuMemory() const { return mHasFullSpeedMappableGpuMemory; }

			/**
			 * @name Resource Creation
			 * @{
			 */

			/**
			 * Creates a VkBuffer described by @p createInformation, binds it to memory at @p requestedAllocation and wraps the result in a
			 * VulkanBuffer. A pending allocation suballocates the memory from its allocator, which must serve the
			 * buffer's memory type (see GetMemoryRequirements()). An allocation with memory binds the buffer to it; the
			 * buffer frees it on destruction only if the allocation is owned. Outputs the memory the buffer is in to @p outAllocation.
			 *
			 * A buffer created with VK_BUFFER_CREATE_SPARSE_BINDING_BIT gets no memory: @p requestedAllocation must be empty, and its pages
			 * are bound by page mappings (see GpuPageTable).
			 *
			 * Thread safe if the allocation's allocator is.
			 */
			B3D_VULKAN_EXPORT VulkanBuffer* CreateBuffer(const VulkanBufferCreateInformation& createInformation, const GpuAllocation& requestedAllocation, GpuAllocation& outAllocation);

			/**
			 * Creates a VkBuffer described by @p createInformation, suballocates compatible memory from the persistent allocators and
			 * binds the two together, and wraps the result in a VulkanBuffer. For buffers the engine never sees as a GpuBuffer. The
			 * memory is of the type @p memoryFlags choose, or of the type @p fallbackMemoryFlags choose once the first one's Vulkan heap
			 * is close to full.
			 *
			 * Thread safe.
			 */
			B3D_VULKAN_EXPORT VulkanBuffer* CreateBuffer(const VulkanBufferCreateInformation& createInformation, const VulkanMemoryFlags& memoryFlags,
				const TOptional<VulkanMemoryFlags>& fallbackMemoryFlags);

			/**
			 * Creates a VkImage described by @p createInformation, suballocates memory of the type @p memoryFlags choose from the
			 * persistent allocators and binds the two together, and wraps the result in a VulkanImage.
			 *
			 * Thread safe.
			 */
			B3D_VULKAN_EXPORT VulkanImage* CreateImage(const VulkanImageCreateInformation& createInformation, const VulkanMemoryFlags& memoryFlags);

			/**
			 * Creates a VkImage described by @p createInformation, binds it to memory at @p requestedAllocation and wraps the result in a
			 * VulkanImage. Allocation rules match CreateBuffer(const VulkanBufferCreateInformation&, const GpuAllocation&, GpuAllocation&).
			 * Outputs the memory the image is in to @p outAllocation.
			 *
			 * Thread safe if the allocation's allocator is.
			 */
			B3D_VULKAN_EXPORT VulkanImage* CreateImage(const VulkanImageCreateInformation& createInformation, const GpuAllocation& requestedAllocation, GpuAllocation& outAllocation);

			/**
			 * Creates the sparse VkImage of a virtual texture, described by @p createInformation, and wraps it in a VulkanImage without
			 * memory. Its pages are laid out as @p virtualLayout describes, and its mip tails start at the opaque offset @p mipTailOffset,
			 * @p mipTailStride apart per array layer. Page mappings bind memory to it later, see VulkanGpuPageMappingQueue.
			 *
			 * Thread safe.
			 */
			B3D_VULKAN_EXPORT VulkanImage* CreateSparseImage(const VulkanImageCreateInformation& createInformation, const GpuVirtualTextureLayout& virtualLayout, VkDeviceSize mipTailOffset, VkDeviceSize mipTailStride);

			/**
			 * Returns @p allocation to its allocator's free pool synchronously. The slot becomes
			 * immediately available for reuse.
			 *
			 * Caller must guarantee the GPU is no longer using the underlying memory range.
			 *
			 * Thread safe.
			 */
			B3D_VULKAN_EXPORT void FreeMemory(VulkanAllocationResult& allocation);

			/**
			 * Returns the persistent CPU pointer for @p allocation, offset by @p offset bytes. The allocation must
			 * live in a host-visible memory type (heaps for those types are persistently mapped on creation).
			 *
			 * Thread safe.
			 */
			B3D_VULKAN_EXPORT u8* MapMemory(const VulkanAllocationResult& allocation, VkDeviceSize offset = 0) const;

			/**
			 * No-op for persistently-mapped heaps; retained for symmetry with MapMemory.
			 *
			 * Thread safe.
			 */
			B3D_VULKAN_EXPORT void UnmapMemory(const VulkanAllocationResult& allocation) const;

			/**
			 * Invalidates @p [offset, offset+size) within @p allocation so subsequent CPU reads observe GPU writes.
			 * Only relevant for non-coherent memory.
			 *
			 * Thread safe.
			 */
			B3D_VULKAN_EXPORT void InvalidateMemory(const VulkanAllocationResult& allocation, VkDeviceSize offset = 0, VkDeviceSize size = VK_WHOLE_SIZE) const;

			/**
			 * Flushes @p [offset, offset+size) within @p allocation so subsequent GPU reads observe CPU writes.
			 * Only relevant for non-coherent memory.
			 *
			 * Thread safe.
			 */
			B3D_VULKAN_EXPORT void FlushMemory(const VulkanAllocationResult& allocation, VkDeviceSize offset = 0, VkDeviceSize size = VK_WHOLE_SIZE) const;

			/** @} */

			/** Returns the device heap backend. */
			VulkanHeapBackend& GetHeapBackend() const { return *mHeapBackend; }

		private:
			/**
			 * Resolves @p requestedAllocation into the memory a native resource with @p requirements is bound to. A pending allocation
			 * suballocates from its allocator; an allocation with memory is used as is.
			 */
			VulkanAllocationResult ResolveAllocation(const GpuAllocation& requestedAllocation, const VkMemoryRequirements& requirements) const;

			/** Common bind-and-wrap helper for buffers. Binds @p buffer to @p allocation and constructs the VulkanBuffer wrapper. */
			VulkanBuffer* BindBufferToAllocation(const VulkanBufferCreateInformation& createInformation, VkBuffer buffer, const VulkanAllocationResult& allocation);

			/** Common bind-and-wrap helper for images. Binds @p image to @p allocation and constructs the VulkanImage wrapper. */
			VulkanImage* BindImageToAllocation(const VulkanImageCreateInformation& createInformation, VkImage image, const VulkanAllocationResult& allocation);

			/**
			 * Returns the GPU memory allocator backing @p memoryType, lazily creating it on first use. Each allocator owns its own
			 * VkDeviceMemory heaps via the shared VulkanHeapBackend and is locked to a single memory-type index.
			 */
			TGpuTlsfAllocator<VulkanHeapBackend>& GetOrCreateGpuMemoryAllocator(const VulkanMemoryType& memoryType);

			/**
			 * Returns the shared linear page pool backing memory type @p memoryTypeIndex, lazily creating it on
			 * first use. Every GpuWorkContext's transient (linear) allocator for this memory type draws pages
			 * from (and returns drained pages to) this manager-owned, thread-safe pool, bounding the number of
			 * VkDeviceMemory heaps under bursty transient allocation. See CreateScratchAllocator.
			 */
			TGpuLinearPagePool<VulkanHeapBackend>& GetOrCreateLinearPagePool(u32 memoryTypeIndex);

			VulkanGpuDevice& mDevice;
			VkPhysicalDeviceMemoryProperties mMemoryProperties;
			bool mHasFullSpeedMappableGpuMemory = false;

			TUnique<VulkanHeapBackend> mHeapBackend;

			/** TLSF allocator of each memory type, keyed by VulkanMemoryType::Encode(). Created on first allocation. */
			UnorderedMap<GpuMemoryType, TUnique<TGpuTlsfAllocator<VulkanHeapBackend>>> mGpuMemoryAllocators;

			/** Guards lazy creation of mTlsfAllocators entries. */
			mutable Mutex mGpuMemoryAllocatorMutex;

			/** Per-memory-type shared page pool feeding every context's transient linear allocators for that type. Lazily populated. */
			TUnique<TGpuLinearPagePool<VulkanHeapBackend>> mLinearPagePools[VK_MAX_MEMORY_TYPES];

			/** Guards lazy creation of mLinearPagePools entries. */
			mutable Mutex mLinearPagePoolMutex;

			/** Transient heap pool of each Vulkan memory type, owned by GpuMemoryManager. Valid for indices below the memory type count. */
			IGpuTransientHeapPool* mTransientHeapPools[VK_MAX_MEMORY_TYPES];

			/**
			 * Page pool of each Vulkan memory type virtual buffers and textures can be in, owned by GpuMemoryManager. Null for other memory types,
			 * and for all of them if the device doesn't support virtual buffers.
			 */
			IGpuPagePool* mPagePools[VK_MAX_MEMORY_TYPES] = {};
		};

		/** @} */
	} // namespace render
} // namespace b3d
