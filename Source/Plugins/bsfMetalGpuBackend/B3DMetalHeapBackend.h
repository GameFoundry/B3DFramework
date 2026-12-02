//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DMetalPrerequisites.h"
#include "GpuBackend/Allocators/B3DGpuAllocator.h"
#include "Utility/B3DPool.h"
#include "Threading/B3DThreading.h"

namespace b3d
{
	namespace render
	{
		class MetalGpuDevice;
		class MetalResidencySet;

		/** @addtogroup MetalGpuBackend
		 *  @{
		 */

		/** References a Metal memory heap, as returned by MetalHeapBackend. */
		struct MetalGpuHeap : IGpuHeap
		{
			id<MTLHeap> Heap = nullptr; /**< Backing placement heap. Resources are placed at allocator-supplied offsets. */
			u64 Size = 0; /**< Total heap size in bytes. */
			MetalMemoryType MemoryType = MetalMemoryType::Private; /**< Memory type of the heap. */
		};

		/** Downcasts an opaque engine heap handle to the concrete Metal heap it must refer to. */
		inline MetalGpuHeap& ToMetalGpuHeap(IGpuHeap* heap)
		{
			B3D_ASSERT(heap != nullptr);
			return *static_cast<MetalGpuHeap*>(heap);
		}

		/** Returns the storage mode backing @p memoryType. */
		inline MTLStorageMode GetMemoryTypeStorageMode(MetalMemoryType memoryType)
		{
			switch (memoryType)
			{
			case MetalMemoryType::Shared:
				return MTLStorageModeShared;
			case MetalMemoryType::Private:
			default:
				return MTLStorageModePrivate;
			}
		}

		/** Flags that describe how the memory of a heap created by MetalHeapBackend is used. */
		enum class MetalHeapFlag
		{
			None = 0,

			/** The heap's memory is mapped to the pages of placement sparse resources whose sparse page size is kGpuPageSize or smaller. */
			SparsePages = 1 << 0
		};

		typedef Flags<MetalHeapFlag> MetalHeapFlags;
		B3D_FLAGS_OPERATORS(MetalHeapFlag)

		/** Initializer struct for MetalHeapBackend::CreateHeap. */
		struct MetalHeapCreateInformation
		{
			MetalMemoryType MemoryType = MetalMemoryType::Private; /**< Memory type of the heap to create. */
			MetalHeapFlags Flags = MetalHeapFlag::None;
		};

		/**
		 * Metal implementation of the GpuHeapBackend trait. Creates untracked placement heaps, so the engine-side allocators
		 * decide resource offsets. Heaps are made resident through the memory manager's residency set for their whole lifetime.
		 *
		 * @note	Thread safe.
		 */
		class MetalHeapBackend
		{
		public:
			using HeapHandle = IGpuHeap*;
			using HeapCreateInformation = MetalHeapCreateInformation;

			MetalHeapBackend(MetalGpuDevice& device, MetalResidencySet& residencySet);

			MetalHeapBackend(const MetalHeapBackend&) = delete;
			MetalHeapBackend& operator=(const MetalHeapBackend&) = delete;

			/** @name GpuHeapBackend trait surface.
			 *  @{
			 */

			/**
			 * Allocates a backing heap of @p sizeInBytes bytes according to @p createInformation. Returns a stable
			 * MetalGpuHeap pointer (as IGpuHeap*) from the backend's pool, or null on failure.
			 */
			HeapHandle CreateHeap(u64 sizeInBytes, const HeapCreateInformation& createInformation);

			/** Releases the heap and returns the heap object to the pool. */
			void DestroyHeap(HeapHandle handle);

			/** @} */

		private:
			MetalGpuDevice& mDevice;
			MetalResidencySet& mResidencySet;

			/** Pool of heap objects with stable addresses. Guarded by mHeapPoolMutex, since allocators of different memory types create and destroy heaps concurrently. */
			TPool<MetalGpuHeap> mHeapPool;
			Mutex mHeapPoolMutex;
		};

		B3D_STATIC_ASSERT_HEAP_BACKEND_IS_VALID(MetalHeapBackend);

		/** @} */
	} // namespace render
} // namespace b3d
