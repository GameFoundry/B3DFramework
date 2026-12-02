//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DNullPrerequisites.h"
#include "GpuBackend/B3DGpuMemoryManager.h"
#include "GpuBackend/Allocators/B3DGpuTlsfAllocator.h"

namespace b3d
{
	namespace render
	{
		/** @addtogroup NullGpuBackend
		 *  @{
		 */

		/** Heap created by NullHeapBackend. It has no backing memory. */
		struct NullGpuHeap : IGpuHeap
		{
			u64 Size = 0; /**< Size of the heap in bytes. */
		};

		/** Heap backend for the null device. Heaps only exist to give GPU allocations an identity. */
		class NullHeapBackend
		{
		public:
			using HeapHandle = IGpuHeap*;

			/** Initializer struct for CreateHeap(). The null backend has no heap properties. */
			struct HeapCreateInformation
			{ };

			/** Creates a heap of @p sizeInBytes bytes. */
			HeapHandle CreateHeap(u64 sizeInBytes, const HeapCreateInformation& createInformation);

			/** Destroys a heap previously created with CreateHeap(). */
			void DestroyHeap(HeapHandle handle);
		};

		/** Null implementation of GpuMemoryManager. It has a single memory type, GpuMemoryType(0), whose heaps have no backing memory. */
		class NullGpuMemoryManager final : public GpuMemoryManager
		{
		public:
			/**
			 * @param	device					Device whose memory the manager owns.
			 * @param	frameCompletionTracker	Tracker whose marker is the device's frame index. The pools defer the reuse of released memory
			 *									against it.
			 */
			NullGpuMemoryManager(const GpuDevice& device, IGpuCompletionTracker& frameCompletionTracker);
			~NullGpuMemoryManager() override;

			/**
			 * @name GpuMemoryManager Interface
			 *  @{
			 */

			GpuMemoryRequirements GetMemoryRequirements(const TextureCreateInformation& createInformation) const override;
			GpuMemoryRequirements GetMemoryRequirements(const GpuBufferCreateInformation& createInformation) const override;
			IGpuAllocator& GetPersistentAllocator(GpuMemoryType memoryType) override;
			void GetPersistentAllocators(TArray<IGpuAllocator*>& outAllocators) override { outAllocators.Add(mPersistentAllocator.get()); }
			IGpuTransientHeapPool* GetTransientHeapPool(GpuMemoryType memoryType) override;
			IGpuPagePool* GetPagePool(GpuMemoryType memoryType) override;

			/** @} */

		private:
			const GpuDevice& mDevice;
			NullHeapBackend mHeapBackend;
			TUnique<TGpuTlsfAllocator<NullHeapBackend>> mPersistentAllocator; /**< Allocator for the device's only memory type. */
			IGpuTransientHeapPool* mTransientHeapPool = nullptr; /**< Transient heap pool of the device's only memory type, owned by GpuMemoryManager. */
			IGpuPagePool* mPagePool = nullptr; /**< Page pool of the device's only memory type, owned by GpuMemoryManager. */
		};

		/** @} */
	} // namespace render
} // namespace b3d

B3D_STATIC_ASSERT_HEAP_BACKEND_IS_VALID(b3d::render::NullHeapBackend);
