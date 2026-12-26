//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DGpuVirtualMemoryTestSuite.h"
#include "Utility/B3DGpuBarrierTestUtility.h"
#include "Utility/B3DUnitTestGpuPipelines.h"
#include "CoreObject/B3DRenderThread.h"
#include "FileSystem/B3DFileSystem.h"
#include "GpuBackend/B3DGpuAsyncUploader.h"
#include "GpuBackend/B3DGpuBackend.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "GpuBackend/B3DGpuBarriers.h"
#include "GpuBackend/B3DGpuBindlessHeap.h"
#include "GpuBackend/B3DGpuCommandBuffer.h"
#include "GpuBackend/B3DGpuParameterSet.h"
#include "GpuBackend/B3DGpuParameterSetPool.h"
#include "GpuBackend/B3DGpuPipelineParameterLayout.h"
#include "GpuBackend/B3DGpuPipelineState.h"
#include "GpuBackend/B3DGpuWorkContext.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/B3DGpuCompletionTracker.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuDeviceCapabilities.h"
#include "GpuBackend/B3DGpuPageMappingQueue.h"
#include "GpuBackend/B3DGpuPageTable.h"
#include "GpuBackend/B3DGpuTransferQueue.h"
#include "GpuBackend/B3DGpuVirtualMemory.h"
#include "GpuBackend/Allocators/B3DGpuPagePool.h"
#include "GpuBackend/Allocators/B3DGpuResource.h"
#include "Image/B3DTexture.h"
#include "Renderer/B3DRenderer.h"

using namespace b3d;
using namespace b3d::render;

GpuVirtualMemoryTestSuite::GpuVirtualMemoryTestSuite()
	: TestSuite("GpuVirtualMemoryTestSuite")
{
	B3D_ADD_TEST(GpuVirtualMemoryTestSuite::TestPagePool)
	B3D_ADD_TEST(GpuVirtualMemoryTestSuite::TestTextureLayout)
	B3D_ADD_TEST(GpuVirtualMemoryTestSuite::TestPageTable)
	B3D_ADD_TEST(GpuVirtualMemoryTestSuite::TestVirtualTexture)
	B3D_ADD_TEST(GpuVirtualMemoryTestSuite::TestVirtualTextureDeviceLayouts)
	B3D_ADD_TEST(GpuVirtualMemoryTestSuite::TestVirtualTextureContents)
	B3D_ADD_TEST(GpuVirtualMemoryTestSuite::TestVirtualUploads)
	// TODO - Re-enable on macOS once Metal clamps sampling to the minLOD of texture views. On macOS 27.2 (Apple M5) views keep their minLOD,
	// but samples ignore it.
#if !B3D_PLATFORM_MACOS
	B3D_ADD_TEST(GpuVirtualMemoryTestSuite::TestVirtualTextureResidentMipLevel)
#endif
	B3D_ADD_TEST(GpuVirtualMemoryTestSuite::TestVirtualTextureStorageWrites)
	B3D_ADD_TEST(GpuVirtualMemoryTestSuite::TestVirtualBufferContents)
}

namespace
{
	/** Pages of a page pool heap in the tests. */
	constexpr u32 kHeapPageCount = 16;

	/** Pages of the virtual buffer in the tests. */
	constexpr u32 kPageCount = 10;

	/** Number of 4 byte elements of the virtual buffer in the tests. */
	constexpr u32 kElementCount = kPageCount * kGpuPageSize / sizeof(u32);

	/** Heap of TestHeapBackend. */
	struct TestHeap : IGpuHeap
	{ };

	/** Heap backend without memory that counts its heaps, and fails to create more than a maximum number of heaps. */
	class TestHeapBackend
	{
	public:
		using HeapHandle = IGpuHeap*;

		struct HeapCreateInformation
		{ };

		TestHeapBackend(u32 maximumHeapCount)
			: mMaximumHeapCount(maximumHeapCount)
		{ }

		IGpuHeap* CreateHeap(u64 sizeInBytes, const HeapCreateInformation&)
		{
			if(mLiveHeapCount == mMaximumHeapCount)
				return nullptr;

			B3D_ASSERT(sizeInBytes == (u64)kHeapPageCount * kGpuPageSize);

			mCreatedHeapCount++;
			mLiveHeapCount++;
			return B3DNew<TestHeap>();
		}

		void DestroyHeap(IGpuHeap* heap)
		{
			B3DDelete(static_cast<TestHeap*>(heap));
			mDestroyedHeapCount++;
			mLiveHeapCount--;
		}

		u32 GetCreatedHeapCount() const { return mCreatedHeapCount; }
		u32 GetDestroyedHeapCount() const { return mDestroyedHeapCount; }
		u32 GetLiveHeapCount() const { return mLiveHeapCount; }

	private:
		u32 mMaximumHeapCount;
		u32 mCreatedHeapCount = 0;
		u32 mDestroyedHeapCount = 0;
		u32 mLiveHeapCount = 0;
	};

	/** Completion tracker whose frames advance and complete when the test says so. */
	class TestCompletionTracker : public IGpuCompletionTracker
	{
	public:
		u64 GetCurrentMarker() const override { return mCurrentFrame; }
		bool IsMarkerComplete(u64 marker) const override { return mHasCompletedFrames && marker <= mCompletedFrame; }

		/** Starts the next frame. */
		void AdvanceFrame() { mCurrentFrame++; }

		/** Completes all frames up to and including @p frame. */
		void CompleteFrame(u64 frame)
		{
			mCompletedFrame = frame;
			mHasCompletedFrames = true;
		}

	private:
		u64 mCurrentFrame = 0;
		u64 mCompletedFrame = 0;
		bool mHasCompletedFrames = false;
	};

	using PagePool = TGpuPagePool<TestHeapBackend>;

	/** Sets the page pool configuration variables, and restores their earlier values when destroyed. */
	class PagePoolConfigurationScope
	{
	public:
		PagePoolConfigurationScope()
			: mHeapSize(gGpuVirtualMemoryPageHeapSize), mIdleFrames(gGpuVirtualMemoryPageHeapIdleFrames)
		{
			gGpuVirtualMemoryPageHeapSize.Set(kHeapPageCount * kGpuPageSize / (1024 * 1024));
			gGpuVirtualMemoryPageHeapIdleFrames.Set(2);
		}

		~PagePoolConfigurationScope()
		{
			gGpuVirtualMemoryPageHeapSize.Set(mHeapSize);
			gGpuVirtualMemoryPageHeapIdleFrames.Set(mIdleFrames);
		}

	private:
		u32 mHeapSize;
		u32 mIdleFrames;
	};

	/** Returns true if @p allocation has @p pageCount pages of @p heap, starting at @p firstPageIndex. */
	bool IsAllocation(const GpuPageAllocation& allocation, IGpuHeap* heap, u32 firstPageIndex, u32 pageCount)
	{
		return allocation.Heap == heap && allocation.Pages.FirstPageIndex == firstPageIndex && allocation.Pages.PageCount == pageCount;
	}

	/** Returns the page pool the virtual buffers of the tests take their memory from. */
	IGpuPagePool& GetBufferPagePool(GpuDevice& device)
	{
		const GpuBufferCreateInformation createInformation = GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kElementCount, GpuBufferFlag::Virtual);
		GpuMemoryManager& memoryManager = device.GetMemoryManager();
		return *memoryManager.GetPagePool(memoryManager.GetMemoryRequirements(createInformation).MemoryType);
	}

	/** Returns the pages allocated from the page pool the virtual buffers of the tests take their memory from. */
	u32 GetAllocatedPageCount(GpuDevice& device)
	{
		return GetBufferPagePool(device).GetStatistics().AllocatedPageCount;
	}

	/** Ends enough frames on the render thread for the GPU to complete the frames before. Render thread only. */
	void CompleteFrames(GpuDevice& device)
	{
		const TShared<render::Renderer> renderer = render::GetRenderer();
		for(u32 frameIndex = 0; frameIndex <= RenderThread::kMaximumFramesInFlight; frameIndex++)
		{
			renderer->BeginFrame();
			renderer->EndFrame();
		}

		device.WaitUntilIdle();
	}

	/** Returns the device the virtual texture tests run on, or null if there is none or it doesn't support virtual textures. */
	TShared<GpuDevice> GetVirtualTextureDevice()
	{
		GpuBackend& backend = GpuBackend::Instance();
		if(backend.GetDeviceCount() == 0)
			return nullptr;

		const TShared<GpuDevice> device = backend.GetDevice(0);
		if(!device->GetCapabilities().HasCapability(RSC_VIRTUAL_TEXTURES))
			return nullptr;

		return device;
	}

	/** Returns the RGBA8 texel the contents tests write at (@p x, @p y) of a mip level, in an array layer or a depth slice of a 3D texture. */
	u32 GetTestTexel(u32 slice, u32 mipLevel, u32 x, u32 y)
	{
		return 0xA0000000u | (slice << 20) | (mipLevel << 16) | ((y & 0xFF) << 8) | (x & 0xFF);
	}

	/**
	 * Returns RGBA8 pixel data of a mip level with @p width by @p height by @p depth texels, each with the value @p fnGetTexel returns for
	 * its coordinates.
	 */
	template<class GetTexelFunction>
	TShared<PixelData> CreateTestPixelData(u32 width, u32 height, u32 depth, GetTexelFunction fnGetTexel)
	{
		const TShared<PixelData> pixelData = PixelData::Create(width, height, depth, PF_RGBA8);
		for(u32 z = 0; z < depth; z++)
		{
			for(u32 y = 0; y < height; y++)
			{
				u32* row = reinterpret_cast<u32*>(pixelData->GetData() + z * pixelData->GetSlicePitch() + y * pixelData->GetRowPitch());
				for(u32 x = 0; x < width; x++)
					row[x] = fnGetTexel(x, y, z);
			}
		}

		return pixelData;
	}
}

