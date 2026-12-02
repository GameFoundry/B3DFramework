//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DMetalHeapBackend.h"
#include "B3DMetalGpuDevice.h"
#include "B3DMetalResidencySet.h"
#include "GpuBackend/B3DGpuVirtualMemory.h"
#include "Debug/B3DLog.h"

namespace b3d
{
	namespace render
	{
		MetalHeapBackend::MetalHeapBackend(MetalGpuDevice& device, MetalResidencySet& residencySet)
			: mDevice(device), mResidencySet(residencySet)
		{ }

		MetalHeapBackend::HeapHandle MetalHeapBackend::CreateHeap(u64 sizeInBytes, const HeapCreateInformation& createInformation)
		{
			id<MTLDevice> device = mDevice.GetMetalDevice();
			if (device == nil)
				return nullptr;

			if (createInformation.MemoryType >= MetalMemoryType::Count)
			{
				B3D_LOG(Error, LogRenderBackend, "MetalHeapBackend: invalid memory type {0}.", (u32)createInformation.MemoryType);
				return nullptr;
			}

			MTLHeapDescriptor* heapDescriptor = [[MTLHeapDescriptor alloc] init];
			heapDescriptor.size = sizeInBytes;
			heapDescriptor.storageMode = GetMemoryTypeStorageMode(createInformation.MemoryType);
			heapDescriptor.cpuCacheMode = MTLCPUCacheModeDefaultCache;
			heapDescriptor.type = MTLHeapTypePlacement;
			heapDescriptor.hazardTrackingMode = MTLHazardTrackingModeUntracked;

			const bool hasSparsePages = createInformation.Flags.IsSet(MetalHeapFlag::SparsePages);
			if (hasSparsePages)
			{
				static_assert(kGpuPageSize == 64 * 1024, "Heap pages must match MTLSparsePageSize64.");
				heapDescriptor.maxCompatiblePlacementSparsePageSize = MTLSparsePageSize64;
			}

			id<MTLHeap> heap = [device newHeapWithDescriptor:heapDescriptor];

			if (heap == nil)
			{
				B3D_LOG(Error, LogRenderBackend, "MetalHeapBackend: newHeapWithDescriptor failed for {0} bytes, memory type {1}.", sizeInBytes, (u32)createInformation.MemoryType);
				return nullptr;
			}

			if (hasSparsePages)
				heap.label = @"Banshee page heap";
			else if (createInformation.MemoryType == MetalMemoryType::Shared)
				heap.label = @"Banshee shared placement heap";
			else
				heap.label = @"Banshee private placement heap";

			// Covers every resource placed in the heap
			mResidencySet.Add(heap);

			MetalGpuHeap* heapWrapper = nullptr;
			{
				Lock lock(mHeapPoolMutex);
				heapWrapper = mHeapPool.Allocate();
			}

			heapWrapper->Heap = heap;
			heapWrapper->Size = sizeInBytes;
			heapWrapper->MemoryType = createInformation.MemoryType;

			return heapWrapper;
		}

		void MetalHeapBackend::DestroyHeap(HeapHandle handle)
		{
			if (handle == nullptr)
				return;

			MetalGpuHeap& heap = ToMetalGpuHeap(handle);
			mResidencySet.Remove(heap.Heap);

			heap.Heap = nullptr;
			heap.Size = 0;
			heap.MemoryType = MetalMemoryType::Private;

			Lock lock(mHeapPoolMutex);
			mHeapPool.Release(&heap);
		}
	} // namespace render
} // namespace b3d
