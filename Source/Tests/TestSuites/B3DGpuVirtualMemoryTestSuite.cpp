//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DGpuVirtualMemoryTestSuite.h"
#include "Utility/B3DGpuBarrierTestUtility.h"
#include "Utility/B3DUnitTestGpuPipelines.h"
#include "CoreObject/B3DRenderThread.h"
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
	B3D_ADD_TEST(GpuVirtualMemoryTestSuite::TestVirtualTextureResidentMipLevel)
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
		return *device.GetPagePool(device.GetMemoryRequirements(createInformation).MemoryType);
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

	/** Returns the device the virtual texture tests run on, or null if there is none, it doesn't support virtual textures or it is the Null device. */
	TShared<GpuDevice> GetVirtualTextureDevice()
	{
		GpuBackend& backend = GpuBackend::Instance();
		if(backend.GetDeviceCount() == 0)
			return nullptr;

		const TShared<GpuDevice> device = backend.GetDevice(0);
		const GpuDeviceCapabilities& capabilities = device->GetCapabilities();
		if(!capabilities.HasCapability(RSC_VIRTUAL_TEXTURES) || capabilities.BackendName == "Null")
			return nullptr;

		return device;
	}

	/** Returns the RGBA8 texel the contents tests write at (@p x, @p y) of a mip level and array layer. */
	u32 GetTestTexel(u32 arrayLayer, u32 mipLevel, u32 x, u32 y)
	{
		return 0xA0000000u | (arrayLayer << 20) | (mipLevel << 16) | ((y & 0xFF) << 8) | (x & 0xFF);
	}

	/** Returns RGBA8 pixel data of a mip level with @p width by @p height texels, each with the value @p fnGetTexel returns for its coordinates. */
	template<class GetTexelFunction>
	TShared<PixelData> CreateTestPixelData(u32 width, u32 height, GetTexelFunction fnGetTexel)
	{
		const TShared<PixelData> pixelData = PixelData::Create(width, height, 1, PF_RGBA8);
		for(u32 y = 0; y < height; y++)
		{
			u32* row = reinterpret_cast<u32*>(pixelData->GetData() + y * pixelData->GetRowPitch());
			for(u32 x = 0; x < width; x++)
				row[x] = fnGetTexel(x, y);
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

		TArray<GpuPageAllocation> allocations;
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

		TArray<GpuPageAllocation> allocations;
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

		TArray<GpuPageAllocation> allocations;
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
	GpuVirtualTextureLayout layout;
	layout.Size = Vector3I(1024, 1024, 1);
	layout.MipLevelCount = 11;
	layout.TileSize = Vector3I(128, 128, 1);
	layout.FirstTailMipLevel = 4;
	layout.TailPageCount = 1;
	layout.UpdatePageCounts(2);

	B3D_TEST_ASSERT(layout.GetTileCount(0) == Vector3I(8, 8, 1) && layout.GetTileCount(3) == Vector3I(1, 1, 1))
	B3D_TEST_ASSERT(layout.PageCountPerLayer == 86 && layout.PageCount == 172)

	// Per layer: the tail, then the mip levels from the smallest
	const auto fnIsRange = [](const GpuPageRange& range, u32 firstPageIndex, u32 pageCount)
	{
		return range.FirstPageIndex == firstPageIndex && range.PageCount == pageCount;
	};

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

	// A shared tail comes before all layers, and is not part of their mip chains
	layout.HasSharedTail = true;
	layout.UpdatePageCounts(2);
	B3D_TEST_ASSERT(layout.PageCountPerLayer == 85 && layout.PageCount == 171)
	B3D_TEST_ASSERT(fnIsRange(layout.GetMipLevelPages(1, 5), 0, 1))
	B3D_TEST_ASSERT(fnIsRange(layout.GetMipLevelPages(1, 3), 86, 1))
	B3D_TEST_ASSERT(fnIsRange(layout.GetMipChainPages(1, 0), 86, 85))

	// Volume tiles split the pages over depth too
	GpuVirtualTextureLayout volumeLayout;
	volumeLayout.Size = Vector3I(64, 64, 64);
	volumeLayout.MipLevelCount = 7;
	volumeLayout.TileSize = Vector3I(32, 32, 16);
	volumeLayout.FirstTailMipLevel = 2;
	volumeLayout.TailPageCount = 1;
	volumeLayout.UpdatePageCounts(1);
	B3D_TEST_ASSERT(volumeLayout.GetTileCount(0) == Vector3I(2, 2, 4) && volumeLayout.GetTileCount(1) == Vector3I(1, 1, 2))
	B3D_TEST_ASSERT(volumeLayout.PageCount == 1 + 2 + 16)
	B3D_TEST_ASSERT(volumeLayout.GetPageIndex(0, 0, Vector3I(1, 0, 3)) == 3 + (3 * 2 + 0) * 2 + 1)

	// The Null device uses the standard tile shapes, and packs the mip levels smaller than a tile in the tail
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	if(device->GetCapabilities().BackendName != "Null" || !device->GetCapabilities().HasCapability(RSC_VIRTUAL_TEXTURES))
		return;

	struct TileSizeCase
	{
		PixelFormat Format;
		TextureType Type;
		Vector3I TileSize;
	};

	const TileSizeCase tileSizeCases[] =
	{
		{ PF_R8, TEX_TYPE_2D, Vector3I(256, 256, 1) },
		{ PF_RG8, TEX_TYPE_2D, Vector3I(256, 128, 1) },
		{ PF_RGBA8, TEX_TYPE_2D, Vector3I(128, 128, 1) },
		{ PF_RGBA16F, TEX_TYPE_2D, Vector3I(128, 64, 1) },
		{ PF_RGBA32F, TEX_TYPE_2D, Vector3I(64, 64, 1) },
		{ PF_BC1, TEX_TYPE_2D, Vector3I(512, 256, 1) },
		{ PF_BC7, TEX_TYPE_2D, Vector3I(256, 256, 1) },
		{ PF_R8, TEX_TYPE_3D, Vector3I(64, 32, 32) },
		{ PF_RGBA8, TEX_TYPE_3D, Vector3I(32, 32, 16) },
		{ PF_RGBA32F, TEX_TYPE_3D, Vector3I(16, 16, 16) },
	};

	for(const TileSizeCase& tileSizeCase : tileSizeCases)
	{
		TextureCreateInformation createInformation;
		createInformation.Type = tileSizeCase.Type;
		createInformation.Format = tileSizeCase.Format;
		createInformation.Width = 256;
		createInformation.Height = 256;
		createInformation.Depth = tileSizeCase.Type == TEX_TYPE_3D ? 64 : 1;

		GpuVirtualTextureLayout deviceLayout;
		B3D_TEST_ASSERT(device->TryGetVirtualTextureLayout(createInformation, deviceLayout))
		B3D_TEST_ASSERT(deviceLayout.TileSize == tileSizeCase.TileSize)
	}

	// 1024x1024 of 4 byte texels as above: the 64x64 mip level and smaller ones, 21844 bytes, share one tail page
	TextureCreateInformation createInformation;
	createInformation.Format = PF_RGBA8;
	createInformation.Width = 1024;
	createInformation.Height = 1024;
	createInformation.MipMapCount = 10;
	createInformation.ArraySliceCount = 2;

	GpuVirtualTextureLayout deviceLayout;
	B3D_TEST_ASSERT(device->TryGetVirtualTextureLayout(createInformation, deviceLayout))
	B3D_TEST_ASSERT(deviceLayout.FirstTailMipLevel == 4 && deviceLayout.TailPageCount == 1 && !deviceLayout.HasSharedTail)
	B3D_TEST_ASSERT(deviceLayout.PageCountPerLayer == 86 && deviceLayout.PageCount == 172)

	// Without mip levels smaller than a tile, there is no tail
	createInformation.MipMapCount = 2;
	B3D_TEST_ASSERT(device->TryGetVirtualTextureLayout(createInformation, deviceLayout))
	B3D_TEST_ASSERT(deviceLayout.FirstTailMipLevel == 3 && deviceLayout.TailPageCount == 0)
	B3D_TEST_ASSERT(deviceLayout.PageCountPerLayer == 64 + 16 + 4)

	// Multisampled textures have no layout
	createInformation.MipMapCount = 0;
	createInformation.SampleCount = 4;
	B3D_TEST_ASSERT(!device->TryGetVirtualTextureLayout(createInformation, deviceLayout))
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

		GpuPageTable& pageTable = *buffer->GetPageTable();
		B3D_TEST_ASSERT(pageTable.GetPageCount() == kPageCount && pageTable.GetCommittedPageCount() == 0)
		B3D_TEST_ASSERT(!pageTable.IsCommitted(GpuPageRange(0, 1)) && pageTable.IsCommitted(GpuPageRange(0, 0)))

		// Committed pages are mapped ahead of the next submission, or by a flush
		B3D_TEST_ASSERT(pageTable.TryCommit(GpuPageRange(2, 3)))
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == 3)
		B3D_TEST_ASSERT(pageTable.IsCommitted(GpuPageRange(2, 3)) && !pageTable.IsCommitted(GpuPageRange(1, 3)) && !pageTable.IsCommitted(GpuPageRange(4, 2)))
		B3D_TEST_ASSERT(device->GetPageMappingQueue().HasQueuedMappings() && buffer->GetGpuResource()->HasQueuedPageMappingAdds())

		device->FlushPageMappings();
		B3D_TEST_ASSERT(!device->GetPageMappingQueue().HasQueuedMappings())

		// Committing committed pages again only gives memory to the ones without
		B3D_TEST_ASSERT(pageTable.TryCommit(GpuPageRange(0, kPageCount)))
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == kPageCount && pageTable.IsCommitted(GpuPageRange(0, kPageCount)))
		B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount + kPageCount)

		// Decommitted memory goes back to the pool once the GPU completes the frame of the decommit, unless the pages are committed again
		// before that, which gives them their old memory back
		pageTable.Decommit(GpuPageRange(4, 2));
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == kPageCount - 2 && !pageTable.IsCommitted(GpuPageRange(5, 1)))
		B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount + kPageCount)

		B3D_TEST_ASSERT(pageTable.TryCommit(GpuPageRange(4, 1)))
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == kPageCount - 1)
		B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount + kPageCount)

		CompleteFrames(*device);
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == kPageCount - 1 && pageTable.IsCommitted(GpuPageRange(4, 1)))
		B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount + kPageCount - 1)

		// Memory from an allocation can't be given to pages with memory, or with a pending removal until the frame of the removal completes
		IGpuPagePool& pagePool = GetBufferPagePool(*device);
		TArray<GpuPageAllocation> externalAllocations;
		B3D_TEST_ASSERT(pagePool.TryAllocate(2, externalAllocations) && externalAllocations.Size() == 1)
		B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount + kPageCount + 1)

		B3D_TEST_ASSERT(!pageTable.TryCommit(5, externalAllocations[0]))
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == kPageCount - 1)

		pageTable.Decommit(GpuPageRange(6, 1));
		B3D_TEST_ASSERT(!pageTable.TryCommit(5, externalAllocations[0]))

		CompleteFrames(*device);
		B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount + kPageCount)

		// Memory from an allocation is seen at once, isn't returned to the pool, and pool memory can't replace it until the frame of its
		// removal completes
		B3D_TEST_ASSERT(pageTable.TryCommit(5, externalAllocations[0]))
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == kPageCount && pageTable.IsCommitted(GpuPageRange(5, 2)))

		pageTable.Decommit(GpuPageRange(5, 2));
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == kPageCount - 2 && !pageTable.TryCommit(5, externalAllocations[0]))
		{
			LoggingScope logs(*this);
			logs.ExpectError("Cannot commit pages 5 to 6, since memory from a GpuPageAllocation was decommitted from some of them in a frame the GPU hasn't finished.");
			B3D_TEST_ASSERT(!pageTable.TryCommit(GpuPageRange(5, 1)))
			B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == kPageCount - 2)
		}

		CompleteFrames(*device);
		B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount + kPageCount)

		B3D_TEST_ASSERT(pageTable.TryCommit(5, externalAllocations[0]))
		pageTable.Decommit(GpuPageRange(5, 2));
		CompleteFrames(*device);

		pagePool.Free(externalAllocations[0]);

		{
			LoggingScope logs(*this);
			logs.ExpectError("Cannot commit pages 9 to 11 of a page table with 10 pages.");
			B3D_TEST_ASSERT(!pageTable.TryCommit(GpuPageRange(9, 2)))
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
				B3D_TEST_ASSERT(!immediatePageTable.TryCommitImmediately(GpuPageRange(0, 2)) && immediatePageTable.GetCommittedPageCount() == 0)
			else
			{
				B3D_TEST_ASSERT(immediatePageTable.TryCommitImmediately(GpuPageRange(0, 2)))
				B3D_TEST_ASSERT(immediatePageTable.IsCommitted(GpuPageRange(0, 2)) && !immediateResource.HasQueuedPageMappingAdds())

				// Ends frames until the frame of the decommit completes, then queues its removal without handing it to the submit thread
				immediatePageTable.Decommit(GpuPageRange(1, 1));

				const TShared<render::Renderer> renderer = render::GetRenderer();
				for(u32 frameIndex = 0; frameIndex < RenderThread::kMaximumFramesInFlight; frameIndex++)
				{
					renderer->BeginFrame();
					renderer->EndFrame();
				}

				device->GetPageMappingQueue().QueueCompletedRemovals();
				B3D_TEST_ASSERT(immediateResource.HasQueuedPageMappingRemovals())

				B3D_TEST_ASSERT(!immediatePageTable.TryCommitImmediately(GpuPageRange(1, 2)) && immediatePageTable.GetCommittedPageCount() == 1)
				B3D_TEST_ASSERT(immediatePageTable.TryCommit(GpuPageRange(1, 2)) && immediateResource.HasQueuedPageMappingAdds())

				device->FlushPageMappings();
				device->WaitUntilIdle();
				B3D_TEST_ASSERT(!immediateResource.HasQueuedPageMappingAdds() && !immediateResource.HasQueuedPageMappingRemovals())
				B3D_TEST_ASSERT(immediatePageTable.TryCommitImmediately(GpuPageRange(3, 1)) && immediatePageTable.GetCommittedPageCount() == 4)
			}

			immediatePageTable.Decommit(GpuPageRange(0, kPageCount));
			immediateBuffer = nullptr;
			CompleteFrames(*device);
			B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount)
		}

		// Commits and decommits of every other page, filled in by commits of whole ranges
		{
			TShared<render::GpuBuffer> scatteredBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kElementCount, GpuBufferFlag::Virtual));
			GpuPageTable& scatteredPageTable = *scatteredBuffer->GetPageTable();

			for(u32 pageIndex = 1; pageIndex < kPageCount; pageIndex += 2)
				B3D_TEST_ASSERT(scatteredPageTable.TryCommit(GpuPageRange(pageIndex, 1)))

			B3D_TEST_ASSERT(scatteredPageTable.GetCommittedPageCount() == kPageCount / 2)
			B3D_TEST_ASSERT(scatteredPageTable.IsCommitted(GpuPageRange(3, 1)) && !scatteredPageTable.IsCommitted(GpuPageRange(3, 2)) && !scatteredPageTable.IsCommitted(GpuPageRange(0, 1)))

			B3D_TEST_ASSERT(scatteredPageTable.TryCommit(GpuPageRange(0, kPageCount)))
			B3D_TEST_ASSERT(scatteredPageTable.IsCommitted(GpuPageRange(0, kPageCount)))
			B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount + kPageCount)

			// Re-commits of the decommitted pages give all of them their old memory back
			for(u32 pageIndex = 1; pageIndex < kPageCount - 1; pageIndex += 2)
				scatteredPageTable.Decommit(GpuPageRange(pageIndex, 1));

			B3D_TEST_ASSERT(scatteredPageTable.GetCommittedPageCount() == kPageCount - 4 && !scatteredPageTable.IsCommitted(GpuPageRange(0, 2)))

			B3D_TEST_ASSERT(scatteredPageTable.TryCommit(GpuPageRange(1, kPageCount - 2)))
			B3D_TEST_ASSERT(scatteredPageTable.GetCommittedPageCount() == kPageCount && scatteredPageTable.IsCommitted(GpuPageRange(0, kPageCount)))
			B3D_TEST_ASSERT(GetAllocatedPageCount(*device) == initialAllocatedPageCount + kPageCount)

			scatteredPageTable.Decommit(GpuPageRange(0, kPageCount));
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
		B3D_TEST_ASSERT(texture != nullptr && texture->GetPageTable() != nullptr)
		if(texture == nullptr || texture->GetPageTable() == nullptr)
			return;

		GpuPageTable& pageTable = *texture->GetPageTable();
		const GpuVirtualTextureLayout& layout = pageTable.GetTextureLayout();
		B3D_TEST_ASSERT(layout.PageCount > 0 && pageTable.GetPageCount() == layout.PageCount)

		// Streaming in from the smallest mip level commits the pages next to the committed ones
		const GpuPageRange tailPages = layout.GetMipChainPages(0, layout.FirstTailMipLevel);
		const GpuPageRange mipChainPages = layout.GetMipChainPages(0, 1);
		B3D_TEST_ASSERT(pageTable.TryCommit(tailPages) && pageTable.TryCommit(mipChainPages))
		B3D_TEST_ASSERT(pageTable.GetCommittedPageCount() == mipChainPages.PageCount)
		B3D_TEST_ASSERT(!pageTable.IsCommitted(layout.GetMipLevelPages(0, 0)))

		// Sampling starts at the coarsest mip level, and moves to finer mip levels once their pages and the pages of coarser ones have memory
		B3D_TEST_ASSERT(texture->GetResidentMipLevel() == createInformation.MipMapCount)
		texture->SetResidentMipLevel(1);
		B3D_TEST_ASSERT(texture->GetResidentMipLevel() == 1)

		const TextureSurface completeSurface = texture->GetProperties().ResolveSurface(TextureSurface::kComplete, false);
		B3D_TEST_ASSERT(texture->ClampToResidentMipLevel(completeSurface) == 1)
		B3D_TEST_ASSERT(texture->ClampToResidentMipLevel(TextureSurface(2, 3)) == 2)