void GpuVirtualMemoryTestSuite::TestPagePool()
{
	const PagePoolConfigurationScope configurationScope;

	{
		TestHeapBackend backend(~0u);
		TestCompletionTracker tracker;

		PagePool::Configuration configuration;
		configuration.CompletionTracker = &tracker;
		PagePool pool(&backend, configuration);

		TInlineArray<GpuPageAllocation, 4> allocations;
		B3D_TEST_ASSERT(pool.TryAllocate(0, allocations) && allocations.Empty())
		B3D_TEST_ASSERT(backend.GetCreatedHeapCount() == 0)

		// The first request creates a heap and takes the start of it
		B3D_TEST_ASSERT(pool.TryAllocate(4, allocations) && allocations.Size() == 1)
		IGpuHeap* const firstHeap = allocations[0].Heap;
		B3D_TEST_ASSERT(IsAllocation(allocations[0], firstHeap, 0, 4))

		GpuPagePoolStatistics statistics = pool.GetStatistics();
		B3D_TEST_ASSERT(statistics.HeapCount == 1 && statistics.PageCount == kHeapPageCount && statistics.AllocatedPageCount == 4)
		const GpuPageAllocation first = allocations[0];

		// A request no free run holds adds a heap for the missing pages, and takes the longest runs first
		allocations.Clear();
		B3D_TEST_ASSERT(pool.TryAllocate(20, allocations) && allocations.Size() == 2)
		IGpuHeap* const secondHeap = allocations[0].Heap;
		B3D_TEST_ASSERT(secondHeap != firstHeap && IsAllocation(allocations[0], secondHeap, 0, kHeapPageCount))
		B3D_TEST_ASSERT(IsAllocation(allocations[1], firstHeap, 4, 4))
		B3D_TEST_ASSERT(backend.GetCreatedHeapCount() == 2)
		const GpuPageAllocation second = allocations[0];
		const GpuPageAllocation third = allocations[1];

		// Reclaimed pages are free at once, and the smallest free run that holds a request is taken
		pool.FreeAndReclaim(first);
		B3D_TEST_ASSERT(pool.GetStatistics().AllocatedPageCount == 20)

		allocations.Clear();
		B3D_TEST_ASSERT(pool.TryAllocate(3, allocations) && allocations.Size() == 1)
		B3D_TEST_ASSERT(IsAllocation(allocations[0], firstHeap, 0, 3))
		const GpuPageAllocation fourth = allocations[0];

		// Freed pages are free once the GPU completes the frame they were freed in
		const u64 freeFrame = tracker.GetCurrentMarker();
		pool.Free(second);
		pool.ReclaimUnused();
		B3D_TEST_ASSERT(pool.GetStatistics().AllocatedPageCount == 23)

		tracker.AdvanceFrame();
		tracker.CompleteFrame(freeFrame);
		pool.ReclaimUnused();
		B3D_TEST_ASSERT(pool.GetStatistics().AllocatedPageCount == 7)

		// Heaps without allocated pages are destroyed once they went unused for the idle frames and the GPU completed the last frame that
		// used them, except for one
		allocations.Clear();
		B3D_TEST_ASSERT(pool.TryAllocate(kHeapPageCount, allocations) && allocations.Size() == 1 && allocations[0].Heap == secondHeap)
		const GpuPageAllocation fifth = allocations[0];

		const u64 reclaimFrame = tracker.GetCurrentMarker();
		pool.FreeAndReclaim(third);
		pool.FreeAndReclaim(fourth);
		pool.FreeAndReclaim(fifth);
		pool.ReclaimUnused();
		B3D_TEST_ASSERT(pool.GetStatistics().HeapCount == 2)

		tracker.AdvanceFrame();
		tracker.AdvanceFrame();
		pool.ReclaimUnused();
		B3D_TEST_ASSERT(pool.GetStatistics().HeapCount == 2 && backend.GetLiveHeapCount() == 2)

		tracker.CompleteFrame(reclaimFrame);
		pool.ReclaimUnused();
		statistics = pool.GetStatistics();
		B3D_TEST_ASSERT(statistics.HeapCount == 1 && statistics.PageCount == kHeapPageCount && statistics.AllocatedPageCount == 0)
		B3D_TEST_ASSERT(backend.GetLiveHeapCount() == 1 && backend.GetDestroyedHeapCount() == 1)

		// The kept heap serves the next request, and stays however long it goes unused
		allocations.Clear();
		B3D_TEST_ASSERT(pool.TryAllocate(kHeapPageCount, allocations) && allocations.Size() == 1)
		B3D_TEST_ASSERT(backend.GetCreatedHeapCount() == 2)

		pool.FreeAndReclaim(allocations[0]);
		for(u32 frameIndex = 0; frameIndex < 4; frameIndex++)
		{
			tracker.AdvanceFrame();
			tracker.CompleteFrame(tracker.GetCurrentMarker());
			pool.ReclaimUnused();
		}

		B3D_TEST_ASSERT(pool.GetStatistics().HeapCount == 1 && backend.GetLiveHeapCount() == 1)
	}

	// A request fails with nothing allocated if the heaps it needs cannot all be created
	{
		TestHeapBackend backend(2);
		TestCompletionTracker tracker;

		PagePool::Configuration configuration;
		configuration.CompletionTracker = &tracker;
		PagePool pool(&backend, configuration);

		TInlineArray<GpuPageAllocation, 4> allocations;
		B3D_TEST_ASSERT(!pool.TryAllocate(3 * kHeapPageCount, allocations) && allocations.Empty())
		B3D_TEST_ASSERT(pool.GetStatistics().HeapCount == 0)
		B3D_TEST_ASSERT(backend.GetCreatedHeapCount() == 2 && backend.GetLiveHeapCount() == 0)

		B3D_TEST_ASSERT(pool.TryAllocate(kHeapPageCount + 4, allocations) && allocations.Size() == 2)
		B3D_TEST_ASSERT(pool.GetStatistics().AllocatedPageCount == kHeapPageCount + 4)

		for(const GpuPageAllocation& allocation : allocations)
			pool.FreeAndReclaim(allocation);
	}

	// Without spares, every heap without allocated pages is destroyed
	{
		TestHeapBackend backend(~0u);
		TestCompletionTracker tracker;

		PagePool::Configuration configuration;
		configuration.CompletionTracker = &tracker;
		configuration.MaxEmptyHeapCount = 0;
		PagePool pool(&backend, configuration);

		TInlineArray<GpuPageAllocation, 4> allocations;
		B3D_TEST_ASSERT(pool.TryAllocate(1, allocations) && allocations.Size() == 1)
		pool.FreeAndReclaim(allocations[0]);

		tracker.AdvanceFrame();
		tracker.AdvanceFrame();
		tracker.CompleteFrame(tracker.GetCurrentMarker());
		pool.ReclaimUnused();
		B3D_TEST_ASSERT(pool.GetStatistics().HeapCount == 0 && backend.GetLiveHeapCount() == 0)
	}
}

