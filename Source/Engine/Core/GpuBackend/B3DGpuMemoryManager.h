//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Utility/B3DTArrayView.h"

namespace b3d
{
	class IGpuAllocator;
	class IGpuCompletionTracker;
	class IGpuPagePool;
	class IGpuTransientHeapPool;
	struct GpuMemoryRequirements;
	struct GpuBufferCreateInformation;
	struct TextureCreateInformation;

	/** @addtogroup GpuBackend
	 *  @{
	 */

	/** Flags that control how GpuMemoryManager::CreateScratchAllocator() creates an allocator. */
	enum class GpuScratchAllocatorFlag
	{
		None = 0,
		ThreadSafe = 1 << 0 /**< The allocator may be used from multiple threads at once. */
	};

	using GpuScratchAllocatorFlags = Flags<GpuScratchAllocatorFlag>;
	B3D_FLAGS_OPERATORS(GpuScratchAllocatorFlag)

	/**
	 * Owns the GPU memory of a device: native heaps, and the allocators and pools placed on them, per memory type. Also decides which memory
	 * type a resource is placed in. A GpuMemoryRequirements::MemoryType is only meaningful to the manager that reported it.
	 *
	 * @note	Thread safe unless noted otherwise.
	 */
	class GpuMemoryManager
	{
	public:
		B3D_EXPORT virtual ~GpuMemoryManager();

		/** Returns current device memory usage in bytes, or no value if unavailable. On unified devices it may overlap process memory. */
		virtual TOptional<u64> GetDeviceMemoryUsage() const { return std::nullopt; }

		/**
		 * Returns total device memory capacity in bytes, or no value if unavailable. The backing memory can be shared
		 * with the CPU or other processes. The driver's current allocation budget can be smaller than this capacity.
		 */
		TOptional<u64> GetDeviceMemoryCapacity() const { return mDeviceMemoryCapacity; }

		/** @name Memory types
		 *  @{
		 */

		/** Returns the memory a texture described by @p createInformation needs. */
		virtual GpuMemoryRequirements GetMemoryRequirements(const TextureCreateInformation& createInformation) const = 0;

		/** Returns the memory a buffer described by @p createInformation needs. */
		virtual GpuMemoryRequirements GetMemoryRequirements(const GpuBufferCreateInformation& createInformation) const = 0;

		/** @} */

		/** @name Persistent memory: long-lived resources
		 *  @{
		 */

		/** Returns the persistent allocator for memory type @p memoryType, as reported by GetMemoryRequirements(). */
		virtual IGpuAllocator& GetPersistentAllocator(GpuMemoryType memoryType) = 0;

		/** Appends every persistent allocator created so far to @p outAllocators. */
		virtual void GetPersistentAllocators(TArray<IGpuAllocator*>& outAllocators) = 0;

		/** @} */

		/** @name Scratch memory: short-lived buffers (mainly staging/readback buffers), retired through a completion tracker
		 *  @{
		 */

		/**
		 * Creates a scratch (linear) allocator for memory type @p memoryType, owned by the caller. It draws pages from a page pool shared by
		 * every scratch allocator of the memory type, and retires them against @p completionTracker. Without GpuScratchAllocatorFlag::ThreadSafe
		 * in @p flags the allocator must only be used by one thread at a time. Returns null if the manager doesn't support scratch allocators,
		 * which is the default.
		 */
		B3D_EXPORT virtual TUnique<IGpuAllocator> CreateScratchAllocator(GpuMemoryType memoryType, IGpuCompletionTracker& completionTracker, GpuScratchAllocatorFlags flags = GpuScratchAllocatorFlag::None);

		/** @} */

		/** @name Transient memory: aliased resources placed by GpuTransientResourceAllocator (mainly frame graph resources)
		 *  @{
		 */

		/**
		 * Returns the transient heap pool that aliased resources of memory type @p memoryType, as reported by GetMemoryRequirements(), are
		 * placed in. Several memory types may share one pool. Null if the memory type cannot be aliased, which is the default.
		 */
		B3D_EXPORT virtual IGpuTransientHeapPool* GetTransientHeapPool(GpuMemoryType memoryType);

		/** Returns every transient heap pool. */
		B3D_EXPORT TArrayView<IGpuTransientHeapPool* const> GetTransientHeapPools() const;

		/** @} */

		/** @name Virtual memory: pages of virtual buffers and textures
		 *  @{
		 */

		/**
		 * Returns the page pool for @p memoryType, as reported by GetMemoryRequirements() for a virtual resource. A page pool owns the heaps
		 * whose memory GpuPageTable commits to the pages of virtual buffers and textures. Null if there is none, which is the default: managers
		 * of devices with RSC_VIRTUAL_BUFFERS or RSC_VIRTUAL_TEXTURES override it.
		 */
		B3D_EXPORT virtual IGpuPagePool* GetPagePool(GpuMemoryType memoryType);

		/** @} */

		/** Reclaims unused memory of every transient heap pool and page pool. Render thread only. */
		B3D_EXPORT void ReclaimUnusedMemory();

	protected:
		/** Registers @p pool, takes ownership of it, and returns it. Must only be called during construction. */
		B3D_EXPORT IGpuTransientHeapPool* AddTransientHeapPool(TUnique<IGpuTransientHeapPool> pool);

		/** Registers @p pool, takes ownership of it, and returns it. Must only be called during construction. */
		B3D_EXPORT IGpuPagePool* AddPagePool(TUnique<IGpuPagePool> pool);

		/**
		 * Destroys the pools added by AddTransientHeapPool() and AddPagePool(). Subclasses call it in their destructor, before destroying the
		 * heap backends the pools create heaps with. Every resource placed in the pools must be destroyed by then.
		 */
		B3D_EXPORT void DestroyPools();

		/** Set by the backend during construction if it can determine the size of the device memory pool. */
		TOptional<u64> mDeviceMemoryCapacity;

	private:
		TArray<IGpuTransientHeapPool*> mTransientHeapPools; /**< Owned. */
		TArray<IGpuPagePool*> mPagePools; /**< Owned. */
	};

	/** @} */
} // namespace b3d
