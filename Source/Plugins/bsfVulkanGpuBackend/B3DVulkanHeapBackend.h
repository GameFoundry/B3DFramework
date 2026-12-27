//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DVulkanPrerequisites.h"
#include "GpuBackend/Allocators/B3DGpuAllocator.h"
#include "Utility/B3DPool.h"
#include "Threading/B3DThreading.h"

namespace b3d
{
	namespace render
	{
		class VulkanGpuDevice;
	}

	/** @addtogroup Vulkan
	 *  @{
	 */

	/** References a Vulkan memory heap, as returned by VulkanHeapBackend. */
	struct VulkanGpuHeap : IGpuHeap
	{
		VkDeviceMemory Memory = VK_NULL_HANDLE; /**< Backing device memory. Resources are bound at allocator-supplied offsets. */
		VkDeviceSize Size = 0; /**< Total heap size in bytes. */
		void* Mapped = nullptr; /**< Persistent CPU map; nullptr unless @c VulkanHeapCreateInformation::MapPersistently was set. */
		u32 MemoryTypeIndex = 0; /**< Index into VkPhysicalDeviceMemoryProperties::memoryTypes. Can differ from the requested type (see VulkanHeapBackend::CreateHeap()). */
	};

	/** Downcasts an opaque engine heap handle to the concrete Vulkan heap it must refer to. */
	inline VulkanGpuHeap& ToVulkanGpuHeap(IGpuHeap* heap)
	{
		B3D_ASSERT(heap != nullptr);
		return *static_cast<VulkanGpuHeap*>(heap);
	}

	/** Memory property flags that choose a Vulkan memory type. */
	struct VulkanMemoryFlags
	{
		VulkanMemoryFlags() = default;
		VulkanMemoryFlags(VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred, VkMemoryPropertyFlags excluded = 0)
			: Required(required), Preferred(preferred), Excluded(excluded)
		{ }

		VkMemoryPropertyFlags Required = 0; /**< Flags the type must have. */
		VkMemoryPropertyFlags Preferred = 0; /**< Flags the type should have. The type with the most of them wins, the lowest index on a tie. */
		VkMemoryPropertyFlags Excluded = 0; /**< Flags the type must not have. */
	};

	/** Initializer struct for VulkanHeapBackend::CreateHeap. */
	struct VulkanHeapCreateInformation
	{
		u32 MemoryTypeBits = ~0u; /**< Bitmask of memory-type indices that can satisfy this heap. */
		VkMemoryPropertyFlags PropertyFlags = 0; /**< Required Vulkan memory-property flags. */
		bool MapPersistently = false; /**< If true, the heap is mapped until it is destroyed, if its memory type is host-visible. */

		/**
		 * Memory type the heap is in instead once the Vulkan heap of its own type is close to full, or its allocation fails.
		 * VK_MAX_MEMORY_TYPES for none.
		 */
		u32 FallbackMemoryTypeIndex = VK_MAX_MEMORY_TYPES;
	};

	/** Vulkan implementation of the GpuHeapBackend trait. */
	class VulkanHeapBackend
	{
	public:
		using HeapHandle = IGpuHeap*;
		using HeapCreateInformation = VulkanHeapCreateInformation;

		/**
		 * @param	device				Device the heaps are allocated on.
		 * @param	memoryProperties	Memory properties of the device. Must outlive the backend.
		 */
		B3D_VULKAN_EXPORT VulkanHeapBackend(render::VulkanGpuDevice& device, const VkPhysicalDeviceMemoryProperties& memoryProperties);
		B3D_VULKAN_EXPORT ~VulkanHeapBackend();

		VulkanHeapBackend(const VulkanHeapBackend&) = delete;
		VulkanHeapBackend& operator=(const VulkanHeapBackend&) = delete;

		/** @name GpuHeapBackend trait surface.
		 *  @{
		 */

		/**
		 * Allocates a backing heap of @p sizeInBytes bytes according to @p createInformation. Returns a
		 * stable VulkanGpuHeap pointer (as IGpuHeap*) minted from the backend's pool. A heap with a fallback memory type is in that type
		 * instead when the Vulkan heap of its own type is close to full or can't be allocated.
		 */
		B3D_VULKAN_EXPORT HeapHandle CreateHeap(u64 sizeInBytes, const HeapCreateInformation& createInformation);

		/** Frees the device memory and returns the heap object to the pool. */
		B3D_VULKAN_EXPORT void DestroyHeap(HeapHandle handle);

		/** @} */

		/** Returns bytes reserved by engine heaps in device-local memory types. */
		B3D_VULKAN_EXPORT u64 GetDeviceMemoryUsage() const;

	private:
		render::VulkanGpuDevice* mDevice = nullptr;
		const VkPhysicalDeviceMemoryProperties& mMemoryProperties;
		VkDevice mLogicalDevice = VK_NULL_HANDLE;

		/** Pool of heap objects with stable addresses. Guarded by mHeapPoolMutex — CreateHeap/DestroyHeap are called concurrently from per-memory-type allocators. */
		TPool<VulkanGpuHeap> mHeapPool;
		mutable Mutex mHeapPoolMutex;

		/** Bytes of each Vulkan memory heap the backend's heaps use. Guarded by mHeapPoolMutex. */
		VkDeviceSize mMemoryHeapUsage[VK_MAX_MEMORY_HEAPS]{};
	};

	/** @} */
} // namespace b3d