void GpuVirtualMemoryTestSuite::TestTextureLayout()
{
	// A 1024x1024 texture of 4 byte texels with two layers, and a tail per layer from the 64x64 mip level down
	GpuVirtualTextureLayoutDescription layoutDescription;
	layoutDescription.Size = Vector3I(1024, 1024, 1);
	layoutDescription.MipLevelCount = 11;
	layoutDescription.ArrayLayerCount = 2;
	layoutDescription.TileSize = Vector3I(128, 128, 1);
	layoutDescription.FirstTailMipLevel = 4;
	layoutDescription.TailPageCount = 1;

	const GpuVirtualTextureLayout layout(layoutDescription);
	B3D_TEST_ASSERT(layout.GetTileCount(0) == Vector3I(8, 8, 1) && layout.GetTileCount(3) == Vector3I(1, 1, 1))
	B3D_TEST_ASSERT(layout.GetPageCountPerLayer() == 86 && layout.GetPageCount() == 172)

	// Per layer: the tail, then the mip levels from the smallest
	const auto fnIsRange = [](const GpuPageRange& range, u32 firstPageIndex, u32 pageCount)
	{
		return range.FirstPageIndex == firstPageIndex && range.PageCount == pageCount;
	};

	B3D_TEST_ASSERT(fnIsRange(layout.GetTailPages(0), 0, 1))
	B3D_TEST_ASSERT(fnIsRange(layout.GetTailPages(1), 86, 1))
	B3D_TEST_ASSERT(fnIsRange(layout.GetMipLevelPages(0, 7), 0, 1))
	B3D_TEST_ASSERT(fnIsRange(layout.GetMipLevelPages(0, 3), 1, 1))
	B3D_TEST_ASSERT(fnIsRange(layout.GetMipLevelPages(1, 4), 86, 1))
	B3D_TEST_ASSERT(fnIsRange(layout.GetMipLevelPages(1, 0), 108, 64))
	B3D_TEST_ASSERT(fnIsRange(layout.GetMipChainPages(1, 2), 86, 6))
	B3D_TEST_ASSERT(fnIsRange(layout.GetMipChainPages(1, 0), 86, 86))
	B3D_TEST_ASSERT(fnIsRange(layout.GetMipChainPages(0, 9), 0, 1))

	// Tiles are in raster order
	B3D_TEST_ASSERT(layout.GetPageIndex(0, 1, Vector3I(3, 2, 0)) == 6 + 2 * 4 + 3)
	B3D_TEST_ASSERT(layout.GetPageIndex(1, 0, Vector3I(7, 7, 0)) == 108 + 63)

	// Page runs split across tails, mip levels and array layers in order
	{
		u32 emptyRunCount = 0;
		for(const GpuVirtualTexturePageRun& run : layout.GetPageRuns(GpuPageRange(0, 0)))
		{
			(void)run;
			emptyRunCount++;
		}
		B3D_TEST_ASSERT(emptyRunCount == 0)

		// Range starting mid-mip-0 of layer 0, spanning layer 1's tail and mip 3, ending mid-mip-2 of layer 1
		TArray<GpuVirtualTexturePageRun> runs;
		for(const GpuVirtualTexturePageRun& run : layout.GetPageRuns(GpuPageRange(80, 10)))
			runs.Add(run);

		B3D_TEST_ASSERT(runs.Size() == 4)
		B3D_TEST_ASSERT(runs[0].Type == GpuVirtualTexturePageRunType::MipTiles && runs[0].ArrayLayer == 0 && runs[0].MipLevel == 0 &&
			fnIsRange(runs[0].Pages, 80, 6) && runs[0].FirstTileIndex == 58 && runs[0].GetTileCoordinate() == Vector3I(2, 7, 0))
		B3D_TEST_ASSERT(runs[1].Type == GpuVirtualTexturePageRunType::LayerTail && runs[1].ArrayLayer == 1 && runs[1].MipLevel == 4 &&
			fnIsRange(runs[1].Pages, 86, 1) && runs[1].FirstTileIndex == 0)
		B3D_TEST_ASSERT(runs[2].Type == GpuVirtualTexturePageRunType::MipTiles && runs[2].ArrayLayer == 1 && runs[2].MipLevel == 3 &&
			fnIsRange(runs[2].Pages, 87, 1) && runs[2].FirstTileIndex == 0 && runs[2].GetTileCoordinate() == Vector3I(0, 0, 0))
		B3D_TEST_ASSERT(runs[3].Type == GpuVirtualTexturePageRunType::MipTiles && runs[3].ArrayLayer == 1 && runs[3].MipLevel == 2 &&
			fnIsRange(runs[3].Pages, 88, 2) && runs[3].FirstTileIndex == 0 && runs[3].GetTileCoordinate(1) == Vector3I(1, 0, 0))
	}

	// A shared tail comes before all layers, and is not part of their mip chains
	layoutDescription.HasSharedTail = true;
	const GpuVirtualTextureLayout sharedTailLayout(layoutDescription);
	B3D_TEST_ASSERT(sharedTailLayout.GetPageCountPerLayer() == 85 && sharedTailLayout.GetPageCount() == 171)
	B3D_TEST_ASSERT(fnIsRange(sharedTailLayout.GetTailPages(1), 0, 1))
	B3D_TEST_ASSERT(fnIsRange(sharedTailLayout.GetMipLevelPages(1, 5), 0, 1))
	B3D_TEST_ASSERT(fnIsRange(sharedTailLayout.GetMipLevelPages(1, 3), 86, 1))
	B3D_TEST_ASSERT(fnIsRange(sharedTailLayout.GetMipChainPages(1, 0), 86, 85))

	{
		TArray<GpuVirtualTexturePageRun> runs;
		for(const GpuVirtualTexturePageRun& run : sharedTailLayout.GetPageRuns(GpuPageRange(0, 3)))
			runs.Add(run);

		B3D_TEST_ASSERT(runs.Size() == 3)
		B3D_TEST_ASSERT(runs[0].Type == GpuVirtualTexturePageRunType::SharedTail && runs[0].ArrayLayer == 0 && runs[0].MipLevel == 4 && fnIsRange(runs[0].Pages, 0, 1))
		B3D_TEST_ASSERT(runs[1].Type == GpuVirtualTexturePageRunType::MipTiles && runs[1].ArrayLayer == 0 && runs[1].MipLevel == 3 && fnIsRange(runs[1].Pages, 1, 1))
		B3D_TEST_ASSERT(runs[2].Type == GpuVirtualTexturePageRunType::MipTiles && runs[2].ArrayLayer == 0 && runs[2].MipLevel == 2 && fnIsRange(runs[2].Pages, 2, 1))
	}

	// All-tail texture with multiple layers (FirstTailMipLevel == 0)
	{
		GpuVirtualTextureLayoutDescription allTailDescription;
		allTailDescription.Size = Vector3I(32, 32, 1);
		allTailDescription.MipLevelCount = 6;
		allTailDescription.ArrayLayerCount = 2;
		allTailDescription.TileSize = Vector3I(128, 128, 1);
		allTailDescription.FirstTailMipLevel = 0;
		allTailDescription.TailPageCount = 2;

		const GpuVirtualTextureLayout allTailLayout(allTailDescription);
		B3D_TEST_ASSERT(allTailLayout.GetPageCount() == 4)

		TArray<GpuVirtualTexturePageRun> runs;
		for(const GpuVirtualTexturePageRun& run : allTailLayout.GetPageRuns(GpuPageRange(1, 3)))
			runs.Add(run);

		B3D_TEST_ASSERT(runs.Size() == 2)
		B3D_TEST_ASSERT(runs[0].Type == GpuVirtualTexturePageRunType::LayerTail && runs[0].ArrayLayer == 0 && fnIsRange(runs[0].Pages, 1, 1) && runs[0].FirstTileIndex == 1)
		B3D_TEST_ASSERT(runs[1].Type == GpuVirtualTexturePageRunType::LayerTail && runs[1].ArrayLayer == 1 && fnIsRange(runs[1].Pages, 2, 2) && runs[1].FirstTileIndex == 0)
	}

	// Volume tiles split the pages over depth too
	GpuVirtualTextureLayoutDescription volumeDescription;
	volumeDescription.Size = Vector3I(64, 64, 64);
	volumeDescription.MipLevelCount = 7;
	volumeDescription.ArrayLayerCount = 1;
	volumeDescription.TileSize = Vector3I(32, 32, 16);
	volumeDescription.FirstTailMipLevel = 2;
	volumeDescription.TailPageCount = 1;

	const GpuVirtualTextureLayout volumeLayout(volumeDescription);
	B3D_TEST_ASSERT(volumeLayout.GetTileCount(0) == Vector3I(2, 2, 4) && volumeLayout.GetTileCount(1) == Vector3I(1, 1, 2))
	B3D_TEST_ASSERT(volumeLayout.GetPageCount() == 1 + 2 + 16)
	B3D_TEST_ASSERT(volumeLayout.GetPageIndex(0, 0, Vector3I(1, 0, 3)) == 3 + (3 * 2 + 0) * 2 + 1)

	{
		TArray<GpuVirtualTexturePageRun> runs;
		for(const GpuVirtualTexturePageRun& run : volumeLayout.GetPageRuns(GpuPageRange(0, volumeLayout.GetPageCount())))
			runs.Add(run);

		B3D_TEST_ASSERT(runs.Size() == 3)
		B3D_TEST_ASSERT(runs[0].Type == GpuVirtualTexturePageRunType::LayerTail && fnIsRange(runs[0].Pages, 0, 1))
		B3D_TEST_ASSERT(runs[1].Type == GpuVirtualTexturePageRunType::MipTiles && runs[1].MipLevel == 1 && fnIsRange(runs[1].Pages, 1, 2) && runs[1].GetTileCoordinate(1) == Vector3I(0, 0, 1))
		B3D_TEST_ASSERT(runs[2].Type == GpuVirtualTexturePageRunType::MipTiles && runs[2].MipLevel == 0 && fnIsRange(runs[2].Pages, 3, 16) && runs[2].GetTileCoordinate(13) == Vector3I(1, 0, 3))
	}
}

