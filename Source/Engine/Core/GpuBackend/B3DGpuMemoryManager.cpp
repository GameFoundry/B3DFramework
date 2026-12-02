//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "GpuBackend/B3DGpuMemoryManager.h"
#include "GpuBackend/Allocators/B3DGpuResource.h"
#include "GpuBackend/Allocators/B3DGpuPagePool.h"
#include "GpuBackend/Allocators/B3DGpuTransientHeapPool.h"

using namespace b3d;

GpuMemoryManager::~GpuMemoryManager()
{
	B3D_ASSERT(mTransientHeapPools.Empty() && "The backend must destroy its transient heap pools before its heap backends.");
	B3D_ASSERT(mPagePools.Empty() && "The backend must destroy its page pools before its heap backends.");
}

TUnique<IGpuAllocator> GpuMemoryManager::CreateScratchAllocator(GpuMemoryType /*memoryType*/, IGpuCompletionTracker& /*completionTracker*/, GpuScratchAllocatorFlags /*flags*/)
{
	// Default: context-owned scratch allocation is unsupported. Backends that support it override this.
	return nullptr;
}

IGpuTransientHeapPool* GpuMemoryManager::GetTransientHeapPool(GpuMemoryType /*memoryType*/)
{
	// Default: transient resources use persistent memory. Backends that support aliasing override this.
	return nullptr;
}

TArrayView<IGpuTransientHeapPool* const> GpuMemoryManager::GetTransientHeapPools() const
{
	return TArrayView<IGpuTransientHeapPool* const>(mTransientHeapPools.Data(), mTransientHeapPools.Size());
}

IGpuPagePool* GpuMemoryManager::GetPagePool(GpuMemoryType /*memoryType*/)
{
	return nullptr;
}

void GpuMemoryManager::ReclaimUnusedMemory()
{
	for(IGpuTransientHeapPool* pool : mTransientHeapPools)
		pool->ReclaimUnused();

	for(IGpuPagePool* pool : mPagePools)
		pool->ReclaimUnused();
}

IGpuTransientHeapPool* GpuMemoryManager::AddTransientHeapPool(TUnique<IGpuTransientHeapPool> pool)
{
	B3D_ASSERT(pool != nullptr);

	mTransientHeapPools.Add(pool.release());
	return mTransientHeapPools.Back();
}

IGpuPagePool* GpuMemoryManager::AddPagePool(TUnique<IGpuPagePool> pool)
{
	B3D_ASSERT(pool != nullptr);

	mPagePools.Add(pool.release());
	return mPagePools.Back();
}

void GpuMemoryManager::DestroyPools()
{
	for(IGpuTransientHeapPool* pool : mTransientHeapPools)
		B3DDelete(pool);

	mTransientHeapPools.Clear();

	for(IGpuPagePool* pool : mPagePools)
		B3DDelete(pool);

	mPagePools.Clear();
}