#if B3D_BUILD_TYPE_DEVELOPMENT
		{
			LoggingScope logs(*this);
			logs.ExpectError("Cannot make mip level 0 of the virtual texture 'Virtual texture' resident, since some pages of it or of coarser mip levels have no memory.");
			texture->SetResidentMipLevel(0);
			B3D_TEST_ASSERT(texture->GetResidentMipLevel() == 1)
		}

		{
			LoggingScope logs(*this);
			logs.ExpectError("A view of mip levels [0, 0] of the virtual texture 'Virtual texture' samples mip levels without memory, since its resident mip level is 1.");
			B3D_TEST_ASSERT(texture->ClampToResidentMipLevel(TextureSurface(0, 1)) == 0)
		}

		// Writes to mip levels without memory are skipped
		{
			LoggingScope logs(*this);
			logs.ExpectError("Cannot access mip level 0 of array layers [0, 0] of the virtual texture 'Virtual texture', since some of its pages have no memory.");
			const TShared<PixelData> mipLevelData = PixelData::Create(createInformation.Width, createInformation.Height, 1, createInformation.Format);
			render::TextureUtility::Write(texture, *mipLevelData, 0, 0);
		}
#endif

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
		PixelFormat Format;
		Vector3I TileSize;
	};

	// The standard sparse block shapes of single-sample 2D textures
	const TileSizeCase tileSizeCases[] =
	{
		{ PF_RGBA8, Vector3I(128, 128, 1) },
		{ PF_RG8, Vector3I(256, 128, 1) },
		{ PF_BC1, Vector3I(512, 256, 1) },
		{ PF_BC7, Vector3I(256, 256, 1) },
	};

	for(const TileSizeCase& tileSizeCase : tileSizeCases)
	{
		TextureCreateInformation createInformation;
		createInformation.Format = tileSizeCase.Format;
		createInformation.Width = 1024;
		createInformation.Height = 1024;
		createInformation.MipMapCount = 10;
		createInformation.ArraySliceCount = 2;

		GpuVirtualTextureLayout layout;
		B3D_TEST_ASSERT_MSG(device->TryGetVirtualTextureLayout(createInformation, layout), StringUtility::Format("No layout for format {0}.", (u32)tileSizeCase.Format))
		B3D_TEST_ASSERT_MSG(layout.TileSize == tileSizeCase.TileSize, StringUtility::Format("Tiles of format {0} are {1}x{2}.", (u32)tileSizeCase.Format, layout.TileSize.X, layout.TileSize.Y))
		B3D_TEST_ASSERT(layout.MipLevelCount == 11 && layout.FirstTailMipLevel <= layout.MipLevelCount)
		B3D_TEST_ASSERT((layout.TailPageCount > 0) == (layout.FirstTailMipLevel < layout.MipLevelCount))

		GpuVirtualTextureLayout recountedLayout = layout;
		recountedLayout.UpdatePageCounts(2);
		B3D_TEST_ASSERT(recountedLayout.PageCountPerLayer == layout.PageCountPerLayer && recountedLayout.PageCount == layout.PageCount)
	}

	// Textures that can't be virtual have no layout
	const auto fnHasLayout = [&device](TextureType type, PixelFormat format, TextureUsageFlags usage, u32 sampleCount)
	{
		TextureCreateInformation createInformation;
		createInformation.Type = type;
		createInformation.Format = format;
		createInformation.Width = 256;
		createInformation.Height = type == TEX_TYPE_1D ? 1 : 256;
		createInformation.Depth = type == TEX_TYPE_3D ? 64 : 1;
		createInformation.Usage = usage;
		createInformation.SampleCount = sampleCount;

		GpuVirtualTextureLayout layout;
		return device->TryGetVirtualTextureLayout(createInformation, layout);
	};

	B3D_TEST_ASSERT(fnHasLayout(TEX_TYPE_2D, PF_RGBA8, TextureUsageFlag::Default, 0))
	B3D_TEST_ASSERT(fnHasLayout(TEX_TYPE_2D, PF_RGBA8, TextureUsageFlag::AllowUnorderedAccessOnTheGPU, 0))
	B3D_TEST_ASSERT(!fnHasLayout(TEX_TYPE_1D, PF_RGBA8, TextureUsageFlag::Default, 0))
	B3D_TEST_ASSERT(!fnHasLayout(TEX_TYPE_3D, PF_RGBA8, TextureUsageFlag::Default, 0))
	B3D_TEST_ASSERT(!fnHasLayout(TEX_TYPE_2D, PF_RGBA8, TextureUsageFlag::Default, 4))
	B3D_TEST_ASSERT(!fnHasLayout(TEX_TYPE_2D, PF_RGBA8, TextureUsageFlag::RenderTarget, 0))
	B3D_TEST_ASSERT(!fnHasLayout(TEX_TYPE_2D, PF_D32, TextureUsageFlag::DepthStencil, 0))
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
		u32 MipMapCount;
		u32 ArraySliceCount;
	};

	// The array without mip levels smaller than a tile has no tail
	const ContentsCase contentsCases[] =
	{
		{ "2D", TEX_TYPE_2D, 1024, 10, 1 },
		{ "array", TEX_TYPE_2D, 512, 9, 3 },
		{ "array without a tail", TEX_TYPE_2D, 256, 1, 2 },
		{ "cubemap", TEX_TYPE_CUBE_MAP, 256, 8, 1 },
	};

	const bool supportsArrays = device->GetCapabilities().VirtualMemory.SupportsMipmappedTextureArrays;
	GetRenderThread().PostCommand([this, &device, &contentsCases, supportsArrays]()
	{
		for(const ContentsCase& contentsCase : contentsCases)
		{
			const bool isArray = contentsCase.Type == TEX_TYPE_CUBE_MAP || contentsCase.ArraySliceCount > 1;
			if(isArray && !supportsArrays && contentsCase.MipMapCount > 1)
				continue;

			TextureCreateInformation createInformation;
			createInformation.Name = String("Virtual texture contents ") + contentsCase.Name;
			createInformation.Type = contentsCase.Type;
			createInformation.Format = PF_RGBA8;
			createInformation.Width = contentsCase.Size;
			createInformation.Height = contentsCase.Size;
			createInformation.MipMapCount = contentsCase.MipMapCount;
			createInformation.ArraySliceCount = contentsCase.ArraySliceCount;
			createInformation.Usage = TextureUsageFlag::Default | TextureUsageFlag::Virtual;

			TShared<render::Texture> texture = device->CreateTexture(createInformation);
			B3D_TEST_ASSERT_MSG(texture != nullptr && texture->GetPageTable() != nullptr, StringUtility::Format("Cannot create the virtual {0}.", contentsCase.Name))
			if(texture == nullptr || texture->GetPageTable() == nullptr)
				continue;

			GpuPageTable& pageTable = *texture->GetPageTable();
			const GpuVirtualTextureLayout& layout = pageTable.GetTextureLayout();
			B3D_TEST_ASSERT(pageTable.TryCommit(GpuPageRange(0, layout.PageCount)))

			const u32 arrayLayerCount = texture->GetProperties().GetFaceCount();
			const u32 mipLevelCount = contentsCase.MipMapCount + 1;
			for(u32 arrayLayer = 0; arrayLayer < arrayLayerCount; arrayLayer++)
			{
				for(u32 mipLevel = 0; mipLevel < mipLevelCount; mipLevel++)
				{
					const u32 mipSize = std::max(contentsCase.Size >> mipLevel, 1u);
					const TShared<PixelData> pixelData = CreateTestPixelData(mipSize, mipSize, [arrayLayer, mipLevel](u32 x, u32 y) { return GetTestTexel(arrayLayer, mipLevel, x, y); });
					render::TextureUtility::Write(texture, *pixelData, mipLevel, arrayLayer);
				}
			}

			// Returns true if every texel of the mip level of the array layer holds what was written to it
			const auto fnHasTestTexels = [&texture, &contentsCase](u32 arrayLayer, u32 mipLevel)
			{
				const u32 mipSize = std::max(contentsCase.Size >> mipLevel, 1u);
				const TShared<PixelData> pixelData = PixelData::Create(mipSize, mipSize, 1, PF_RGBA8);
				render::TextureUtility::Read(texture, *pixelData, mipLevel, arrayLayer);

				for(u32 y = 0; y < mipSize; y++)
				{
					const u32* row = reinterpret_cast<const u32*>(pixelData->GetData() + y * pixelData->GetRowPitch());
					for(u32 x = 0; x < mipSize; x++)
					{
						if(row[x] != GetTestTexel(arrayLayer, mipLevel, x, y))
							return false;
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
			pageTable.Decommit(firstMipLevelPages);
			B3D_TEST_ASSERT(pageTable.TryCommit(firstMipLevelPages))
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
	const TShared<GpuComputePipelineState> pipeline = CreateTestVirtualTextureSamplePipeline(*device);
	B3D_TEST_ASSERT(pipeline != nullptr)
	if(pipeline == nullptr)
		return;

	GetRenderThread().PostCommand([this, &device, &pipeline]()
	{
		// Tiles of RGBA8 are 128x128, so mip levels 0 and 1 have their own pages, and the rest share the tail
		static constexpr u32 kSize = 256;
		static constexpr u32 kMipMapCount = 8;

		TextureCreateInformation createInformation;
		createInformation.Name = "Virtual texture resident mip level";
		createInformation.Format = PF_RGBA8;
		createInformation.Width = kSize;
		createInformation.Height = kSize;
		createInformation.MipMapCount = kMipMapCount;
		createInformation.Usage = TextureUsageFlag::Default | TextureUsageFlag::Virtual | TextureUsageFlag::Bindless;

		TShared<render::Texture> texture = device->CreateTexture(createInformation);
		B3D_TEST_ASSERT(texture != nullptr && texture->GetPageTable() != nullptr)
		if(texture == nullptr || texture->GetPageTable() == nullptr)
			return;

		// Every texel of mip level N has the red channel (N + 1) * 10
		GpuPageTable& pageTable = *texture->GetPageTable();
		const GpuVirtualTextureLayout& layout = pageTable.GetTextureLayout();
		B3D_TEST_ASSERT(pageTable.TryCommit(GpuPageRange(0, layout.PageCount)))
		for(u32 mipLevel = 0; mipLevel <= kMipMapCount; mipLevel++)
		{
			const u32 mipSize = std::max(kSize >> mipLevel, 1u);
			const TShared<PixelData> pixelData = CreateTestPixelData(mipSize, mipSize, [mipLevel](u32, u32) { return (mipLevel + 1) * 10; });
			render::TextureUtility::Write(texture, *pixelData, mipLevel, 0);
		}

		GpuBindlessHeaps& heaps = *device->GetBindlessHeaps();
		heaps.ApplyPendingChanges();

		static constexpr u32 kOutputCount = 3;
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

		// Samples the texture through the parameter set and the bindless slot, and checks the red channels read at level of detail 0 through
		// both, and at explicitLod through the parameter set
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
				B3D_TEST_ASSERT_MSG(actual[outputIndex] == expected[outputIndex], StringUtility::Format("{0}: sampled {1} through the {2}, expected {3}.",
					name, actual[outputIndex], outputNames[outputIndex], expected[outputIndex]))
			}
		};

		// The texture starts out sampling only its coarsest mip level
		fnCheckSamples("initial", 0.0f, 90, 90, 90);

		// The parameter set sees a new level at its next bind, the bindless slot once the frame ends. Explicit levels of detail are clamped too.
		texture->SetResidentMipLevel(2);
		fnCheckSamples("level 2", 1.0f, 30, 30, 90);
		heaps.ApplyPendingChanges();
		fnCheckSamples("level 2 after the frame", 4.0f, 30, 50, 30);

		// The clamp counts from the texture's first mip level, not from the view's
		parameterSet->SetSampledTexture("InputTexture", texture, TextureSurface(1, 0));
		fnCheckSamples("view from mip level 1", 0.0f, 30, 30, 30);
		parameterSet->SetSampledTexture("InputTexture", texture);

		texture->SetResidentMipLevel(0);
		heaps.ApplyPendingChanges();
		fnCheckSamples("level 0", 0.0f, 10, 10, 10);

		// Work of the frame that decommits a mip level may still sample it, so lowering the level and decommitting in one frame is safe
		texture->SetResidentMipLevel(1);
		pageTable.Decommit(layout.GetMipLevelPages(0, 0));
		fnCheckSamples("level 1 after the decommit", 0.0f, 20, 20, 10);
		heaps.ApplyPendingChanges();

		texture = nullptr;
		CompleteFrames(*device);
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

		GpuPageTable& pageTable = *texture->GetPageTable();
		B3D_TEST_ASSERT(pageTable.TryCommit(GpuPageRange(0, pageTable.GetPageCount())))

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

	// Buffers of the Null backend have no memory
	const bool checksContents = device->GetCapabilities().BackendName != "Null";

	GetRenderThread().PostCommand([this, &device, checksContents]()
	{
		static constexpr u32 kPageCount = 16;
		static constexpr u32 kElementCountPerPage = kGpuPageSize / sizeof(u32);

		TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kPageCount * kElementCountPerPage, GpuBufferFlag::Virtual));
		B3D_TEST_ASSERT(buffer != nullptr && buffer->GetPageTable() != nullptr)
		if(buffer == nullptr || buffer->GetPageTable() == nullptr)
			return;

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
		const auto fnHasElementIndices = [&buffer, checksContents](u32 pageCount)
		{
			if(!checksContents)
				return true;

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
		B3D_TEST_ASSERT(pageTable.TryCommitImmediately(firstPages) || pageTable.TryCommit(firstPages))
		fnWriteElementIndices(0, 2);
		B3D_TEST_ASSERT(fnHasElementIndices(2))

		// With the mappings queued, the write goes through staging and runs after them
		B3D_TEST_ASSERT(pageTable.TryCommit(GpuPageRange(2, 3)))
		fnWriteElementIndices(2, 3);
		B3D_TEST_ASSERT(fnHasElementIndices(5))

		// Decommitting pages, and committing them again later, keeps the contents of the pages that stay committed
		pageTable.Decommit(GpuPageRange(1, 4));
		B3D_TEST_ASSERT(fnHasElementIndices(1))

		CompleteFrames(*device);
		B3D_TEST_ASSERT(pageTable.TryCommit(GpuPageRange(1, kPageCount - 1)))
		fnWriteElementIndices(1, kPageCount - 1);
		B3D_TEST_ASSERT(fnHasElementIndices(kPageCount))

		pageTable.Decommit(GpuPageRange(0, kPageCount));
		buffer = nullptr;
		CompleteFrames(*device);
	}, "GpuVirtualMemoryTestSuite::TestVirtualBufferContents", true);
}