void GpuVirtualMemoryTestSuite::TestPageTable()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	if(!device->GetCapabilities().HasCapability(RSC_VIRTUAL_BUFFERS))
	{
		LoggingScope logs(*this);
		logs.ExpectError("the GPU device doesn't support virtual buffers.");
		B3D_TEST_ASSERT(device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kElementCount, GpuBufferFlag::Virtual)) == nullptr)
		return;
	}

	{
		LoggingScope logs(*this);
		logs.ExpectError("A virtual buffer must be in GpuBufferMemory::Device memory");

		GpuBufferCreateInformation uploadInformation = GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kElementCount, GpuBufferFlag::Virtual);
		uploadInformation.Memory = GpuBufferMemory::Mapped;
		B3D_TEST_ASSERT(device->CreateGpuBuffer(uploadInformation) == nullptr)
	}

	GetRenderThread().PostCommand([this, &device]()
	{
		const u32 initialAllocatedPageCount = GetAllocatedPageCount(*device);

		TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kElementCount, GpuBufferFlag::Virtual));
		B3D_TEST_ASSERT(buffer != nullptr && buffer->GetPageTable() != nullptr)
		if(buffer == nullptr || buffer->GetPageTable() == nullptr)
			return;

		GpuPageMappingQueue& pageMappingQueue = device->GetPageMappingQueue();
		GpuPageTable& pageTable = *buffer->GetPageTable();
		B3D_TEST_ASSERT(pageTable.GetPageCount() == kPageCount && pageTable.GetCommittedPageCount() == 0)
		B3D_TEST_ASSERT(!pageTable.IsCommitted(GpuPageRange(0, 1)) && pageTable.IsCommitted(GpuPageRange(0, 0)))

		// Committed pages are mapped ahead of the next submission, or by a flush
		B3D_TEST_ASSERT(pageMappingQueue.TryCommit(pageTable, GpuPageRange(2, 3)))
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == 3)
		B3D_TEST_ASSERT(pageTable.IsCommitted(GpuPageRange(2, 3)) && !pageTable.IsCommitted(GpuPageRange(1, 3)) && !pageTable.IsCommitted(GpuPageRange(4, 2)))
		B3D_TEST_ASSERT(pageMappingQueue.HasQueuedMappings() && buffer->GetGpuResource()->HasQueuedPageMappingAdds())

		pageMappingQueue.Flush();
		B3D_TEST_ASSERT(!pageMappingQueue.HasQueuedMappings())

		// Committing committed pages again only gives memory to the ones without
		B3D_TEST_ASSERT(pageMappingQueue.TryCommit(pageTable, GpuPageRange(0, kPageCount)))
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == kPageCount && pageTable.IsCommitted(GpuPageRange(0, kPageCount)))
		B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount + kPageCount)

		// Decommitted memory goes back to the pool once the GPU completes the frame of the decommit, unless the pages are committed again
		// before that, which gives them their old memory back
		pageMappingQueue.Decommit(pageTable, GpuPageRange(4, 2));
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == kPageCount - 2 && !pageTable.IsCommitted(GpuPageRange(5, 1)))
		B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount + kPageCount)

		B3D_TEST_ASSERT(pageMappingQueue.TryCommit(pageTable, GpuPageRange(4, 1)))
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == kPageCount - 1)
		B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount + kPageCount)

		CompleteFrames(*device);
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == kPageCount - 1 && pageTable.IsCommitted(GpuPageRange(4, 1)))
		B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount + kPageCount - 1)

		// Memory from an allocation can't be given to pages with memory, or with a pending removal until the frame of the removal completes
		IGpuPagePool& pagePool = GetBufferPagePool(*device);
		TInlineArray<GpuPageAllocation, 4> externalAllocations;
		B3D_TEST_ASSERT(pagePool.TryAllocate(2, externalAllocations) && externalAllocations.Size() == 1)
		B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount + kPageCount + 1)

		B3D_TEST_ASSERT(!pageMappingQueue.TryCommit(pageTable, 5, externalAllocations[0]))
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == kPageCount - 1)

		pageMappingQueue.Decommit(pageTable, GpuPageRange(6, 1));
		B3D_TEST_ASSERT(!pageMappingQueue.TryCommit(pageTable, 5, externalAllocations[0]))

		CompleteFrames(*device);
		B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount + kPageCount)

		// Memory from an allocation is seen at once, isn't returned to the pool, and pool memory can't replace it until the frame of its
		// removal completes
		B3D_TEST_ASSERT(pageMappingQueue.TryCommit(pageTable, 5, externalAllocations[0]))
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == kPageCount && pageTable.IsCommitted(GpuPageRange(5, 2)))

		pageMappingQueue.Decommit(pageTable, GpuPageRange(5, 2));
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == kPageCount - 2 && !pageMappingQueue.TryCommit(pageTable, 5, externalAllocations[0]))
		{
			LoggingScope logs(*this);
			logs.ExpectError("Cannot commit pages 5 to 6, since memory from a GpuPageAllocation was decommitted from some of them in a frame the GPU hasn't finished.");
			B3D_TEST_ASSERT(!pageMappingQueue.TryCommit(pageTable, GpuPageRange(5, 1)))
			B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == kPageCount - 2)
		}

		CompleteFrames(*device);
		B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount + kPageCount)

		B3D_TEST_ASSERT(pageMappingQueue.TryCommit(pageTable, 5, externalAllocations[0]))
		pageMappingQueue.Decommit(pageTable, GpuPageRange(5, 2));
		CompleteFrames(*device);

		pagePool.Free(externalAllocations[0]);

		{
			LoggingScope logs(*this);
			logs.ExpectError("Cannot commit pages 9 to 11 of a page table with 10 pages.");
			B3D_TEST_ASSERT(!pageMappingQueue.TryCommit(pageTable, GpuPageRange(9, 2)))
			B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == kPageCount - 2)
		}

		// A destroyed buffer returns its memory once the GPU completes the work submitted before
		buffer = nullptr;
		CompleteFrames(*device);
		B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount)

		// An immediate commit maps the pages before it returns, unless mappings of the resource are queued, since a queued removal could undo it
		{
			TShared<render::GpuBuffer> immediateBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kElementCount, GpuBufferFlag::Virtual));
			GpuPageTable& immediatePageTable = *immediateBuffer->GetPageTable();
			const IGpuResource& immediateResource = *immediateBuffer->GetGpuResource();

			if(!device->GetCapabilities().VirtualMemory.SupportsImmediateMapping)
				B3D_TEST_ASSERT(!pageMappingQueue.TryCommitImmediately(immediatePageTable, GpuPageRange(0, 2)) && immediatePageTable.GetCommittedPageCount() == 0)
			else
			{
				B3D_TEST_ASSERT(pageMappingQueue.TryCommitImmediately(immediatePageTable, GpuPageRange(0, 2)))
				B3D_TEST_ASSERT(immediatePageTable.IsCommitted(GpuPageRange(0, 2)) && !immediateResource.HasQueuedPageMappingAdds())

				// Ends frames until the frame of the decommit completes, then queues its removal without handing it to the submit thread
				pageMappingQueue.Decommit(immediatePageTable, GpuPageRange(1, 1));

				const TShared<render::Renderer> renderer = render::GetRenderer();
				for(u32 frameIndex = 0; frameIndex < RenderThread::kMaximumFramesInFlight; frameIndex++)
				{
					renderer->BeginFrame();
					renderer->EndFrame();
				}

				pageMappingQueue.QueueCompletedRemovals();
				B3D_TEST_ASSERT(immediateResource.HasQueuedPageMappingRemovals())

				B3D_TEST_ASSERT(!pageMappingQueue.TryCommitImmediately(immediatePageTable, GpuPageRange(1, 2)) && immediatePageTable.GetCommittedPageCount() == 1)
				B3D_TEST_ASSERT(pageMappingQueue.TryCommit(immediatePageTable, GpuPageRange(1, 2)) && immediateResource.HasQueuedPageMappingAdds())

				pageMappingQueue.Flush();
				device->WaitUntilIdle();
				B3D_TEST_ASSERT(!immediateResource.HasQueuedPageMappingAdds() && !immediateResource.HasQueuedPageMappingRemovals())
				B3D_TEST_ASSERT(pageMappingQueue.TryCommitImmediately(immediatePageTable, GpuPageRange(3, 1)) && immediatePageTable.GetCommittedPageCount() == 4)
			}

			pageMappingQueue.Decommit(immediatePageTable, GpuPageRange(0, kPageCount));
			immediateBuffer = nullptr;
			CompleteFrames(*device);
			B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount)
		}

		// Commits and decommits of every other page, filled in by commits of whole ranges
		{
			TShared<render::GpuBuffer> scatteredBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kElementCount, GpuBufferFlag::Virtual));
			GpuPageTable& scatteredPageTable = *scatteredBuffer->GetPageTable();

			for(u32 pageIndex = 1; pageIndex < kPageCount; pageIndex += 2)
				B3D_TEST_ASSERT(pageMappingQueue.TryCommit(scatteredPageTable, GpuPageRange(pageIndex, 1)))

			B3D_TEST_ASSERT(scatteredPageTable.GetCommittedPageCount() == kPageCount / 2)
			B3D_TEST_ASSERT(scatteredPageTable.IsCommitted(GpuPageRange(3, 1)) && !scatteredPageTable.IsCommitted(GpuPageRange(3, 2)) && !scatteredPageTable.IsCommitted(GpuPageRange(0, 1)))

			B3D_TEST_ASSERT(pageMappingQueue.TryCommit(scatteredPageTable, GpuPageRange(0, kPageCount)))
			B3D_TEST_ASSERT(scatteredPageTable.IsCommitted(GpuPageRange(0, kPageCount)))
			B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount + kPageCount)

			// Re-commits of the decommitted pages give all of them their old memory back
			for(u32 pageIndex = 1; pageIndex < kPageCount - 1; pageIndex += 2)
				pageMappingQueue.Decommit(scatteredPageTable, GpuPageRange(pageIndex, 1));

			B3D_TEST_ASSERT(scatteredPageTable.GetCommittedPageCount() == kPageCount - 4 && !scatteredPageTable.IsCommitted(GpuPageRange(0, 2)))

			B3D_TEST_ASSERT(pageMappingQueue.TryCommit(scatteredPageTable, GpuPageRange(1, kPageCount - 2)))
			B3D_TEST_ASSERT(scatteredPageTable.GetCommittedPageCount() == kPageCount && scatteredPageTable.IsCommitted(GpuPageRange(0, kPageCount)))
			B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount + kPageCount)

			pageMappingQueue.Decommit(scatteredPageTable, GpuPageRange(0, kPageCount));
			B3D_TEST_ASSERT(scatteredPageTable.GetCommittedPageCount() == 0)

			CompleteFrames(*device);
			B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount)
		}
	}, "GpuVirtualMemoryTestSuite::TestPageTable", true);
}

void GpuVirtualMemoryTestSuite::TestVirtualTexture()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);

	TextureCreateInformation createInformation;
	createInformation.Name = "Virtual texture";
	createInformation.Format = PF_RGBA8;
	createInformation.Width = 1024;
	createInformation.Height = 1024;
	createInformation.MipMapCount = 10;
	createInformation.Usage = TextureUsageFlag::Default | TextureUsageFlag::Virtual;

	if(!device->GetCapabilities().HasCapability(RSC_VIRTUAL_TEXTURES))
	{
		LoggingScope logs(*this);
		logs.ExpectError("the GPU device doesn't support virtual textures.");
		B3D_TEST_ASSERT(device->CreateTexture(createInformation) == nullptr)
		return;
	}

	GetRenderThread().PostCommand([this, &device, &createInformation]()
	{
		const u32 initialAllocatedPageCount = GetAllocatedPageCount(*device);

		TShared<render::Texture> texture = device->CreateTexture(createInformation);
		B3D_TEST_ASSERT(texture != nullptr && texture->GetPageTable() != nullptr && texture->GetVirtualLayout() != nullptr)
		if(texture == nullptr || texture->GetPageTable() == nullptr || texture->GetVirtualLayout() == nullptr)
			return;

		GpuPageTable& pageTable = *texture->GetPageTable();
		const GpuVirtualTextureLayout& layout = *texture->GetVirtualLayout();
		B3D_TEST_ASSERT(layout.GetPageCount() > 0 && pageTable.GetPageCount() == layout.GetPageCount())

		// The initial sampling limit doesn't mean the coarsest level already has memory.
		B3D_TEST_ASSERT(!render::TextureUtility::TryCommitMipLevels(*texture, createInformation.MipMapCount - 1, 1))
		B3D_TEST_ASSERT(!render::TextureUtility::TryCommitMipLevels(*texture, 0, 0))
		B3D_TEST_ASSERT(!render::TextureUtility::TryCommitMipLevels(*texture, 1, createInformation.MipMapCount + 1))
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == 0)

		// Streaming in from the smallest mip level commits the pages next to the committed ones
		const GpuPageRange tailPages = layout.GetTailPages(0);
		const GpuPageRange mipChainPages = layout.GetMipChainPages(0, 1);
		B3D_TEST_ASSERT(render::TextureUtility::TryCommitMipLevels(*texture, 1, createInformation.MipMapCount))

		const u32 expectedCommittedPageCount = mipChainPages.PageCount + (layout.HasSharedTail() ? tailPages.PageCount : 0);
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == expectedCommittedPageCount)
		B3D_TEST_ASSERT(!pageTable.IsCommitted(layout.GetMipLevelPages(0, 0)))

		// Sampling starts at the coarsest mip level, and moves to finer mip levels once their pages and the pages of coarser ones have memory
		B3D_TEST_ASSERT(texture->GetResidentMipLevel() == createInformation.MipMapCount)
		texture->SetResidentMipLevel(1);
		B3D_TEST_ASSERT(texture->GetResidentMipLevel() == 1)

#if B3D_BUILD_TYPE_DEVELOPMENT
		{
			LoggingScope logs(*this);
			logs.ExpectError("Cannot make mip level 0 of the virtual texture 'Virtual texture' resident, since some pages of it or of coarser mip levels have no memory.");
			texture->SetResidentMipLevel(0);
			B3D_TEST_ASSERT(texture->GetResidentMipLevel() == 1)
		}

		// Writes to mip levels without memory are skipped
		{
			LoggingScope logs(*this);
			logs.ExpectError("Cannot access mip level 0 of array layers [0, 0] of the virtual texture 'Virtual texture', since some of its pages have no memory.");
			const TShared<PixelData> mipLevelData = PixelData::Create(createInformation.Width, createInformation.Height, 1, createInformation.Format);
			render::TextureUtility::Write(texture, *mipLevelData, 0, 0);
		}
