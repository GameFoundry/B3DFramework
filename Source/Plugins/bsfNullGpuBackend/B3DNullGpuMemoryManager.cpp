//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DNullGpuMemoryManager.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/Allocators/B3DGpuTransientHeapPool.h"
#include "GpuBackend/Allocators/B3DGpuPagePool.h"
#include "Image/B3DPixelUtility.h"
#include "Image/B3DTexture.h"

namespace b3d
{
	namespace render
	{
		IGpuHeap* NullHeapBackend::CreateHeap(u64 sizeInBytes, const HeapCreateInformation& createInformation)
		{
			NullGpuHeap* heap = B3DNew<NullGpuHeap>();
			heap->Size = sizeInBytes;

			return heap;
		}

		void NullHeapBackend::DestroyHeap(HeapHandle handle)
		{
			B3DDelete(static_cast<NullGpuHeap*>(handle));
		}

		NullGpuMemoryManager::NullGpuMemoryManager(const GpuDevice& device, IGpuCompletionTracker& frameCompletionTracker)
			: mDevice(device)
		{
			TGpuTlsfAllocator<NullHeapBackend>::Configuration configuration;
			configuration.InitialHeapSize = 64ull * 1024 * 1024;
			configuration.MaxHeapSize = 256ull * 1024 * 1024;
			configuration.GrowthFactor = 2;
			configuration.MaxEmptyHeapCount = 1;
			configuration.MinAllocationSize = 16;
			configuration.DeferralMode = GpuAllocatorFreeDeferralMode::ResourceLifecycle;

			mPersistentAllocator = B3DMakeUnique<TGpuTlsfAllocator<NullHeapBackend>>(&mHeapBackend, nullptr, configuration);

			TGpuTransientHeapPool<NullHeapBackend>::Configuration transientConfiguration;
			transientConfiguration.CompletionTracker = &frameCompletionTracker;
			mTransientHeapPool = AddTransientHeapPool(B3DMakeUnique<TGpuTransientHeapPool<NullHeapBackend>>(&mHeapBackend, transientConfiguration));

			TGpuPagePool<NullHeapBackend>::Configuration pageConfiguration;
			pageConfiguration.CompletionTracker = &frameCompletionTracker;
			pageConfiguration.MaxEmptyHeapCount = 1;
			mPagePool = AddPagePool(B3DMakeUnique<TGpuPagePool<NullHeapBackend>>(&mHeapBackend, pageConfiguration));
		}

		NullGpuMemoryManager::~NullGpuMemoryManager()
		{
			DestroyPools();
		}

		GpuMemoryRequirements NullGpuMemoryManager::GetMemoryRequirements(const TextureCreateInformation& createInformation) const
		{
			const TextureProperties properties(createInformation);

			u64 size = 0;
			for(u32 mipLevel = 0; mipLevel <= properties.MipMapCount; mipLevel++)
			{
				const u32 mipWidth = std::max(1u, properties.Width >> mipLevel);
				const u32 mipHeight = std::max(1u, properties.Height >> mipLevel);
				const u32 mipDepth = std::max(1u, properties.Depth >> mipLevel);

				size += (u64)PixelUtility::GetMemorySize(mipWidth, mipHeight, mipDepth, properties.Format) * properties.GetFaceCount();
			}

			GpuMemoryRequirements output;
			output.Size = std::max(size, (u64)1) * std::max(properties.SampleCount, 1u);
			output.Alignment = 256;

			return output;
		}

		GpuMemoryRequirements NullGpuMemoryManager::GetMemoryRequirements(const GpuBufferCreateInformation& createInformation) const
		{
			GpuMemoryRequirements output;
			output.Size = std::max(b3d::GpuBuffer::CalculateTotalBufferSize(createInformation, mDevice), 1u);
			output.Alignment = 16;

			return output;
		}

		IGpuAllocator& NullGpuMemoryManager::GetPersistentAllocator(GpuMemoryType memoryType)
		{
			B3D_ASSERT(memoryType == GpuMemoryType(0));

			return *mPersistentAllocator;
		}

		IGpuTransientHeapPool* NullGpuMemoryManager::GetTransientHeapPool(GpuMemoryType memoryType)
		{
			return memoryType == GpuMemoryType(0) ? mTransientHeapPool : nullptr;
		}

		IGpuPagePool* NullGpuMemoryManager::GetPagePool(GpuMemoryType memoryType)
		{
			return memoryType == GpuMemoryType(0) ? mPagePool : nullptr;
		}
	} // namespace render
} // namespace b3d