#endif

		B3D_TEST_ASSERT(render::TextureUtility::TryCommitMipLevels(*texture, 0, 1))
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == layout.GetPageCount())
		B3D_TEST_ASSERT(texture->GetResidentMipLevel() == 1)

		texture->SetResidentMipLevel(0);
		B3D_TEST_ASSERT(texture->GetResidentMipLevel() == 0)

		texture = nullptr;
		CompleteFrames(*device);
		B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount)
	}, "GpuVirtualMemoryTestSuite::TestVirtualTexture", true);

	{
		LoggingScope logs(*this);
		logs.ExpectError("Virtual texture 'Virtual texture' must be stored on the GPU.");

		TextureCreateInformation cpuInformation = createInformation;
		cpuInformation.Usage |= TextureUsageFlag::StoreOnCPUWithGPUAccess;
		B3D_TEST_ASSERT(device->CreateTexture(cpuInformation) == nullptr)
	}
}

void GpuVirtualMemoryTestSuite::TestVirtualTextureDeviceLayouts()
{
	const TShared<GpuDevice> device = GetVirtualTextureDevice();
	if(device == nullptr)
		return;

	struct TileSizeCase
	{
		TextureType Type;
		PixelFormat Format;
		Vector3I TileSize;
		Vector3I SliceTileSize; /**< Tile shape of devices that tile 3D textures one depth slice at a time. */
	};

	// The standard sparse block shapes of single-sample 2D and 3D textures. Some devices have no block-compressed virtual 3D textures, so
	// only uncompressed 3D textures are checked. Metal tiles 3D textures one depth slice at a time, in the shape of 2D tiles.
	const TileSizeCase tileSizeCases[] =
	{
		{ TEX_TYPE_2D, PF_RGBA8, Vector3I(128, 128, 1), Vector3I(128, 128, 1) },
		{ TEX_TYPE_2D, PF_RG8, Vector3I(256, 128, 1), Vector3I(256, 128, 1) },
		{ TEX_TYPE_2D, PF_BC1, Vector3I(512, 256, 1), Vector3I(512, 256, 1) },
		{ TEX_TYPE_2D, PF_BC7, Vector3I(256, 256, 1), Vector3I(256, 256, 1) },
		{ TEX_TYPE_3D, PF_RGBA8, Vector3I(32, 32, 16), Vector3I(128, 128, 1) },
		{ TEX_TYPE_3D, PF_RG8, Vector3I(32, 32, 32), Vector3I(256, 128, 1) },
		{ TEX_TYPE_3D, PF_RGBA16F, Vector3I(32, 16, 16), Vector3I(128, 64, 1) },
	};

	// Arrays whose mip levels are smaller than a tile need SupportsMipmappedTextureArrays
	const GpuVirtualMemoryCapabilities& capabilities = device->GetCapabilities().VirtualMemory;
	const u32 arrayLayerCount = capabilities.SupportsMipmappedTextureArrays ? 2 : 1;
	GetRenderThread().PostCommand([this, &device, &tileSizeCases, &capabilities, arrayLayerCount]()
	{
		for(const TileSizeCase& tileSizeCase : tileSizeCases)
		{
			const bool is3D = tileSizeCase.Type == TEX_TYPE_3D;
			if(is3D && !capabilities.SupportsVolumeTextures)
				continue;

			TextureCreateInformation createInformation;
			createInformation.Name = "Virtual texture device layout";
			createInformation.Type = tileSizeCase.Type;
			createInformation.Format = tileSizeCase.Format;
			createInformation.Width = is3D ? 256 : 1024;
			createInformation.Height = is3D ? 256 : 1024;
			createInformation.Depth = is3D ? 64 : 1;
			createInformation.MipMapCount = is3D ? 8 : 10;
			createInformation.ArraySliceCount = is3D ? 1 : arrayLayerCount;
			createInformation.Usage = TextureUsageFlag::Default | TextureUsageFlag::Virtual;

			const TShared<render::Texture> texture = device->CreateTexture(createInformation);
			B3D_TEST_ASSERT_MSG(texture != nullptr && texture->GetPageTable() != nullptr && texture->GetVirtualLayout() != nullptr, StringUtility::Format("Cannot create a virtual {0}D texture of format {1}.",
				is3D ? 3 : 2, (u32)tileSizeCase.Format))
			if(texture == nullptr || texture->GetPageTable() == nullptr || texture->GetVirtualLayout() == nullptr)
				continue;

			const GpuVirtualTextureLayout& layout = *texture->GetVirtualLayout();
			const Vector3I& tileSize = layout.GetTileSize();
			B3D_TEST_ASSERT_MSG(tileSize == tileSizeCase.TileSize || tileSize == tileSizeCase.SliceTileSize, StringUtility::Format("Tiles of {0}D textures of format {1} are {2}x{3}x{4}.", is3D ? 3 : 2, (u32)tileSizeCase.Format, tileSize.X, tileSize.Y, tileSize.Z))
			B3D_TEST_ASSERT(layout.GetSize() == Vector3I((i32)createInformation.Width, (i32)createInformation.Height, (i32)createInformation.Depth))
			B3D_TEST_ASSERT(layout.GetMipLevelCount() == createInformation.MipMapCount + 1 && layout.GetArrayLayerCount() == createInformation.ArraySliceCount)
			B3D_TEST_ASSERT(layout.GetFirstTailMipLevel() <= layout.GetMipLevelCount() && layout.HasTail() == (layout.GetFirstTailMipLevel() < layout.GetMipLevelCount()))

			GpuVirtualTextureLayoutDescription recountedDescription;
			recountedDescription.Size = layout.GetSize();
			recountedDescription.MipLevelCount = layout.GetMipLevelCount();
			recountedDescription.ArrayLayerCount = layout.GetArrayLayerCount();
			recountedDescription.TileSize = layout.GetTileSize();
			recountedDescription.FirstTailMipLevel = layout.GetFirstTailMipLevel();
			recountedDescription.TailPageCount = layout.GetTailPageCount();
			recountedDescription.HasSharedTail = layout.HasSharedTail();

			const GpuVirtualTextureLayout recountedLayout(recountedDescription);
			B3D_TEST_ASSERT(recountedLayout.GetPageCountPerLayer() == layout.GetPageCountPerLayer() && recountedLayout.GetPageCount() == layout.GetPageCount())
		}

		// Virtual textures can be written by the GPU
		TextureCreateInformation storageInformation;
		storageInformation.Name = "Virtual texture device layout storage";
		storageInformation.Format = PF_RGBA8;
		storageInformation.Width = 256;
		storageInformation.Height = 256;
		storageInformation.Usage = TextureUsageFlag::Default | TextureUsageFlag::AllowUnorderedAccessOnTheGPU | TextureUsageFlag::Virtual;
		B3D_TEST_ASSERT(device->CreateTexture(storageInformation) != nullptr)
	}, "GpuVirtualMemoryTestSuite::TestVirtualTextureDeviceLayouts", true);

	// Only single sample 2D textures, cubemaps and 3D textures can be virtual, and 3D textures only on devices that support them
	const auto fnCreate = [&device](TextureType type, u32 sampleCount)
	{
		TextureCreateInformation createInformation;
		createInformation.Name = "Invalid virtual texture";
		createInformation.Type = type;
		createInformation.Format = PF_RGBA8;
		createInformation.Width = 256;
		createInformation.Height = type == TEX_TYPE_1D ? 1 : 256;
		createInformation.Depth = type == TEX_TYPE_3D ? 64 : 1;
		createInformation.SampleCount = sampleCount;
		createInformation.Usage = TextureUsageFlag::Default | TextureUsageFlag::Virtual;
		return device->CreateTexture(createInformation);
	};

	{
		LoggingScope logs(*this);
		logs.ExpectError("Virtual texture 'Invalid virtual texture' must be a 2D texture, a cubemap or a 3D texture.");
		B3D_TEST_ASSERT(fnCreate(TEX_TYPE_1D, 0) == nullptr)
	}

	if(!capabilities.SupportsVolumeTextures)
	{
		LoggingScope logs(*this);
		logs.ExpectError("Cannot create virtual texture 'Invalid virtual texture' as a 3D texture, the GPU device doesn't support virtual 3D textures.");
		B3D_TEST_ASSERT(fnCreate(TEX_TYPE_3D, 0) == nullptr)
	}

	{
		LoggingScope logs(*this);
		logs.ExpectError("Virtual texture 'Invalid virtual texture' cannot be multisampled.");
		B3D_TEST_ASSERT(fnCreate(TEX_TYPE_2D, 4) == nullptr)
	}
}

void GpuVirtualMemoryTestSuite::TestVirtualUploads()
{
	const TShared<GpuDevice> device = GetVirtualTextureDevice();
	if(!device || !device->GetCapabilities().HasCapability(RSC_VIRTUAL_BUFFERS))
		return;

	const Path path = FileSystem::GetTemporaryFolderPath() + ("b3d-virtual-upload-" + UUIDGenerator::GenerateRandom().ToString());

	GetRenderThread().PostCommand([this, device, path]
	{
		TextureCreateInformation information = TextureCreateInformation::Create2D(PF_RGBA8, 512, 512);
		information.Usage |= TextureUsageFlag::Virtual;
		information.MipMapCount = 9;

		const TShared<render::Texture> texture = device->CreateTexture(information);
		const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, 2 * kGpuPageSize / 4, GpuBufferFlag::Virtual));
		B3D_TEST_ASSERT(texture && texture->GetPageTable() && buffer && buffer->GetPageTable())
		if(!texture || !texture->GetPageTable() || !buffer || !buffer->GetPageTable())
			return;

		const TShared<PixelData> pixels = CreateTestPixelData(128, 128, 1, [](u32 x, u32 y, u32) { return GetTestTexel(0, 2, x, y); });
		const GpuUploadSource source(TShared<const void>(pixels, pixels->GetData()), pixels->GetSize());
		GpuAsyncUploader& uploader = device->GetAsyncUploader();

		GpuAsyncUploadBatch uncommitted;
		uncommitted.AddTextureUpload(texture, 0, 2, 1, PF_RGBA8, source);

		bool rejected = false;
		uploader.QueueBatch(std::move(uncommitted), GpuUploadPriority::Normal, [&rejected](Result result) { rejected = !result.IsSuccessful(); });
		uploader.WaitForAllBatches();
		B3D_TEST_ASSERT(rejected)

		GpuPageMappingQueue& mappings = device->GetPageMappingQueue();
		B3D_TEST_ASSERT(mappings.TryCommit(*texture->GetPageTable(), texture->GetVirtualLayout()->GetMipLevelPages(0, 2)))
		B3D_TEST_ASSERT(mappings.TryCommit(*buffer->GetPageTable(), GpuPageRange(1, 1)))

		GpuAsyncUploadBatch batch;
		batch.AddTextureUpload(texture, 0, 2, 1, PF_RGBA8, source);
		batch.AddBufferUpload(buffer, kGpuPageSize, source);

		bool uploaded = false;
		uploader.QueueBatch(std::move(batch), GpuUploadPriority::Normal, [&uploaded](Result result) { uploaded = result.IsSuccessful(); });
		uploader.WaitForAllBatches();
		B3D_TEST_ASSERT(uploaded)

		// Rewriting an already mapped mip must leave unrelated buffer mappings queued for the next submission.
		B3D_TEST_ASSERT(mappings.TryCommit(*buffer->GetPageTable(), GpuPageRange(0, 1)))
		B3D_TEST_ASSERT(mappings.HasQueuedMappings())

		GpuAsyncUploadBatch update;
		update.AddTextureUpload(texture, 0, 2, 1, PF_RGBA8, source);

		bool updated = false;
		uploader.QueueBatch(std::move(update), GpuUploadPriority::Normal, [&updated](Result result) { updated = result.IsSuccessful(); });
		uploader.WaitForAllBatches();
		B3D_TEST_ASSERT(updated && mappings.HasQueuedMappings())

		const TShared<PixelData> readback = PixelData::Create(128, 128, 1, PF_RGBA8);
		render::TextureUtility::Read(texture, *readback, 2, 0);
		B3D_TEST_ASSERT(memcmp(readback->GetData(), pixels->GetData(), pixels->GetSize()) == 0)

		memset(readback->GetData(), 0, readback->GetSize());
		render::GpuBufferUtility::Read(buffer, kGpuPageSize, readback->GetSize(), readback->GetData());
		B3D_TEST_ASSERT(memcmp(readback->GetData(), pixels->GetData(), pixels->GetSize()) == 0)

		// Loaders of files have to wait for pages committed right before the upload too. Level 3 shares its page with the smaller ones.
		const TShared<PixelData> filePixels[] =
		{
			CreateTestPixelData(256, 256, 1, [](u32 x, u32 y, u32) { return GetTestTexel(0, 1, x, y); }),
			CreateTestPixelData(64, 64, 1, [](u32 x, u32 y, u32) { return GetTestTexel(0, 3, x, y); }),
		};

		{
			const TShared<DataStream> file = FileSystem::CreateAndOpenFile(path);
			B3D_TEST_ASSERT(file != nullptr)
			if(!file)
				return;

			for(const TShared<PixelData>& level : filePixels)
				file->Write(level->GetData(), level->GetSize());
		}

		const u32 filePixelByteCount = filePixels[0]->GetSize();
		for(u32 iteration = 0; iteration < 8; iteration++)
		{
			const TShared<render::Texture> fileTexture = device->CreateTexture(information);
			const TShared<render::GpuBuffer> fileBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, 2 * kGpuPageSize / 4, GpuBufferFlag::Virtual));
			B3D_TEST_ASSERT(mappings.TryCommit(*fileTexture->GetPageTable(), fileTexture->GetVirtualLayout()->GetMipLevelPages(0, 1)))
			B3D_TEST_ASSERT(mappings.TryCommit(*fileTexture->GetPageTable(), fileTexture->GetVirtualLayout()->GetMipLevelPages(0, 3)))
			B3D_TEST_ASSERT(mappings.TryCommit(*fileBuffer->GetPageTable(), GpuPageRange(1, 1)))

			GpuAsyncUploadBatch fileBatch;
			fileBatch.AddTextureUpload(fileTexture, 0, 1, 1, PF_RGBA8, GpuUploadSource(path, 0, filePixelByteCount));
			fileBatch.AddTextureUpload(fileTexture, 0, 3, 1, PF_RGBA8, GpuUploadSource(path, filePixelByteCount, filePixels[1]->GetSize()));
			fileBatch.AddBufferUpload(fileBuffer, kGpuPageSize, GpuUploadSource(path, 0, kGpuPageSize));

			bool isLoaded = false;
			uploader.QueueBatch(std::move(fileBatch), GpuUploadPriority::Normal, [&isLoaded](Result result) { isLoaded = result.IsSuccessful(); });
			uploader.WaitForAllBatches();
			B3D_TEST_ASSERT(isLoaded)

			for(u32 levelIndex = 0; levelIndex < 2; levelIndex++)
			{
				const PixelData& expected = *filePixels[levelIndex];
				const TShared<PixelData> level = PixelData::Create(expected.GetWidth(), expected.GetHeight(), 1, PF_RGBA8);
				render::TextureUtility::Read(fileTexture, *level, levelIndex == 0 ? 1 : 3, 0);
				B3D_TEST_ASSERT(memcmp(level->GetData(), expected.GetData(), expected.GetSize()) == 0)
			}

			memset(readback->GetData(), 0, readback->GetSize());
			render::GpuBufferUtility::Read(fileBuffer, kGpuPageSize, kGpuPageSize, readback->GetData());
			B3D_TEST_ASSERT(memcmp(readback->GetData(), filePixels[0]->GetData(), kGpuPageSize) == 0)
		}
	}, "GpuVirtualMemoryTestSuite::TestVirtualUploads", true);

	if(FileSystem::Exists(path))
		B3D_TEST_ASSERT(FileSystem::Remove(path))
}

void GpuVirtualMemoryTestSuite::TestVirtualTextureContents()
{
	const TShared<GpuDevice> device = GetVirtualTextureDevice();
	if(device == nullptr)
		return;

	struct ContentsCase
	{
		const char* Name;
		TextureType Type;
		u32 Size;
		u32 Depth;
		u32 MipMapCount;
		u32 ArraySliceCount;
	};

	// The array without mip levels smaller than a tile has no tail. The depth of the 3D texture isn't a multiple of its tile depth, so its
	// last tiles along depth extend past its mip levels.
	const ContentsCase contentsCases[] =
	{
		{ "2D texture", TEX_TYPE_2D, 1024, 1, 10, 1 },
		{ "array", TEX_TYPE_2D, 512, 1, 9, 3 },
		{ "array without a tail", TEX_TYPE_2D, 256, 1, 1, 2 },
		{ "cubemap", TEX_TYPE_CUBE_MAP, 256, 1, 8, 1 },
		{ "3D texture", TEX_TYPE_3D, 128, 40, 7, 1 },
	};

	const GpuVirtualMemoryCapabilities& capabilities = device->GetCapabilities().VirtualMemory;
	GetRenderThread().PostCommand([this, &device, &contentsCases, &capabilities]()
	{
		for(const ContentsCase& contentsCase : contentsCases)
		{
			const bool isArray = contentsCase.Type == TEX_TYPE_CUBE_MAP || contentsCase.ArraySliceCount > 1;
			if(isArray && !capabilities.SupportsMipmappedTextureArrays && contentsCase.MipMapCount > 1)
				continue;

			if(contentsCase.Type == TEX_TYPE_3D && !capabilities.SupportsVolumeTextures)
				continue;

			TextureCreateInformation createInformation;
			createInformation.Name = String("Virtual texture contents ") + contentsCase.Name;
			createInformation.Type = contentsCase.Type;
			createInformation.Format = PF_RGBA8;
			createInformation.Width = contentsCase.Size;
			createInformation.Height = contentsCase.Size;
			createInformation.Depth = contentsCase.Depth;
			createInformation.MipMapCount = contentsCase.MipMapCount;
			createInformation.ArraySliceCount = contentsCase.ArraySliceCount;
			createInformation.Usage = TextureUsageFlag::Default | TextureUsageFlag::Virtual;

			TShared<render::Texture> texture = device->CreateTexture(createInformation);
			B3D_TEST_ASSERT_MSG(texture != nullptr && texture->GetPageTable() != nullptr && texture->GetVirtualLayout() != nullptr, StringUtility::Format("Cannot create the virtual {0}.", contentsCase.Name))
			if(texture == nullptr || texture->GetPageTable() == nullptr || texture->GetVirtualLayout() == nullptr)
				continue;

			GpuPageMappingQueue& pageMappingQueue = device->GetPageMappingQueue();
			GpuPageTable& pageTable = *texture->GetPageTable();
			const GpuVirtualTextureLayout& layout = *texture->GetVirtualLayout();
			B3D_TEST_ASSERT(pageMappingQueue.TryCommit(pageTable, GpuPageRange(0, layout.GetPageCount())))

			// Texels are told apart by the array layer or the depth slice, one of which is always zero
			const u32 arrayLayerCount = texture->GetProperties().GetFaceCount();
			const u32 mipLevelCount = contentsCase.MipMapCount + 1;
			for(u32 arrayLayer = 0; arrayLayer < arrayLayerCount; arrayLayer++)
			{
				for(u32 mipLevel = 0; mipLevel < mipLevelCount; mipLevel++)
				{
					const u32 mipSize = std::max(contentsCase.Size >> mipLevel, 1u);
					const u32 mipDepth = std::max(contentsCase.Depth >> mipLevel, 1u);
					const TShared<PixelData> pixelData = CreateTestPixelData(mipSize, mipSize, mipDepth, [arrayLayer, mipLevel](u32 x, u32 y, u32 z) { return GetTestTexel(arrayLayer + z, mipLevel, x, y); });
					render::TextureUtility::Write(texture, *pixelData, mipLevel, arrayLayer);
				}
			}

			// Returns true if every texel of the mip level of the array layer holds what was written to it
			const auto fnHasTestTexels = [&texture, &contentsCase](u32 arrayLayer, u32 mipLevel)
			{
				const u32 mipSize = std::max(contentsCase.Size >> mipLevel, 1u);
				const u32 mipDepth = std::max(contentsCase.Depth >> mipLevel, 1u);
				const TShared<PixelData> pixelData = PixelData::Create(mipSize, mipSize, mipDepth, PF_RGBA8);
				render::TextureUtility::Read(texture, *pixelData, mipLevel, arrayLayer);

				for(u32 z = 0; z < mipDepth; z++)
				{
					for(u32 y = 0; y < mipSize; y++)
					{
						const u32* row = reinterpret_cast<const u32*>(pixelData->GetData() + z * pixelData->GetSlicePitch() + y * pixelData->GetRowPitch());
						for(u32 x = 0; x < mipSize; x++)
						{
							if(row[x] != GetTestTexel(arrayLayer + z, mipLevel, x, y))
								return false;
						}
					}
				}

				return true;
			};

			for(u32 arrayLayer = 0; arrayLayer < arrayLayerCount; arrayLayer++)
			{
				for(u32 mipLevel = 0; mipLevel < mipLevelCount; mipLevel++)
				{
					B3D_TEST_ASSERT_MSG(fnHasTestTexels(arrayLayer, mipLevel), StringUtility::Format("Mip level {0} of array layer {1} of the virtual {2} doesn't hold what was uploaded.",
						mipLevel, arrayLayer, contentsCase.Name))
				}
			}

			// Committing pages again in the frame that decommits them gives them their old memory back
			const GpuPageRange firstMipLevelPages = layout.GetMipLevelPages(arrayLayerCount - 1, 0);
			pageMappingQueue.Decommit(pageTable, firstMipLevelPages);
			B3D_TEST_ASSERT(pageMappingQueue.TryCommit(pageTable, firstMipLevelPages))
			B3D_TEST_ASSERT_MSG(fnHasTestTexels(arrayLayerCount - 1, 0), StringUtility::Format("The virtual {0} lost mip level 0 when committed again in the frame of its decommit.",
				contentsCase.Name))

			texture = nullptr;
			CompleteFrames(*device);
		}
	}, "GpuVirtualMemoryTestSuite::TestVirtualTextureContents", true);
}

void GpuVirtualMemoryTestSuite::TestVirtualTextureResidentMipLevel()
{
	const TShared<GpuDevice> device = GetVirtualTextureDevice();
	if(device == nullptr || device->GetBindlessHeaps() == nullptr)
		return;

	// Shaders are resources, which are created outside of the render thread
	const bool supportsVolumeTextures = device->GetCapabilities().VirtualMemory.SupportsVolumeTextures;
	const TShared<GpuComputePipelineState> pipeline2D = CreateTestVirtualTextureSamplePipeline(*device);
	const TShared<GpuComputePipelineState> pipeline3D = supportsVolumeTextures ? CreateTestVirtualTexture3DSamplePipeline(*device) : nullptr;
	B3D_TEST_ASSERT(pipeline2D != nullptr && (pipeline3D != nullptr || !supportsVolumeTextures))
	if(pipeline2D == nullptr || (pipeline3D == nullptr && supportsVolumeTextures))
		return;

	struct ResidentMipLevelCase
	{
		const char* Name;
		TextureType Type;
		u32 Size;
		u32 Depth;
		u32 MipMapCount;
		TShared<GpuComputePipelineState> Pipeline; /**< Null if the device doesn't support the texture. */
	};

	// Tiles of RGBA8 are 128x128 in 2D textures and 32x32x16 in 3D textures, so mip levels 0 and 1 have their own pages, and the rest share
	// the tail
	const ResidentMipLevelCase residentMipLevelCases[] =
	{
		{ "2D", TEX_TYPE_2D, 256, 1, 8, pipeline2D },
		{ "3D", TEX_TYPE_3D, 64, 32, 6, pipeline3D },
	};

	GetRenderThread().PostCommand([this, &device, &residentMipLevelCases]()
	{
		for(const ResidentMipLevelCase& residentMipLevelCase : residentMipLevelCases)
		{
			if(residentMipLevelCase.Pipeline == nullptr)
				continue;

			TextureCreateInformation createInformation;
			createInformation.Name = StringUtility::Format("Virtual {0} texture resident mip level", residentMipLevelCase.Name);
			createInformation.Type = residentMipLevelCase.Type;
			createInformation.Format = PF_RGBA8;
			createInformation.Width = residentMipLevelCase.Size;
			createInformation.Height = residentMipLevelCase.Size;
			createInformation.Depth = residentMipLevelCase.Depth;
			createInformation.MipMapCount = residentMipLevelCase.MipMapCount;
			createInformation.Usage = TextureUsageFlag::Default | TextureUsageFlag::Virtual | TextureUsageFlag::Bindless;

			TShared<render::Texture> texture = device->CreateTexture(createInformation);
			B3D_TEST_ASSERT(texture != nullptr && texture->GetPageTable() != nullptr && texture->GetVirtualLayout() != nullptr)
			if(texture == nullptr || texture->GetPageTable() == nullptr || texture->GetVirtualLayout() == nullptr)
				continue;

			// Every texel of mip level N has the red channel (N + 1) * 10
			GpuPageMappingQueue& pageMappingQueue = device->GetPageMappingQueue();
			GpuPageTable& pageTable = *texture->GetPageTable();
			const GpuVirtualTextureLayout& layout = *texture->GetVirtualLayout();
			B3D_TEST_ASSERT(pageMappingQueue.TryCommit(pageTable, GpuPageRange(0, layout.GetPageCount())))
			for(u32 mipLevel = 0; mipLevel <= residentMipLevelCase.MipMapCount; mipLevel++)
			{
				const u32 mipSize = std::max(residentMipLevelCase.Size >> mipLevel, 1u);
				const u32 mipDepth = std::max(residentMipLevelCase.Depth >> mipLevel, 1u);
				const TShared<PixelData> pixelData = CreateTestPixelData(mipSize, mipSize, mipDepth, [mipLevel](u32, u32, u32) { return (mipLevel + 1) * 10; });
				render::TextureUtility::Write(texture, *pixelData, mipLevel, 0);
			}

			GpuBindlessHeaps& heaps = *device->GetBindlessHeaps();
			heaps.ApplyPendingChanges();

			static constexpr u32 kOutputCount = 3;
			const TShared<GpuComputePipelineState>& pipeline = residentMipLevelCase.Pipeline;
			const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
			const TShared<render::GpuBuffer> output = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kOutputCount, GpuBufferFlag::GpuWrite));
			const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(kOutputCount * sizeof(u32)));
			const TShared<GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);

			const TShared<render::GpuParameterSet> parameterSet = context->GetParameterSetPool().Create(pipeline->GetParameterLayout()->GetSet(0), 0);
			parameterSet->SetStorageBuffer("Output", output);
			parameterSet->SetSampledTexture("InputTexture", texture);

			const GpuAccessState computeWrite(GpuStageFlag::ComputeShaderNonUniform, GpuAccessFlag::Write);
			const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);
			const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
			const GpuAccessState hostRead(GpuStageFlag::Host, GpuAccessFlag::Read);

			// Samples the texture through the parameter set and the bindless slot, and checks the red channels read at level of detail 0
			// through both, and at explicitLod through the parameter set
			const auto fnCheckSamples = [&](const char* name, float explicitLod, u32 expectedSetValue, u32 expectedExplicitValue, u32 expectedBindlessValue)
			{
				const struct
				{
					u32 TextureIndex;
					float ExplicitLod;
				} pushConstants = { texture->GetBindlessIndex(), explicitLod };

				const TShared<GpuCommandBuffer> commands = pool->Create(GpuCommandBufferCreateInformation::Create("Virtual texture sampling"));
				commands->IssueBarriers(GpuBufferBarrier(output, GpuAccessState(), computeWrite));
				commands->SetGpuComputePipelineState(pipeline);
				commands->SetGpuParameterSet(parameterSet);
				commands->SetPushConstants(0, sizeof(pushConstants), &pushConstants);
				commands->DispatchCompute(1);

				const GpuBufferBarrier copyBarriers[] = { GpuBufferBarrier(output, computeWrite, transferRead), GpuBufferBarrier(readback, GpuAccessState(), transferWrite) };
				commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(copyBarriers, 2)));
				commands->CopyBufferToBuffer(output, readback, 0, 0, kOutputCount * sizeof(u32));
				commands->IssueBarriers(GpuBufferBarrier(readback, transferWrite, hostRead));
				context->SubmitCommandBuffer(commands);
				device->WaitUntilIdle();

				const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
				B3D_TEST_ASSERT(mapping.IsValid())
				if(!mapping.IsValid())
					return;

				const u32* actual = static_cast<const u32*>(mapping.GetMappedMemory());
				const u32 expected[kOutputCount] = { expectedSetValue, expectedExplicitValue, expectedBindlessValue };
				const char* outputNames[kOutputCount] = { "parameter set", "parameter set at an explicit level of detail", "bindless slot" };
				for(u32 outputIndex = 0; outputIndex < kOutputCount; outputIndex++)
				{
					B3D_TEST_ASSERT_MSG(actual[outputIndex] == expected[outputIndex], StringUtility::Format("{0} texture, {1}: sampled {2} through the {3}, expected {4}.",
						residentMipLevelCase.Name, name, actual[outputIndex], outputNames[outputIndex], expected[outputIndex]))
				}
			};

			// The texture starts out sampling only its coarsest mip level
			const u32 coarsestMipLevelValue = (residentMipLevelCase.MipMapCount + 1) * 10;
			fnCheckSamples("initial", 0.0f, coarsestMipLevelValue, coarsestMipLevelValue, coarsestMipLevelValue);

			// The parameter set sees a new level at its next bind, the bindless slot once the frame ends. Explicit levels of detail are clamped too.
			const u32 textureChangeStamp = texture->GetChangeStamp();
			texture->SetResidentMipLevel(2);
			B3D_TEST_ASSERT(texture->GetChangeStamp() != textureChangeStamp)
			fnCheckSamples("level 2", 1.0f, 30, 30, coarsestMipLevelValue);
			heaps.ApplyPendingChanges();
			fnCheckSamples("level 2 after the frame", 4.0f, 30, 50, 30);

			// The parameter set also reaches a buffer through its new native buffer once the buffer recreates it, without a Set* call. A set
			// that kept the old native buffer would write the results there, and the new one would read back as something else.
			const u32 outputChangeStamp = output->GetChangeStamp();
			B3D_TEST_ASSERT(device->GetTransferQueue().TryRecreateNativeResource(*output))
			B3D_TEST_ASSERT(output->GetChangeStamp() != outputChangeStamp)
			fnCheckSamples("level 2 after the output buffer was recreated", 4.0f, 30, 50, 30);

			// The clamp counts from the texture's first mip level, not from the view's
			parameterSet->SetSampledTexture("InputTexture", texture, TextureSurface(1, 0));
			fnCheckSamples("view from mip level 1", 0.0f, 30, 30, 30);

			// A view whose mip levels are all finer than the resident mip level samples its last mip level, and development builds log an error
			{
#if B3D_BUILD_TYPE_DEVELOPMENT
				LoggingScope logs(*this);
				logs.ExpectError(StringUtility::Format("A view of mip levels [0, 1] of the virtual texture '{0}' samples mip levels without memory, since its resident mip level is 2.", createInformation.Name));
#endif
				parameterSet->SetSampledTexture("InputTexture", texture, TextureSurface(0, 2));
				fnCheckSamples("view of mip levels finer than the resident one", 4.0f, 20, 20, 30);
			}

			parameterSet->SetSampledTexture("InputTexture", texture);

			texture->SetResidentMipLevel(0);
			heaps.ApplyPendingChanges();
			fnCheckSamples("level 0", 0.0f, 10, 10, 10);

			const auto fnRewriteMipLevel1 = [&](u32 value)
			{
				const u32 mipDepth = std::max(residentMipLevelCase.Depth >> 1, 1u);
				const TShared<PixelData> pixelData = CreateTestPixelData(residentMipLevelCase.Size >> 1, residentMipLevelCase.Size >> 1, mipDepth, [value](u32, u32, u32) { return value; });
				render::TextureUtility::Write(texture, *pixelData, 1, 0);
				device->GetTransferQueue().SubmitAllQueuedTransfers();
				device->WaitUntilIdle();
			};

			// Work of the frame that stops sampling a mip level may still read it, so a write to it waits for that work, and logs a warning
			texture->SetResidentMipLevel(2);
			{
				LoggingScope logs(*this);
#if B3D_BUILD_TYPE_DEVELOPMENT
				logs.ExpectWarning(StringUtility::Format("Overwriting the bindless texture '{0}'.", createInformation.Name));
#endif
				fnRewriteMipLevel1(70);
			}

			// Nothing reads the mip level from the next frame on, so rewriting it before it's sampled again doesn't log one
			CompleteFrames(*device);
			fnRewriteMipLevel1(20);
			texture->SetResidentMipLevel(0);
			heaps.ApplyPendingChanges();
			fnCheckSamples("rewritten level 1", 1.0f, 10, 20, 10);

			// Work of the frame that decommits a mip level may still sample it, so lowering the level and decommitting in one frame is safe
			texture->SetResidentMipLevel(1);
			pageMappingQueue.Decommit(pageTable, layout.GetMipLevelPages(0, 0));
			fnCheckSamples("level 1 after the decommit", 0.0f, 20, 20, 10);
			heaps.ApplyPendingChanges();

			texture = nullptr;
			CompleteFrames(*device);
		}
	}, "GpuVirtualMemoryTestSuite::TestVirtualTextureResidentMipLevel", true);
}

void GpuVirtualMemoryTestSuite::TestVirtualTextureStorageWrites()
{
	const TShared<GpuDevice> device = GetVirtualTextureDevice();
	if(device == nullptr)
		return;

	const TShared<GpuComputePipelineState> pipeline = CreateTestDispatchPipeline(*device);
	B3D_TEST_ASSERT(pipeline != nullptr)
	if(pipeline == nullptr)
		return;

	GetRenderThread().PostCommand([this, &device, &pipeline]()
	{
		// The dispatch writes the first 16x16 texels, in the first of four tiles
		static constexpr u32 kSize = 256;
		static constexpr u32 kDispatchSize = 16;

		TextureCreateInformation createInformation;
		createInformation.Name = "Virtual texture storage writes";
		createInformation.Format = PF_R32U;
		createInformation.Width = kSize;
		createInformation.Height = kSize;
		createInformation.Usage = TextureUsageFlag::Default | TextureUsageFlag::Virtual | TextureUsageFlag::AllowUnorderedAccessOnTheGPU;

		TShared<render::Texture> texture = device->CreateTexture(createInformation);
		B3D_TEST_ASSERT(texture != nullptr && texture->GetPageTable() != nullptr)
		if(texture == nullptr || texture->GetPageTable() == nullptr)
			return;

		GpuPageMappingQueue& pageMappingQueue = device->GetPageMappingQueue();
		GpuPageTable& pageTable = *texture->GetPageTable();
		B3D_TEST_ASSERT(pageMappingQueue.TryCommit(pageTable, GpuPageRange(0, pageTable.GetPageCount())))

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<render::GpuBuffer> outputBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kDispatchSize * kDispatchSize, GpuBufferFlag::GpuWrite));
		const TShared<GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);

		const TShared<render::GpuParameterSet> parameterSet = context->GetParameterSetPool().Create(pipeline->GetParameterLayout()->GetSet(0), 0);
		parameterSet->SetStorageBuffer("OutputBuffer", outputBuffer);
		parameterSet->SetStorageTexture("OutputTexture", texture, TextureSurface(0, 1));

		const GpuAccessState computeWrite(GpuStageFlag::ComputeShaderNonUniform, GpuAccessFlag::Write);
		const GpuAccessState textureComputeWrite(GpuStageFlag::ComputeShaderNonUniform, GpuAccessFlag::Write, GpuImageLayout::General);

		const TShared<GpuCommandBuffer> commands = pool->Create(GpuCommandBufferCreateInformation::Create("Virtual texture storage writes"));
		commands->IssueBarriers(GpuBufferBarrier(outputBuffer, GpuAccessState(), computeWrite));
		commands->IssueBarriers(GpuTextureBarrier(texture, GpuBarrierTestUtility::GetDiscardedRestingState(*texture), textureComputeWrite));
		commands->SetGpuComputePipelineState(pipeline);
		commands->SetGpuParameterSet(parameterSet);
		commands->DispatchCompute(1);
		commands->IssueBarriers(GpuTextureBarrier(texture, textureComputeWrite, GpuBackendUtility::GetRestingState(*texture, GQT_GRAPHICS)));
		context->SubmitCommandBuffer(commands);

		const TShared<PixelData> pixelData = PixelData::Create(kSize, kSize, 1, PF_R32U);
		render::TextureUtility::Read(texture, *pixelData, 0, 0);

		bool hasDispatchValues = true;
		for(u32 y = 0; y < kDispatchSize; y++)
		{
			const u32* row = reinterpret_cast<const u32*>(pixelData->GetData() + y * pixelData->GetRowPitch());
			for(u32 x = 0; x < kDispatchSize; x++)
				hasDispatchValues &= row[x] == (0x5A000000u | (y * kDispatchSize + x));
		}

		B3D_TEST_ASSERT_MSG(hasDispatchValues, "The virtual texture doesn't hold what the compute program wrote through its storage view.")

		texture = nullptr;
		CompleteFrames(*device);
	}, "GpuVirtualMemoryTestSuite::TestVirtualTextureStorageWrites", true);
}

void GpuVirtualMemoryTestSuite::TestVirtualBufferContents()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	if(!device->GetCapabilities().HasCapability(RSC_VIRTUAL_BUFFERS))
		return;

	GetRenderThread().PostCommand([this, &device]()
	{
		static constexpr u32 kPageCount = 16;
		static constexpr u32 kElementCountPerPage = kGpuPageSize / sizeof(u32);

		TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kPageCount * kElementCountPerPage, GpuBufferFlag::Virtual));
		B3D_TEST_ASSERT(buffer != nullptr && buffer->GetPageTable() != nullptr)
		if(buffer == nullptr || buffer->GetPageTable() == nullptr)
			return;

		GpuPageMappingQueue& pageMappingQueue = device->GetPageMappingQueue();
		GpuPageTable& pageTable = *buffer->GetPageTable();

		// Writes each element of pageCount pages from firstPageIndex on with its index
		const auto fnWriteElementIndices = [&buffer](u32 firstPageIndex, u32 pageCount)
		{
			const u32 firstElementIndex = firstPageIndex * kElementCountPerPage;
			TArray<u32> values(pageCount * kElementCountPerPage);
			for(u32 valueIndex = 0; valueIndex < (u32)values.Size(); valueIndex++)
				values[valueIndex] = firstElementIndex + valueIndex;

			render::GpuBufferUtility::Write(buffer, firstElementIndex * sizeof(u32), (u32)values.Size() * sizeof(u32), values.Data());
		};

		// Returns true if every element of the first pageCount pages holds its index
		const auto fnHasElementIndices = [&buffer](u32 pageCount)
		{
			TArray<u32> values(pageCount * kElementCountPerPage);
			render::GpuBufferUtility::Read(buffer, 0, (u32)values.Size() * sizeof(u32), values.Data());
			for(u32 valueIndex = 0; valueIndex < (u32)values.Size(); valueIndex++)
			{
				if(values[valueIndex] != valueIndex)
					return false;
			}

			return true;
		};

		// Mapped immediately where the device supports it, so the write goes to the pages directly
		const GpuPageRange firstPages(0, 2);
		B3D_TEST_ASSERT(pageMappingQueue.TryCommitImmediately(pageTable, firstPages) || pageMappingQueue.TryCommit(pageTable, firstPages))
		fnWriteElementIndices(0, 2);
		B3D_TEST_ASSERT(fnHasElementIndices(2))

		// With the mappings queued, the write goes through staging and runs after them
		B3D_TEST_ASSERT(pageMappingQueue.TryCommit(pageTable, GpuPageRange(2, 3)))
		fnWriteElementIndices(2, 3);
		B3D_TEST_ASSERT(fnHasElementIndices(5))

		// Decommitting pages, and committing them again later, keeps the contents of the pages that stay committed
		pageMappingQueue.Decommit(pageTable, GpuPageRange(1, 4));
		B3D_TEST_ASSERT(fnHasElementIndices(1))

		CompleteFrames(*device);
		B3D_TEST_ASSERT(pageMappingQueue.TryCommit(pageTable, GpuPageRange(1, kPageCount - 1)))
		fnWriteElementIndices(1, kPageCount - 1);
		B3D_TEST_ASSERT(fnHasElementIndices(kPageCount))

		pageMappingQueue.Decommit(pageTable, GpuPageRange(0, kPageCount));
		buffer = nullptr;
		CompleteFrames(*device);
	}, "GpuVirtualMemoryTestSuite::TestVirtualBufferContents", true);
}
