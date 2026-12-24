//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DGpuBindlessTestSuite.h"
#include "Utility/B3DGpuBarrierTestUtility.h"
#include "Utility/B3DUnitTestGpuPipelines.h"
#include "CoreObject/B3DRenderThread.h"
#include "GpuBackend/B3DGpuBarriers.h"
#include "GpuBackend/B3DGpuTransferQueue.h"
#include "GpuBackend/Allocators/B3DGpuResource.h"
#include "GpuBackend/B3DGpuBackend.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "GpuBackend/B3DGpuBindlessHeap.h"
#include "GpuBackend/B3DGpuBindlessHeapPool.h"
#include "GpuBackend/B3DGpuCommandBuffer.h"
#include "GpuBackend/B3DGpuCompletionTracker.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuDeviceCapabilities.h"
#include "GpuBackend/B3DGpuMemoryDefragmenter.h"
#include "GpuBackend/B3DGpuParameterSet.h"
#include "GpuBackend/B3DGpuParameterSetPool.h"
#include "GpuBackend/B3DGpuPipelineParameterLayout.h"
#include "GpuBackend/B3DGpuPipelineState.h"
#include "GpuBackend/B3DGpuProgram.h"
#include "GpuBackend/B3DGpuResourceManager.h"
#include "GpuBackend/B3DGpuSubmitThread.h"
#include "GpuBackend/B3DGpuWorkContext.h"
#include "GpuBackend/B3DSamplerState.h"
#include "Image/B3DPixelData.h"
#include "Image/B3DTexture.h"
#include "Threading/B3DSignalEvent.h"

using namespace b3d;
using namespace b3d::render;

namespace
{
	/** Resource manager of native heap stubs. */
	class TestResourceManager : public GpuResourceManager
	{
	public:
		using GpuResourceManager::GpuResourceManager;

		/** Creates a resource of type @p Type. Destroy it with IGpuResource::Destroy(). */
		template<class Type, class... Args>
		Type* Create(Args&&... args)
		{
			Type* resource = new(B3DAllocate(sizeof(Type))) Type(this, std::forward<Args>(args)...);
			RegisterResource(resource);
			return resource;
		}
	};

	/** Native heap stub that counts its destruction. */
	class CountingBindlessHeap : public GpuBindlessHeap
	{
	public:
		CountingBindlessHeap(GpuResourceManager* owner, u32 capacity, u32& destroyedCount)
			: GpuBindlessHeap(owner, capacity), mDestroyedCount(destroyedCount)
		{ }

		~CountingBindlessHeap() override { mDestroyedCount++; }

	private:
		u32& mDestroyedCount;
	};

	/** Bindless heaps over native heap stubs, which record the slots written into them. */
	class RecordingBindlessHeaps : public GpuBindlessHeaps
	{
	public:
		RecordingBindlessHeaps(GpuDevice& device, const IGpuCompletionTracker& completionTracker, const GpuBindlessHeapsCreateInformation& createInformation)
			: GpuBindlessHeaps(device, completionTracker, createInformation), mResourceManager(device)
		{
			const bool isInitialized = Initialize();
			B3D_ASSERT(isInitialized);
			(void)isInitialized;
		}

		~RecordingBindlessHeaps() override
		{
			Destroy();
		}

		/** Returns the information for heaps of the provided capacities that apply updates through PatchResourceSlots(). */
		static GpuBindlessHeapsCreateInformation GetCreateInformation(u32 resourceCapacity, u32 resourceMaximumCapacity, u32 samplerCapacity)
		{
			GpuBindlessHeapsCreateInformation createInformation;
			createInformation.ResourceCapacity = resourceCapacity;
			createInformation.ResourceMaximumCapacity = resourceMaximumCapacity;
			createInformation.SamplerCapacity = samplerCapacity;
			createInformation.UpdateMethod = GpuBindlessUpdateMethod::Patch;
			return createInformation;
		}

		TArray<u32> HeapCapacities; /**< Capacity of every native resource heap created, in creation order. */
		TArray<u32> ResourceWrites;
		TArray<u32> UpdatedSlots;
		TArray<u32> SamplerWrites;
		TArray<u32> ClearedSlots;
		TArray<GpuParameterObjectType> ClearedViewTypes;

	protected:
		GpuBindlessHeap* CreateResourceHeap(u32 capacity) override
		{
			HeapCapacities.Add(capacity);
			return mResourceManager.Create<GpuBindlessHeap>(capacity);
		}

		void CopyResourceSlots(GpuBindlessHeap& /*destination*/, TArrayView<const TIndexRange<u32>> /*ranges*/) override { }
		void WriteResourceSlots(GpuBindlessHeap& /*destination*/, TArrayView<const GpuBindlessSlotUpdate> /*updates*/) override { }
		void WriteResourceSlot(u32 slotIndex, const GpuBindlessResourceView& /*view*/) override { ResourceWrites.Add(slotIndex); }
		void WriteSamplerSlot(u32 slotIndex, const SamplerState& /*sampler*/) override { SamplerWrites.Add(slotIndex); }

		void ClearResourceSlot(u32 slotIndex, GpuParameterObjectType viewType) override
		{
			ClearedSlots.Add(slotIndex);
			ClearedViewTypes.Add(viewType);
		}

		bool PatchResourceSlots(TArrayView<const GpuBindlessSlotUpdate> updates) override
		{
			for(const GpuBindlessSlotUpdate& update : updates)
				UpdatedSlots.Add(update.SlotIndex);

			return true;
		}

	private:
		TestResourceManager mResourceManager;
	};

	/** Completion tracker whose GPU progress is set by the test. */
	class ManualCompletionTracker : public IGpuCompletionTracker
	{
	public:
		ManualCompletionTracker() = default;

		u64 GetCurrentMarker() const override { return CurrentMarker; }
		bool IsMarkerComplete(u64 marker) const override { return marker <= CompletedMarker; }

		u64 CurrentMarker = 1;
		u64 CompletedMarker = 0;
	};

	class PinnedTestBuffer : public IGpuBufferResource
	{
	public:
		PinnedTestBuffer() = default;
	};
}

GpuBindlessTestSuite::GpuBindlessTestSuite()
	: TestSuite("GpuBindlessTestSuite")
{
	B3D_ADD_TEST(GpuBindlessTestSuite::TestHeapAllocation)
	B3D_ADD_TEST(GpuBindlessTestSuite::TestHeapChanges)
	B3D_ADD_TEST(GpuBindlessTestSuite::TestHeapPool)
	B3D_ADD_TEST(GpuBindlessTestSuite::TestResourceIndices)
	B3D_ADD_TEST(GpuBindlessTestSuite::TestHeapAccess)
	B3D_ADD_TEST(GpuBindlessTestSuite::TestUploadOrdering)
	B3D_ADD_TEST(GpuBindlessTestSuite::TestRelocation)
}

void GpuBindlessTestSuite::TestHeapAllocation()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), 4));
	B3D_TEST_ASSERT(buffer != nullptr)
	if(buffer == nullptr)
		return;

	ManualCompletionTracker completionTracker;
	RecordingBindlessHeaps heaps(*device, completionTracker, RecordingBindlessHeaps::GetCreateInformation(4, 4, 16));

	const GpuBindlessResourceView view(*buffer, GpuBufferViewType::Typed, BF_UNKNOWN);
	const int owners[4] = {};

	// An empty view never reaches a slot
	{
		LoggingScope logs(*this);
		logs.ExpectError("Cannot write an empty view into a bindless resource slot.");
		B3D_TEST_ASSERT(heaps.AllocateResourceSlot(GpuBindlessResourceView(), &owners[0]) == kGpuBindlessInvalidIndex)
	}

	// Slot 0 is the invalid index, so a heap of four slots holds three views
	u32 slots[3];
	for(u32 slotIndex = 0; slotIndex < 3; slotIndex++)
	{
		slots[slotIndex] = heaps.AllocateResourceSlot(view, &owners[slotIndex]);
		B3D_TEST_ASSERT(slots[slotIndex] == slotIndex + 1)
	}

	B3D_TEST_ASSERT(heaps.ResourceWrites.Size() == 3)

	{
		LoggingScope logs(*this);
		logs.ExpectError("Cannot write an empty view into bindless resource slot 1.");
		heaps.UpdateResourceSlot(slots[0], GpuBindlessResourceView(), &owners[0], nullptr);
	}

	{
		LoggingScope logs(*this);
		logs.ExpectError("The bindless resource heap is full (4 slots).");
		B3D_TEST_ASSERT(heaps.AllocateResourceSlot(view, &owners[3]) == kGpuBindlessInvalidIndex)
	}

	// A released slot is reused once the GPU completes the frame of the release, and not before
	completionTracker.CurrentMarker = 5;
	heaps.ReleaseSlot(GpuBindlessHeapType::Resource, slots[1], &owners[1]);

	GpuBindlessHeapStatistics statistics = heaps.GetStatistics(GpuBindlessHeapType::Resource);
	B3D_TEST_ASSERT(statistics.Capacity == 4)
	B3D_TEST_ASSERT(statistics.AllocatedCount == 2)
	B3D_TEST_ASSERT(statistics.HighWaterMark == 3)
	B3D_TEST_ASSERT(statistics.PendingReleaseCount == 1)

	completionTracker.CompletedMarker = 4;
	heaps.ProcessReleases();
	{
		LoggingScope logs(*this);
		logs.ExpectError("The bindless resource heap is full (4 slots).");
		B3D_TEST_ASSERT(heaps.AllocateResourceSlot(view, &owners[3]) == kGpuBindlessInvalidIndex)
	}

	completionTracker.CompletedMarker = 5;
	heaps.ProcessReleases();
	B3D_TEST_ASSERT(heaps.GetStatistics(GpuBindlessHeapType::Resource).PendingReleaseCount == 0)

#if B3D_BUILD_TYPE_DEVELOPMENT
	B3D_TEST_ASSERT(heaps.ClearedSlots.Size() == 1 && heaps.ClearedSlots[0] == slots[1])
	B3D_TEST_ASSERT(heaps.ClearedViewTypes[0] == GPOT_STRUCTURED_BUFFER)
#endif

	const u32 reusedSlot = heaps.AllocateResourceSlot(view, &owners[3]);
	B3D_TEST_ASSERT(reusedSlot == slots[1])

#if B3D_BUILD_TYPE_DEVELOPMENT
	{
		LoggingScope logs(*this);
		logs.ExpectError("released by an object other than its owner.");
		heaps.ReleaseSlot(GpuBindlessHeapType::Resource, slots[0], &owners[2]);
	}
#endif

	heaps.ReleaseSlot(GpuBindlessHeapType::Resource, slots[0], &owners[0]);

#if B3D_BUILD_TYPE_DEVELOPMENT
	{
		LoggingScope logs(*this);
		logs.ExpectError("released twice, or never allocated.");
		heaps.ReleaseSlot(GpuBindlessHeapType::Resource, slots[0], &owners[0]);
	}
#endif

	// A pin keeps the resource bound until the frame of its release completes. The device releases pins, and no frame ends while
	// the render thread runs the command.
	GetRenderThread().PostCommand([this, &device]()
	{
		device->WaitUntilIdle();

		PinnedTestBuffer pinnedResource;
		device->PinResource(pinnedResource);
		B3D_TEST_ASSERT(pinnedResource.GetPinCount() == 1)

		device->UnpinResource(pinnedResource);
		device->ReleaseUnpinnedResources(false);
		B3D_TEST_ASSERT(pinnedResource.GetPinCount() == 1)

		device->ReleaseUnpinnedResources(true);
		B3D_TEST_ASSERT(pinnedResource.GetPinCount() == 0)
	}, "GpuBindlessTestSuite::TestHeapAllocation", true);

	// The sampler heap has its own index space
	const TShared<SamplerState> sampler = device->FindOrCreateSamplerState(SamplerStateCreateInformation());
	const u32 samplerSlot = heaps.AllocateSamplerSlot(*sampler, &owners[0]);
	B3D_TEST_ASSERT(samplerSlot == 1)
	B3D_TEST_ASSERT(heaps.SamplerWrites.Size() == 1 && heaps.SamplerWrites[0] == samplerSlot)

	heaps.ReleaseSlot(GpuBindlessHeapType::Sampler, samplerSlot, &owners[0]);
	heaps.ReleaseSlot(GpuBindlessHeapType::Resource, slots[2], &owners[2]);
	heaps.ReleaseSlot(GpuBindlessHeapType::Resource, reusedSlot, &owners[3]);
	heaps.ProcessAllReleases();

	B3D_TEST_ASSERT(heaps.GetStatistics(GpuBindlessHeapType::Resource).AllocatedCount == 0)
	B3D_TEST_ASSERT(heaps.GetStatistics(GpuBindlessHeapType::Sampler).AllocatedCount == 0)
	B3D_TEST_ASSERT(heaps.GetStatistics(GpuBindlessHeapType::Resource).PendingReleaseCount == 0)
}

void GpuBindlessTestSuite::TestHeapChanges()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), 4));
	B3D_TEST_ASSERT(buffer != nullptr)
	if(buffer == nullptr)
		return;

	ManualCompletionTracker completionTracker;
	RecordingBindlessHeaps heaps(*device, completionTracker, RecordingBindlessHeaps::GetCreateInformation(8, 16, 16));
	B3D_TEST_ASSERT(heaps.HeapCapacities.Size() == 1 && heaps.HeapCapacities[0] == 8)

	const GpuBindlessResourceView view(*buffer, GpuBufferViewType::Typed, BF_UNKNOWN);
	const int owners[16] = {};

	// Seven usable slots, so growth starts once fewer than two are free
	u32 slots[16];
	for(u32 slotIndex = 0; slotIndex < 5; slotIndex++)
		slots[slotIndex] = heaps.AllocateResourceSlot(view, &owners[slotIndex]);

	heaps.ApplyPendingChanges();
	B3D_TEST_ASSERT(heaps.HeapCapacities.Size() == 1)

	slots[5] = heaps.AllocateResourceSlot(view, &owners[5]);

	heaps.ApplyPendingChanges();
	B3D_TEST_ASSERT(heaps.HeapCapacities.Size() == 2 && heaps.HeapCapacities[1] == 16)

	const GpuBindlessHeapStatistics statistics = heaps.GetStatistics(GpuBindlessHeapType::Resource);
	B3D_TEST_ASSERT(statistics.Capacity == 16 && statistics.GrowthCount == 1)

	// Slots above the old capacity are allocated right away
	for(u32 slotIndex = 6; slotIndex < 15; slotIndex++)
		slots[slotIndex] = heaps.AllocateResourceSlot(view, &owners[slotIndex]);

	B3D_TEST_ASSERT(slots[6] == 7 && slots[7] == 8 && slots[14] == 15)

	// The heap is at its maximum capacity
	heaps.ApplyPendingChanges();
	B3D_TEST_ASSERT(heaps.HeapCapacities.Size() == 2)
	{
		LoggingScope logs(*this);
		logs.ExpectError("Increase gpu.BindlessResourceMaximumCapacity.");
		B3D_TEST_ASSERT(heaps.AllocateResourceSlot(view, &owners[15]) == kGpuBindlessInvalidIndex)
	}

	// Updates apply once, at the end of the frame. A later update of the same slot replaces an earlier one, and the replaced update's
	// view is unpinned right away, while the descriptor being replaced is unpinned once the frame of the update completes. The device
	// releases pins, and no frame ends while the render thread runs the command.
	GetRenderThread().PostCommand([this, &device, &heaps, &completionTracker, &view, &owners, &slots]()
	{
		device->WaitUntilIdle();

		PinnedTestBuffer previousTarget;
		PinnedTestBuffer replacedTarget;
		device->PinResource(previousTarget);
		device->PinResource(replacedTarget);

		completionTracker.CurrentMarker = 2;
		heaps.UpdateResourceSlot(slots[0], view, &owners[0], &previousTarget);
		heaps.UpdateResourceSlot(slots[0], view, &owners[0], &replacedTarget);
		heaps.UpdateResourceSlot(slots[1], view, &owners[1], nullptr);

		// A released slot drops its pending update
		heaps.ReleaseSlot(GpuBindlessHeapType::Resource, slots[1], &owners[1]);

		completionTracker.CompletedMarker = 2;
		heaps.ProcessReleases();

		device->ReleaseUnpinnedResources(false);
		B3D_TEST_ASSERT(replacedTarget.GetPinCount() == 1)
		B3D_TEST_ASSERT(previousTarget.GetPinCount() == 1)

		device->ReleaseUnpinnedResources(true);
		B3D_TEST_ASSERT(replacedTarget.GetPinCount() == 0)
		B3D_TEST_ASSERT(previousTarget.GetPinCount() == 1)

		completionTracker.CurrentMarker = 3;
		heaps.ApplyPendingChanges();
		B3D_TEST_ASSERT(heaps.UpdatedSlots.Size() == 1 && heaps.UpdatedSlots[0] == slots[0])
		B3D_TEST_ASSERT(heaps.GetStatistics(GpuBindlessHeapType::Resource).UpdateCount == 1)

		heaps.ApplyPendingChanges();
		B3D_TEST_ASSERT(heaps.UpdatedSlots.Size() == 1)

		device->ReleaseUnpinnedResources(false);
		B3D_TEST_ASSERT(previousTarget.GetPinCount() == 1)

		device->ReleaseUnpinnedResources(true);
		B3D_TEST_ASSERT(previousTarget.GetPinCount() == 0)
	}, "GpuBindlessTestSuite::TestHeapChanges", true);

	for(u32 slotIndex = 0; slotIndex < 15; slotIndex++)
	{
		if(slotIndex != 1)
			heaps.ReleaseSlot(GpuBindlessHeapType::Resource, slots[slotIndex], &owners[slotIndex]);
	}

	heaps.ProcessAllReleases();
	B3D_TEST_ASSERT(heaps.GetStatistics(GpuBindlessHeapType::Resource).AllocatedCount == 0)
}

void GpuBindlessTestSuite::TestHeapPool()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	TestResourceManager resourceManager(*backend.GetDevice(0));
	u32 destroyedCount = 0;

	{
		GpuBindlessHeapPool pool(3);

		GpuBindlessHeap* first = resourceManager.Create<CountingBindlessHeap>(8, destroyedCount);
		pool.Initialize(first);
		B3D_TEST_ASSERT(pool.GetCurrent() == first && first->IsCurrent())
		B3D_TEST_ASSERT(pool.TakePooledHeap() == nullptr)

		// Switching retires the previous native heap, which lacks the updated slots and slots written afterwards
		GpuBindlessHeap* second = resourceManager.Create<CountingBindlessHeap>(8, destroyedCount);
		const GpuBindlessSlotUpdate updates[] = { GpuBindlessSlotUpdate(3, GpuBindlessResourceView()) };
		pool.MakeCurrent(second, TArrayView<const GpuBindlessSlotUpdate>(updates, std::size(updates)));
		pool.MarkSlotWritten(5);

		B3D_TEST_ASSERT(pool.GetCurrent() == second && second->IsCurrent() && !first->IsCurrent())
		B3D_TEST_ASSERT(second->GetVersion() != first->GetVersion())

		u32 heapCount = 0;
		pool.ForEachHeap([&heapCount](GpuBindlessHeap&) { heapCount++; });
		B3D_TEST_ASSERT(heapCount == 2)

		// A retiring native heap is only pooled once no command buffer binds it
		first->NotifyBound();
		pool.ProcessRetiredHeaps();
		B3D_TEST_ASSERT(pool.TakePooledHeap() == nullptr)

		first->NotifyUnbound();
		pool.ProcessRetiredHeaps();
		GpuBindlessHeap* pooled = pool.TakePooledHeap();
		B3D_TEST_ASSERT(pooled == first)

		u32 dirtySlotCount = 0;
		pool.GetDirtySlots(*first).ForEachSetRange(pool.GetDirtySlots(*first), 8, [&dirtySlotCount](const TIndexRange<u64>& range) { dirtySlotCount += (u32)range.Count; });
		B3D_TEST_ASSERT(dirtySlotCount == 2 && pool.GetDirtySlots(*first)[3] && pool.GetDirtySlots(*first)[5])

		// Reuse clears the dirty slots and gives a new version
		const u64 firstVersion = first->GetVersion();
		pool.MakeCurrent(first, {});
		B3D_TEST_ASSERT(first->IsCurrent() && first->GetVersion() != firstVersion && !pool.GetDirtySlots(*first)[3])

		pool.ProcessRetiredHeaps();
		B3D_TEST_ASSERT(destroyedCount == 0)

		// Growth destroys the pooled native heaps, which are too small, and smaller retiring ones once no command buffer binds them
		GpuBindlessHeap* grown = resourceManager.Create<CountingBindlessHeap>(16, destroyedCount);
		pool.MakeCurrent(grown, {});
		B3D_TEST_ASSERT(destroyedCount == 1)

		pool.ProcessRetiredHeaps();
		B3D_TEST_ASSERT(destroyedCount == 2 && pool.TakePooledHeap() == nullptr)
	}

	B3D_TEST_ASSERT(destroyedCount == 3)
}

void GpuBindlessTestSuite::TestResourceIndices()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	const GpuBufferFlags bindlessFlags = GpuBufferFlag::Bindless;

	if(device->GetBindlessHeaps() == nullptr)
	{
		B3D_TEST_ASSERT(!device->GetCapabilities().HasCapability(RSC_BINDLESS_RESOURCES))

		LoggingScope logs(*this);
		logs.ExpectError("the GPU device doesn't support bindless resources.");
		B3D_TEST_ASSERT(device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), 4, bindlessFlags)) == nullptr)
		return;
	}

	B3D_TEST_ASSERT(device->GetCapabilities().HasCapability(RSC_BINDLESS_RESOURCES))

	{
		LoggingScope logs(*this);
		logs.ExpectError("A bindless buffer must be a storage, vertex or index buffer.");
		GpuBufferCreateInformation uniformInformation = GpuBufferCreateInformation::CreateUniform(16);
		uniformInformation.Flags = GpuBufferFlag::Bindless;
		B3D_TEST_ASSERT(device->CreateGpuBuffer(uniformInformation) == nullptr)
	}

	GetRenderThread().PostCommand([this, &device, bindlessFlags]()
	{
		GpuBindlessHeaps& heaps = *device->GetBindlessHeaps();
		const u32 initialAllocatedCount = heaps.GetStatistics(GpuBindlessHeapType::Resource).AllocatedCount;

		TextureCreateInformation textureInformation;
		textureInformation.Name = "Bindless index texture";
		textureInformation.Width = 4;
		textureInformation.Height = 4;
		textureInformation.Format = PF_RGBA8;
		textureInformation.Usage = TextureUsageFlag::Default | TextureUsageFlag::Bindless;

		TShared<render::Texture> texture = device->CreateTexture(textureInformation);
		TShared<render::GpuBuffer> structuredBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), 16, bindlessFlags));
		TShared<render::GpuBuffer> typedBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateSimpleStorage(BF_32X1U, 16, bindlessFlags));
		B3D_TEST_ASSERT(texture != nullptr && structuredBuffer != nullptr && typedBuffer != nullptr)
		if(texture == nullptr || structuredBuffer == nullptr || typedBuffer == nullptr)
			return;

		// Every resource gets the slot of its default view on creation, and other views get their own slots on request
		const u32 textureIndex = texture->GetBindlessIndex();
		const u32 mipIndex = texture->GetOrCreateBindlessIndex(TextureSurface(0, 1, 0, 1));
		B3D_TEST_ASSERT(textureIndex != kGpuBindlessInvalidIndex)
		B3D_TEST_ASSERT(mipIndex != kGpuBindlessInvalidIndex && mipIndex != textureIndex)
		B3D_TEST_ASSERT(texture->GetOrCreateBindlessIndex(TextureSurface(0, 1, 0, 1)) == mipIndex)
		B3D_TEST_ASSERT(texture->GetOrCreateBindlessIndex(TextureSurface::kComplete) == textureIndex)

		const u32 structuredIndex = structuredBuffer->GetBindlessIndex();
		const u32 rawIndex = structuredBuffer->GetOrCreateBindlessIndex(GpuBufferViewType::Raw);
		B3D_TEST_ASSERT(structuredIndex != kGpuBindlessInvalidIndex)
		B3D_TEST_ASSERT(rawIndex != kGpuBindlessInvalidIndex && rawIndex != structuredIndex)
		B3D_TEST_ASSERT(structuredBuffer->GetOrCreateBindlessIndex(GpuBufferViewType::Raw) == rawIndex)
		B3D_TEST_ASSERT(structuredBuffer->GetOrCreateBindlessIndex(GpuBufferViewType::Typed) == structuredIndex)

		const u32 typedIndex = typedBuffer->GetBindlessIndex();
		const u32 reinterpretedIndex = typedBuffer->GetOrCreateBindlessIndex(GpuBufferViewType::Typed, BF_16X2U);
		B3D_TEST_ASSERT(typedIndex != kGpuBindlessInvalidIndex)
		B3D_TEST_ASSERT(reinterpretedIndex != kGpuBindlessInvalidIndex && reinterpretedIndex != typedIndex)
		B3D_TEST_ASSERT(typedBuffer->GetOrCreateBindlessIndex(GpuBufferViewType::Typed, BF_32X1U) == typedIndex)
		B3D_TEST_ASSERT(typedBuffer->GetOrCreateBindlessIndex(GpuBufferViewType::Typed) == typedIndex)

		{
			LoggingScope logs(*this);
			logs.ExpectError("Raw bindless views are only supported for structured storage, vertex and index buffers.");
			B3D_TEST_ASSERT(typedBuffer->GetOrCreateBindlessIndex(GpuBufferViewType::Raw) == kGpuBindlessInvalidIndex)
		}

		{
			LoggingScope logs(*this);
			logs.ExpectError("Only typed bindless views of simple storage buffers can have an element format.");
			B3D_TEST_ASSERT(structuredBuffer->GetOrCreateBindlessIndex(GpuBufferViewType::Typed, BF_32X1U) == kGpuBindlessInvalidIndex)
		}

		// Shaders read vertex and index buffers as raw words, so the raw view is their default and only view. Backends implement these
		// views together with acceleration structures.
		if(device->GetCapabilities().HasCapability(RSC_ACCELERATION_STRUCTURES))
		{
			const TShared<render::GpuBuffer> vertexBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateVertex(6, 3, bindlessFlags));
			const TShared<render::GpuBuffer> indexBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateIndex(IT_16BIT, 3, bindlessFlags));
			B3D_TEST_ASSERT(vertexBuffer != nullptr && indexBuffer != nullptr)
			if(vertexBuffer == nullptr || indexBuffer == nullptr)
				return;

			// Raw views read whole words
			B3D_TEST_ASSERT(vertexBuffer->GetTotalSize() == 20 && indexBuffer->GetTotalSize() == 8)

			const u32 vertexIndex = vertexBuffer->GetBindlessIndex();
			const u32 indexIndex = indexBuffer->GetBindlessIndex();
			B3D_TEST_ASSERT(vertexIndex != kGpuBindlessInvalidIndex && indexIndex != kGpuBindlessInvalidIndex && vertexIndex != indexIndex)
			B3D_TEST_ASSERT(vertexBuffer->GetOrCreateBindlessIndex(GpuBufferViewType::Raw) == vertexIndex)
			B3D_TEST_ASSERT(indexBuffer->GetOrCreateBindlessIndex(GpuBufferViewType::Raw) == indexIndex)

			LoggingScope logs(*this);
			logs.ExpectError("Vertex and index buffers only have raw bindless views.");
			B3D_TEST_ASSERT(vertexBuffer->GetOrCreateBindlessIndex(GpuBufferViewType::Typed) == kGpuBindlessInvalidIndex)
		}

		GpuBindlessHeapStatistics statistics = heaps.GetStatistics(GpuBindlessHeapType::Resource);
		B3D_TEST_ASSERT(statistics.AllocatedCount == initialAllocatedCount + 6)

		// Destruction releases every slot of the resource
		const u32 pendingReleaseCount = statistics.PendingReleaseCount;
		texture = nullptr;
		structuredBuffer = nullptr;
		typedBuffer = nullptr;

		statistics = heaps.GetStatistics(GpuBindlessHeapType::Resource);
		B3D_TEST_ASSERT(statistics.AllocatedCount == initialAllocatedCount)
		B3D_TEST_ASSERT(statistics.PendingReleaseCount >= pendingReleaseCount + 6)

		// Global samplers have permanent slots, and cached samplers get theirs on first request
		SamplerStateCreateInformation pointClampInformation;
		pointClampInformation.MinFilter = FO_POINT;
		pointClampInformation.MagFilter = FO_POINT;
		pointClampInformation.MipFilter = FO_POINT;
		pointClampInformation.AddressMode.U = TAM_CLAMP;
		pointClampInformation.AddressMode.V = TAM_CLAMP;
		pointClampInformation.AddressMode.W = TAM_CLAMP;

		const TShared<SamplerState> globalSampler = device->FindOrCreateSamplerState(pointClampInformation);
		B3D_TEST_ASSERT(globalSampler->GetBindlessIndex() == GetGlobalSamplerIndex(GpuGlobalSamplerFilter::Point, GpuGlobalSamplerAddress::Clamp))

		// Metal ignores mip bias, so a mip clamp makes the sampler differ from the global ones
		SamplerStateCreateInformation clampedInformation = pointClampInformation;
		clampedInformation.MipMax = 8.0f;

		const TShared<SamplerState> clampedSampler = device->FindOrCreateSamplerState(clampedInformation);
		const u32 clampedIndex = clampedSampler->GetBindlessIndex();
		B3D_TEST_ASSERT(clampedIndex > kGpuGlobalSamplerCount)
		B3D_TEST_ASSERT(clampedSampler->GetBindlessIndex() == clampedIndex)
		B3D_TEST_ASSERT(device->FindOrCreateSamplerState(clampedInformation)->GetBindlessIndex() == clampedIndex)
	}, "GpuBindlessTestSuite::TestResourceIndices", true);
}

void GpuBindlessTestSuite::TestHeapAccess()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	if(device->GetBindlessHeaps() == nullptr)
		return;

	// Shaders are resources, which are created outside of the render thread
	const TShared<GpuComputePipelineState> pipeline = CreateTestBindlessHeapAccessPipeline(*device);
	const TShared<GpuComputePipelineState> heaplessPipeline = CreateTestIndexedWritePipeline(*device);
	B3D_TEST_ASSERT(pipeline != nullptr && heaplessPipeline != nullptr)
	if(pipeline == nullptr || heaplessPipeline == nullptr)
		return;

	B3D_TEST_ASSERT(pipeline->GetParameterLayout()->GetProgramFeatures() == kGpuProgramBindlessFeatures)

	GetRenderThread().PostCommand([this, &device, &pipeline, &heaplessPipeline]()
	{
		const GpuBufferFlags inputFlags = GpuBufferFlag::Bindless;
		TShared<render::GpuBuffer> structuredBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), 4, inputFlags, GpuBufferMemory::Mapped));
		TShared<render::GpuBuffer> typedBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateSimpleStorage(BF_32X1U, 4, inputFlags, GpuBufferMemory::Mapped));
		B3D_TEST_ASSERT(structuredBuffer != nullptr && typedBuffer != nullptr)
		if(structuredBuffer == nullptr || typedBuffer == nullptr)
			return;

		// The host writes are made visible by the submission
		for(u32 bufferIndex = 0; bufferIndex < 2; bufferIndex++)
		{
			const TShared<render::GpuBuffer>& buffer = bufferIndex == 0 ? structuredBuffer : typedBuffer;
			const render::GpuBufferMappedScope mapping = buffer->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			u32* elements = static_cast<u32*>(mapping.GetMappedMemory());
			for(u32 elementIndex = 0; elementIndex < 4; elementIndex++)
				elements[elementIndex] = (bufferIndex + 1) * 100 + elementIndex;
		}

		TextureCreateInformation textureInformation;
		textureInformation.Name = "Bindless access texture";
		textureInformation.Width = 2;
		textureInformation.Height = 1;
		textureInformation.Format = PF_RGBA8;
		textureInformation.Usage = TextureUsageFlag::Default | TextureUsageFlag::Bindless;

		TShared<render::Texture> texture = device->CreateTexture(textureInformation);
		B3D_TEST_ASSERT(texture != nullptr)
		if(texture == nullptr)
			return;

		const ImageSubresourcePitch pitch = texture->GetStagingBufferPitchForSubresource(0, 0);
		const u32 stagingTexelCount = pitch.RowPitch * pitch.SliceHeight;
		const TShared<render::GpuBuffer> upload = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingWrite(stagingTexelCount * sizeof(u32)));
		{
			const render::GpuBufferMappedScope mapping = upload->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			// Texel 0 is (10, 20, 30, 40) and texel 1 is (50, 60, 70, 80)
			u32* texels = static_cast<u32*>(mapping.GetMappedMemory());
			texels[0] = 10 | (20 << 8) | (30 << 16) | (40u << 24);
			texels[1] = 50 | (60 << 8) | (70 << 16) | (80u << 24);
		}

		SamplerStateCreateInformation samplerInformation;
		samplerInformation.MinFilter = FO_POINT;
		samplerInformation.MagFilter = FO_POINT;
		samplerInformation.MipFilter = FO_POINT;
		samplerInformation.MipMax = 8.0f;
		const TShared<SamplerState> cachedSampler = device->FindOrCreateSamplerState(samplerInformation);

		u32 indices[] =
		{
			structuredBuffer->GetBindlessIndex(),
			typedBuffer->GetBindlessIndex(),
			texture->GetBindlessIndex() | (cachedSampler->GetBindlessIndex() << 16),
			structuredBuffer->GetOrCreateBindlessIndex(GpuBufferViewType::Raw)
		};

		static constexpr u32 kOutputCount = 7;
		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<render::GpuBuffer> output = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kOutputCount, GpuBufferFlag::GpuWrite));
		const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(kOutputCount * sizeof(u32)));
		// Set once, so the dispatches after the update and growth switches bind a table written while an earlier heap was current
		const TShared<render::GpuParameterSet> parameterSet = context->GetParameterSetPool().Create(pipeline->GetParameterLayout()->GetSet(0), 0);
		parameterSet->SetStorageBuffer("Output", output);

		const GpuAccessState computeWrite(GpuStageFlag::ComputeShaderNonUniform, GpuAccessFlag::Write);
		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);
		const GpuAccessState textureTransferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write, GpuImageLayout::TransferDestination);
		const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
		const GpuAccessState hostRead(GpuStageFlag::Host, GpuAccessFlag::Read);

		const TShared<GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
		const char* names[kOutputCount] = { "structured buffer", "typed buffer", "texture load", "cached sampler", "global sampler", "raw buffer", "raw buffer wide load" };

		// Records a dispatch of the shader on the slots of indices
		auto fnRecord = [&](const TShared<GpuCommandBuffer>& commands)
		{
			commands->IssueBarriers(GpuBufferBarrier(output, GpuAccessState(), computeWrite));
			commands->SetGpuComputePipelineState(pipeline);
			commands->SetGpuParameterSet(parameterSet);
			commands->SetPushConstants(0, sizeof(indices), indices);
			commands->DispatchCompute(1);

			const GpuBufferBarrier copyBarriers[] = { GpuBufferBarrier(output, computeWrite, transferRead), GpuBufferBarrier(readback, GpuAccessState(), transferWrite) };
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(copyBarriers, 2)));
			commands->CopyBufferToBuffer(output, readback, 0, 0, kOutputCount * sizeof(u32));
			commands->IssueBarriers(GpuBufferBarrier(readback, transferWrite, hostRead));
		};

		// Submits commands recorded by fnRecord, and checks what the shader read through each slot
		auto fnSubmit = [&](const char* name, const TShared<GpuCommandBuffer>& commands, const u32 (&expected)[kOutputCount])
		{
			context->SubmitCommandBuffer(commands);
			device->WaitUntilIdle();

			const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			const u32* actual = static_cast<const u32*>(mapping.GetMappedMemory());
			for(u32 outputIndex = 0; outputIndex < kOutputCount; outputIndex++)
			{
				B3D_TEST_ASSERT_MSG(actual[outputIndex] == expected[outputIndex], StringUtility::Format("Read through the {0} {1}: {2}, expected {3}.",
					name, names[outputIndex], actual[outputIndex], expected[outputIndex]))
			}
		};

		auto fnDispatch = [&](const char* name, const TShared<GpuCommandBuffer>& commands, const u32 (&expected)[kOutputCount])
		{
			fnRecord(commands);
			fnSubmit(name, commands, expected);
		};

		TShared<GpuCommandBuffer> commands = pool->Create(GpuCommandBufferCreateInformation::Create("Bindless heap access"));

		// The texture returns to rest after its upload, which is where heaps read it without barriers
		commands->IssueBarriers(GpuTextureBarrier(texture, GpuBarrierTestUtility::GetDiscardedRestingState(*texture), textureTransferWrite));
		commands->CopyBufferToTexture(upload, texture, 0, 0, 0);
		commands->IssueBarriers(GpuTextureBarrier(texture, textureTransferWrite, GpuBackendUtility::GetRestingState(*texture, GQT_GRAPHICS)));

		const u32 expected[kOutputCount] = { 101, 202, 50, 60, 30, 102, 103 };
		fnDispatch("live", commands, expected);
		commands = nullptr;

		// An update changes the view behind a slot once it is applied, at the end of a frame
		GpuBindlessHeaps& heaps = *device->GetBindlessHeaps();
		TShared<render::GpuBuffer> updatedBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), 4, inputFlags, GpuBufferMemory::Mapped));
		B3D_TEST_ASSERT(updatedBuffer != nullptr)
		if(updatedBuffer == nullptr)
			return;

		{
			const render::GpuBufferMappedScope mapping = updatedBuffer->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			u32* elements = static_cast<u32*>(mapping.GetMappedMemory());
			for(u32 elementIndex = 0; elementIndex < 4; elementIndex++)
				elements[elementIndex] = 300 + elementIndex;
		}

		// Both buffers are pinned by their own registrations, so the test's slot can view either
		const int updatedSlotOwner = 0;
		const u32 updatedSlot = heaps.AllocateResourceSlot(GpuBindlessResourceView(*structuredBuffer, GpuBufferViewType::Typed, BF_UNKNOWN), &updatedSlotOwner);
		B3D_TEST_ASSERT(updatedSlot != kGpuBindlessInvalidIndex)

		indices[0] = updatedSlot;
		fnDispatch("allocated", pool->Create(GpuCommandBufferCreateInformation::Create("Bindless allocated slot access")), expected);

		heaps.UpdateResourceSlot(updatedSlot, GpuBindlessResourceView(*updatedBuffer, GpuBufferViewType::Typed, BF_UNKNOWN), &updatedSlotOwner, nullptr);
		fnDispatch("pending update", pool->Create(GpuCommandBufferCreateInformation::Create("Bindless pending update access")), expected);

		// Recorded before the update is applied, and submitted after
		const TShared<GpuCommandBuffer> lateCommands = pool->Create(GpuCommandBufferCreateInformation::Create("Bindless late submission"));
		fnRecord(lateCommands);

		GpuResourceTracker heapTracker;
		const GpuBindlessHeap* const lateHeap = heaps.GetAndTrackResourceHeap(heapTracker);

		const TShared<render::GpuBuffer> biasBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateUniform(sizeof(u32), GpuBufferMemory::Mapped));
		B3D_TEST_ASSERT(biasBuffer != nullptr)
		if(biasBuffer == nullptr)
			return;

		const u32 bias = 0;
		GpuBufferUtility::Write(biasBuffer, 0, sizeof(bias), &bias);

		const TShared<render::GpuParameterSet> heaplessParameterSet = context->GetParameterSetPool().Create(heaplessPipeline->GetParameterLayout()->GetSet(0), 0);
		heaplessParameterSet->SetStorageBuffer("OutputBuffer", output);
		heaplessParameterSet->SetUniformBuffer("Parameters", biasBuffer);

		const u32 heaplessOutputIndex = 0;
		const TShared<GpuCommandBuffer> lateHeaplessCommands = pool->Create(GpuCommandBufferCreateInformation::Create("Late submission without the bindless heap"));
		lateHeaplessCommands->IssueBarriers(GpuBufferBarrier(output, GpuAccessState(), computeWrite));
		lateHeaplessCommands->SetGpuComputePipelineState(heaplessPipeline);
		lateHeaplessCommands->SetGpuParameterSet(heaplessParameterSet);
		lateHeaplessCommands->SetPushConstants(0, sizeof(heaplessOutputIndex), &heaplessOutputIndex);
		lateHeaplessCommands->DispatchCompute(1);

		heaps.ApplyPendingChanges();

		u32 expectedUpdated[kOutputCount];
		std::copy(std::begin(expected), std::end(expected), std::begin(expectedUpdated));
		expectedUpdated[0] = 301;

		// Backends that patch the heap instead of switching it let late work read the new view. The command buffer that doesn't read the
		// heap logs nothing.
		{
			LoggingScope logs(*this);
			if(!lateHeap->IsCurrent())
			{
				logs.ExpectError("Command buffer 'Bindless late submission' accesses the bindless heaps, and was submitted in a later frame");
				fnSubmit("late", lateCommands, expected);
			}
			else
				fnSubmit("late", lateCommands, expectedUpdated);

			heapTracker.NotifyUnbound();
			heapTracker.Clear();

			context->SubmitCommandBuffer(lateHeaplessCommands);
			device->WaitUntilIdle();
		}

		fnDispatch("updated", pool->Create(GpuCommandBufferCreateInformation::Create("Bindless updated slot access")), expectedUpdated);

		// Fill the resource heap past its growth headroom. Every slot keeps its view in the grown heap.
		const GpuBindlessHeapStatistics statisticsBeforeGrowth = heaps.GetStatistics(GpuBindlessHeapType::Resource);
		TArray<u32> fillerSlots;
		if(statisticsBeforeGrowth.Capacity < statisticsBeforeGrowth.MaximumCapacity)
		{
			const u32 headroomSlotCount = (u32)((float)statisticsBeforeGrowth.Capacity * gGpuBindlessResourceGrowthHeadroom.Get());
			const u32 freeSlotCount = statisticsBeforeGrowth.Capacity - 1 - statisticsBeforeGrowth.AllocatedCount - statisticsBeforeGrowth.PendingReleaseCount;
			const GpuBindlessResourceView fillerView(*structuredBuffer, GpuBufferViewType::Typed, BF_UNKNOWN);
			for(u32 fillerIndex = 0; fillerIndex + headroomSlotCount <= freeSlotCount; fillerIndex++)
				fillerSlots.Add(heaps.AllocateResourceSlot(fillerView, &updatedSlotOwner));

			heaps.ApplyPendingChanges();

			const GpuBindlessHeapStatistics statisticsAfterGrowth = heaps.GetStatistics(GpuBindlessHeapType::Resource);
			B3D_TEST_ASSERT(statisticsAfterGrowth.GrowthCount == statisticsBeforeGrowth.GrowthCount + 1)
			B3D_TEST_ASSERT(statisticsAfterGrowth.Capacity > statisticsBeforeGrowth.Capacity)

			fnDispatch("grown", pool->Create(GpuCommandBufferCreateInformation::Create("Bindless grown heap access")), expectedUpdated);

			// Slots above the old capacity are allocated right away, and only valid in the grown heap
			const GpuBindlessResourceView grownView(*updatedBuffer, GpuBufferViewType::Typed, BF_UNKNOWN);
			u32 grownSlot = kGpuBindlessInvalidIndex;
			while(fillerSlots.Size() < statisticsAfterGrowth.Capacity)
			{
				grownSlot = heaps.AllocateResourceSlot(grownView, &updatedSlotOwner);
				if(grownSlot == kGpuBindlessInvalidIndex)
					break;

				fillerSlots.Add(grownSlot);
				if(grownSlot >= statisticsBeforeGrowth.Capacity)
					break;
			}

			B3D_TEST_ASSERT(grownSlot != kGpuBindlessInvalidIndex && grownSlot >= statisticsBeforeGrowth.Capacity)

			indices[0] = grownSlot;
			fnDispatch("grown slot", pool->Create(GpuCommandBufferCreateInformation::Create("Bindless grown slot access")), expectedUpdated);
		}

		heaps.ReleaseSlot(GpuBindlessHeapType::Resource, updatedSlot, &updatedSlotOwner);
		for(u32 fillerSlot : fillerSlots)
			heaps.ReleaseSlot(GpuBindlessHeapType::Resource, fillerSlot, &updatedSlotOwner);

		indices[0] = structuredBuffer->GetBindlessIndex();
		updatedBuffer = nullptr;

#if B3D_BUILD_TYPE_DEVELOPMENT
		// Development builds clear retired slots with null descriptors matching the view type, so stale indices read zeros. Nothing
		// else allocates slots on this thread, so the slots stay retired.
		texture = nullptr;
		structuredBuffer = nullptr;
		typedBuffer = nullptr;
		device->GetBindlessHeaps()->ProcessAllReleases();
		device->ReleaseUnpinnedResources(true);

		const u32 expectedRetired[kOutputCount] = {};
		fnDispatch("retired", pool->Create(GpuCommandBufferCreateInformation::Create("Bindless retired slot access")), expectedRetired);
#endif
	}, "GpuBindlessTestSuite::TestHeapAccess", true);
}

void GpuBindlessTestSuite::TestUploadOrdering()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	if(device->GetBindlessHeaps() == nullptr)
		return;

	const TShared<GpuComputePipelineState> pipeline = CreateTestBindlessHeapAccessPipeline(*device);
	const TShared<GpuComputePipelineState> heaplessPipeline = CreateTestIndexedWritePipeline(*device);
	B3D_TEST_ASSERT(pipeline != nullptr && heaplessPipeline != nullptr)
	if(pipeline == nullptr || heaplessPipeline == nullptr)
		return;

	GetRenderThread().PostCommand([this, &device, &pipeline, &heaplessPipeline]()
	{
		// Large enough that a copy on one queue still runs when a submission on another queue that doesn't wait for it starts
		static constexpr u32 kWordCount = 4 * 1024 * 1024;
		static constexpr u32 kSize = kWordCount * sizeof(u32);
		static constexpr u32 kOutputCount = 7;
		static constexpr u32 kPartialWordCount = 16;

		GpuTransferQueue& transferQueue = device->GetTransferQueue();
		GpuSubmitThread& submitThread = device->GetSubmitThread();
		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<GpuCommandBufferPool> graphicsPool = GpuBarrierTestUtility::CreateCommandBufferPool(*device, GQT_GRAPHICS);
		const TShared<GpuCommandBufferPool> computePool = device->GetQueueCount(GQT_COMPUTE) > 0 ? GpuBarrierTestUtility::CreateCommandBufferPool(*device, GQT_COMPUTE) : nullptr;

		const GpuAccessState computeRead(GpuStageFlag::ComputeShaderNonUniform, GpuAccessFlag::Read);
		const GpuAccessState computeWrite(GpuStageFlag::ComputeShaderNonUniform, GpuAccessFlag::Write);
		const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);

		const auto fnCreateBindlessBuffer = [&device](u32 wordCount)
		{
			return device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), wordCount, GpuBufferFlag::Bindless, GpuBufferMemory::Device));
		};

		// Queues an upload of @p firstValue onwards to the start of @p buffer, through staging memory even if the buffer is mappable
		const auto fnQueueUpload = [&transferQueue](const TShared<render::GpuBuffer>& buffer, u32 firstValue, u32 wordCount, GpuBufferWriteFlags flags = GpuBufferWriteFlag::Normal)
		{
			GpuStagingBuffer staging = transferQueue.CreateStagingWriteBuffer(wordCount * sizeof(u32));
			{
				const render::GpuBufferMappedScope mapping = staging.GetBuffer()->Map(GpuMapOption::Write);
				u32* words = static_cast<u32*>(mapping.GetMappedMemory());
				for(u32 wordIndex = 0; wordIndex < wordCount; wordIndex++)
					words[wordIndex] = firstValue + wordIndex;
			}

			transferQueue.QueueUpload(std::move(staging), buffer, 0, wordCount * sizeof(u32), flags);
		};

		// The program reads every kind of resource, so the kinds the test doesn't upload to get constant contents
		const TShared<render::GpuBuffer> typedBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateSimpleStorage(BF_32X1U, 4, GpuBufferFlag::Bindless, GpuBufferMemory::Mapped));
		const TShared<render::GpuBuffer> delaySource = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kWordCount));
		const TShared<render::GpuBuffer> delayDestination = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kWordCount));

		TextureCreateInformation textureInformation;
		textureInformation.Name = "Bindless upload texture";
		textureInformation.Width = 2;
		textureInformation.Height = 1;
		textureInformation.Format = PF_RGBA8;
		textureInformation.Usage = TextureUsageFlag::Default | TextureUsageFlag::Bindless;

		const TShared<render::Texture> texture = device->CreateTexture(textureInformation);
		B3D_TEST_ASSERT(typedBuffer != nullptr && delaySource != nullptr && delayDestination != nullptr && texture != nullptr)
		if(typedBuffer == nullptr || delaySource == nullptr || delayDestination == nullptr || texture == nullptr)
			return;

		typedBuffer->SetName("Bindless mapped buffer");
		const u32 typedElements[4] = { 200, 201, 202, 203 };
		GpuBufferUtility::Write(typedBuffer, 0, sizeof(typedElements), typedElements);

		// Command buffer that reads a buffer through the heap, without tracking it
		struct HeapRead
		{
			TShared<GpuCommandBuffer> Commands;
			TShared<render::GpuBuffer> Output;
			TShared<render::GpuBuffer> Readback;
		};

		// The read starts only once a large copy completes, if @p isDelayed is true
		const auto fnRecordHeapRead = [&](const TShared<render::GpuBuffer>& buffer, GpuQueueType queueType, bool isDelayed)
		{
			const TShared<GpuCommandBufferPool>& pool = queueType == GQT_COMPUTE ? computePool : graphicsPool;

			HeapRead heapRead;
			heapRead.Commands = pool->Create(GpuCommandBufferCreateInformation::Create("Bindless upload read"));
			heapRead.Output = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kOutputCount, GpuBufferFlag::GpuWrite));
			heapRead.Readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(kOutputCount * sizeof(u32)));

			const TShared<render::GpuParameterSet> parameterSet = context->GetParameterSetPool().Create(pipeline->GetParameterLayout()->GetSet(0), 0);
			parameterSet->SetStorageBuffer("Output", heapRead.Output);

			if(isDelayed)
			{
				const GpuAccessState restingState = GpuBackendUtility::GetRestingState(*delaySource, queueType);
				const GpuBufferBarrier delayBarriers[] = { GpuBufferBarrier(delaySource, restingState, transferRead), GpuBufferBarrier(delayDestination, restingState, transferWrite) };
				heapRead.Commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(delayBarriers, 2)));
				heapRead.Commands->CopyBufferToBuffer(delaySource, delayDestination, 0, 0, kSize);

				const GpuBufferBarrier restBarriers[] = { GpuBufferBarrier(delaySource, transferRead, restingState), GpuBufferBarrier(delayDestination, transferWrite, computeRead) };
				heapRead.Commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(restBarriers, 2)));
			}

			const u32 indices[] = { buffer->GetBindlessIndex(), typedBuffer->GetBindlessIndex(),
				texture->GetBindlessIndex() | (GetGlobalSamplerIndex(GpuGlobalSamplerFilter::Point, GpuGlobalSamplerAddress::Clamp) << 16), buffer->GetOrCreateBindlessIndex(GpuBufferViewType::Raw) };

			heapRead.Commands->IssueBarriers(GpuBufferBarrier(heapRead.Output, GpuAccessState(), computeWrite));
			heapRead.Commands->SetGpuComputePipelineState(pipeline);
			heapRead.Commands->SetGpuParameterSet(parameterSet);
			heapRead.Commands->SetPushConstants(0, sizeof(indices), indices);
			heapRead.Commands->DispatchCompute(1);

			const GpuBufferBarrier copyBarriers[] = { GpuBufferBarrier(heapRead.Output, computeWrite, transferRead), GpuBufferBarrier(heapRead.Readback, GpuAccessState(), transferWrite) };
			heapRead.Commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(copyBarriers, 2)));
			heapRead.Commands->CopyBufferToBuffer(heapRead.Output, heapRead.Readback, 0, 0, kOutputCount * sizeof(u32));
			heapRead.Commands->IssueBarriers(GpuBarrierTestUtility::CreateReadbackBarrier(heapRead.Readback));

			return heapRead;
		};

		// Waits for all work and checks that @p heapRead read a buffer that starts with @p firstValue, and the texture's second texel
		const auto fnCheckHeapRead = [&](const char* name, const HeapRead& heapRead, u32 firstValue)
		{
			device->WaitUntilIdle();

			const render::GpuBufferMappedScope mapping = heapRead.Readback->Map(GpuMapOption::Read);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			const u32* actual = static_cast<const u32*>(mapping.GetMappedMemory());
			B3D_TEST_ASSERT_MSG(actual[0] == firstValue + 1, StringUtility::Format("{0}: structured buffer read {1}, expected {2}.", name, actual[0], firstValue + 1))
			B3D_TEST_ASSERT_MSG(actual[2] == 50, StringUtility::Format("{0}: texture read {1}, expected 50.", name, actual[2]))
			B3D_TEST_ASSERT_MSG(actual[5] == firstValue + 2, StringUtility::Format("{0}: raw buffer read {1}, expected {2}.", name, actual[5], firstValue + 2))
		};

		// The first read below also takes the texture's upload
		const TShared<PixelData> pixelData = PixelData::Create(2, 1, 1, PF_RGBA8);
		pixelData->SetColorAt(Color(10 / 255.0f, 20 / 255.0f, 30 / 255.0f, 40 / 255.0f), 0, 0);
		pixelData->SetColorAt(Color(50 / 255.0f, 60 / 255.0f, 70 / 255.0f, 80 / 255.0f), 1, 0);
		TextureUtility::Write(texture, *pixelData);

		// A command buffer that binds the heap waits for the uploads queued before it, whether it is the one that submits them or not. It is
		// submitted without a sync mask, so nothing else orders it after them. The small upload runs after the large one, so a read that
		// doesn't wait sees neither or only the large one.
		TShared<render::GpuBuffer> buffer;
		const GpuQueueType queueTypes[] = { GQT_GRAPHICS, GQT_COMPUTE };
		for(GpuQueueType queueType : queueTypes)
		{
			if(device->GetQueueCount(queueType) == 0)
				continue;

			for(u32 caseIndex = 0; caseIndex < 2; caseIndex++)
			{
				const bool isSubmittedEarlier = caseIndex == 1;
				const String name = StringUtility::Format("Upload submitted {0} a read on queue type {1}", isSubmittedEarlier ? "before" : "with", (u32)queueType);

				buffer = fnCreateBindlessBuffer(kWordCount);
				B3D_TEST_ASSERT(buffer != nullptr)
				if(buffer == nullptr)
					return;

				const HeapRead heapRead = fnRecordHeapRead(buffer, queueType, false);
				const u32 firstValue = 0xD0000000 + ((u32)queueType << 20) + (caseIndex << 16);
				fnQueueUpload(buffer, 0xEE000000, kWordCount);
				fnQueueUpload(buffer, firstValue, kPartialWordCount);

				if(isSubmittedEarlier)
				{
					transferQueue.SubmitQueuedTransfers(*buffer);
					while(transferQueue.HasBindlessTransfers())
						std::this_thread::yield();
				}

				context->SubmitCommandBuffer(heapRead.Commands, GpuQueueMask::kNone);
				fnCheckHeapRead(name.c_str(), heapRead, firstValue);
			}
		}

		// A command buffer whose shaders don't read the heap leaves the uploads queued
		{
			const u32 bias = 0;
			const u32 outputIndex = 0;
			const TShared<render::GpuBuffer> biasBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateUniform(sizeof(u32), GpuBufferMemory::Mapped));
			const TShared<render::GpuBuffer> output = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), 1, GpuBufferFlag::GpuWrite));
			const TShared<render::GpuBuffer> queuedBuffer = fnCreateBindlessBuffer(kPartialWordCount);
			B3D_TEST_ASSERT(biasBuffer != nullptr && output != nullptr && queuedBuffer != nullptr)
			if(biasBuffer == nullptr || output == nullptr || queuedBuffer == nullptr)
				return;

			GpuBufferUtility::Write(biasBuffer, 0, sizeof(bias), &bias);

			const TShared<render::GpuParameterSet> parameterSet = context->GetParameterSetPool().Create(heaplessPipeline->GetParameterLayout()->GetSet(0), 0);
			parameterSet->SetStorageBuffer("OutputBuffer", output);
			parameterSet->SetUniformBuffer("Parameters", biasBuffer);

			const TShared<GpuCommandBuffer> commands = graphicsPool->Create(GpuCommandBufferCreateInformation::Create("Dispatch without the bindless heap"));
			commands->IssueBarriers(GpuBufferBarrier(output, GpuAccessState(), computeWrite));
			commands->SetGpuComputePipelineState(heaplessPipeline);
			commands->SetGpuParameterSet(parameterSet);
			commands->SetPushConstants(0, sizeof(outputIndex), &outputIndex);
			commands->DispatchCompute(1);

			fnQueueUpload(queuedBuffer, 0xD5000000, kPartialWordCount);
			context->SubmitCommandBuffer(commands);
			device->WaitUntilIdle();
			B3D_TEST_ASSERT(queuedBuffer->GetGpuResource()->HasQueuedTransfers())

			const HeapRead heapRead = fnRecordHeapRead(queuedBuffer, GQT_GRAPHICS, false);
			context->SubmitCommandBuffer(heapRead.Commands, GpuQueueMask::kNone);
			fnCheckHeapRead("Read of an upload that another command buffer left queued", heapRead, 0xD5000000);
			B3D_TEST_ASSERT(!queuedBuffer->GetGpuResource()->HasQueuedTransfers())
		}

		// An overwrite runs after the earlier reads through the heap, and logs a warning because it waits for every queue
		const GpuQueueType overwrittenQueueType = device->GetQueueCount(GQT_COMPUTE) > 0 ? GQT_COMPUTE : GQT_GRAPHICS;
		{
			LoggingScope logs(*this);
#if B3D_BUILD_TYPE_DEVELOPMENT
			logs.ExpectWarning("Overwriting the bindless buffer");
#endif

			fnQueueUpload(buffer, 0xD1000000, kPartialWordCount, GpuBufferWriteFlag::NoOverwrite);
			const HeapRead firstRead = fnRecordHeapRead(buffer, GQT_GRAPHICS, false);
			context->SubmitCommandBuffer(firstRead.Commands, GpuQueueMask::kNone);
			fnCheckHeapRead("Read after an upload with NoOverwrite", firstRead, 0xD1000000);

			const HeapRead secondRead = fnRecordHeapRead(buffer, overwrittenQueueType, true);
			const HeapRead thirdRead = fnRecordHeapRead(buffer, overwrittenQueueType, false);

			// The submit thread holds the submissions until all of them are queued, so the GPU receives them back to back
			SignalEvent submitThreadRelease;
			submitThread.QueueWaitForEvent(submitThreadRelease);
			context->SubmitCommandBuffer(secondRead.Commands, GpuQueueMask::kNone);
			fnQueueUpload(buffer, 0xD2000000, kPartialWordCount);
			context->SubmitCommandBuffer(thirdRead.Commands, GpuQueueMask::kNone);
			submitThreadRelease.Signal();

			fnCheckHeapRead("Read before an overwrite", secondRead, 0xD1000000);
			fnCheckHeapRead("Read after an overwrite", thirdRead, 0xD2000000);
		}

		// Writing a mappable buffer in device memory a second time doesn't write memory that shaders may be reading
		{
			const TShared<render::GpuBuffer> rewrittenBuffer = fnCreateBindlessBuffer(kPartialWordCount);
			B3D_TEST_ASSERT(rewrittenBuffer != nullptr)
			if(rewrittenBuffer == nullptr)
				return;

			u32 words[kPartialWordCount];
			for(u32 wordIndex = 0; wordIndex < kPartialWordCount; wordIndex++)
				words[wordIndex] = 0xD3000000 + wordIndex;

			GpuBufferUtility::Write(rewrittenBuffer, 0, sizeof(words), words);
			B3D_TEST_ASSERT(rewrittenBuffer->GetGpuResource()->HasQueuedTransfers() != rewrittenBuffer->IsMappable())
			transferQueue.SubmitQueuedTransfers(*rewrittenBuffer);
			device->WaitUntilIdle();

			LoggingScope logs(*this);
#if B3D_BUILD_TYPE_DEVELOPMENT
			logs.ExpectWarning("Overwriting the bindless buffer");
#endif

			for(u32 wordIndex = 0; wordIndex < kPartialWordCount; wordIndex++)
				words[wordIndex] = 0xD4000000 + wordIndex;

			GpuBufferUtility::Write(rewrittenBuffer, 0, sizeof(words), words);
			B3D_TEST_ASSERT(rewrittenBuffer->GetGpuResource()->HasQueuedTransfers())

			const HeapRead heapRead = fnRecordHeapRead(rewrittenBuffer, GQT_GRAPHICS, false);
			context->SubmitCommandBuffer(heapRead.Commands, GpuQueueMask::kNone);
			fnCheckHeapRead("Read of a buffer written twice", heapRead, 0xD4000000);
		}

		// Buffers in mapped memory are written directly every time, so overwriting one only logs a warning
		GpuBufferUtility::Write(typedBuffer, 0, sizeof(typedElements), typedElements, GpuBufferWriteFlag::NoOverwrite);
		B3D_TEST_ASSERT(!typedBuffer->GetGpuResource()->HasQueuedTransfers())

		{
			LoggingScope logs(*this);
#if B3D_BUILD_TYPE_DEVELOPMENT
			logs.ExpectWarning("Overwriting the bindless buffer 'Bindless mapped buffer' in mapped memory.");
#endif

			GpuBufferUtility::Write(typedBuffer, 0, sizeof(typedElements), typedElements);
			B3D_TEST_ASSERT(!typedBuffer->GetGpuResource()->HasQueuedTransfers())
		}
	}, "GpuBindlessTestSuite::TestUploadOrdering", true);
}

void GpuBindlessTestSuite::TestRelocation()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	if(device->GetBindlessHeaps() == nullptr)
		return;

	const TShared<GpuComputePipelineState> pipeline = CreateTestBindlessHeapAccessPipeline(*device);
	B3D_TEST_ASSERT(pipeline != nullptr)
	if(pipeline == nullptr)
		return;

	GetRenderThread().PostCommand([this, &device, &pipeline]()
	{
		// The tested resources are 1 MB each, which is too large for the holes other tests leave in memory. Otherwise they could land in
		// the lowest of those holes, with nowhere to move to. This way they follow the fillers in the free memory at the end of a heap.
		static constexpr u32 kBufferElementCount = 256 * 1024;
		static constexpr u32 kTextureSize = 512;

		const GpuBufferFlags bufferFlags = GpuBufferFlag::Bindless;
		const GpuBufferCreateInformation structuredInformation = GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kBufferElementCount, bufferFlags);
		const GpuBufferCreateInformation typedInformation = GpuBufferCreateInformation::CreateSimpleStorage(BF_32X1U, kBufferElementCount, bufferFlags);

		TextureCreateInformation textureInformation;
		textureInformation.Name = "Relocated texture";
		textureInformation.Width = kTextureSize;
		textureInformation.Height = kTextureSize;
		textureInformation.Format = PF_RGBA8;
		textureInformation.Usage = TextureUsageFlag::Default | TextureUsageFlag::Bindless;

		TextureCreateInformation renderTargetInformation = textureInformation;
		renderTargetInformation.Name = "Unmovable render target";
		renderTargetInformation.Width = 2;
		renderTargetInformation.Height = 1;
		renderTargetInformation.Usage = TextureUsageFlag::RenderTarget;

		// Resources created before the tested ones and destroyed once they exist leave free memory below them. There are more of them than
		// tested resources, as alignment may keep the tested resources from filling the free memory tightly.
		TArray<TShared<render::GpuBuffer>> fillerBuffers;
		TArray<TShared<render::Texture>> fillerTextures;
		for(u32 fillerIndex = 0; fillerIndex < 4; fillerIndex++)
		{
			fillerBuffers.Add(device->CreateGpuBuffer(structuredInformation));
			fillerBuffers.Add(device->CreateGpuBuffer(typedInformation));
			fillerTextures.Add(device->CreateTexture(textureInformation));
		}

		const TShared<render::GpuBuffer> structuredBuffer = device->CreateGpuBuffer(structuredInformation);
		const TShared<render::GpuBuffer> typedBuffer = device->CreateGpuBuffer(typedInformation);
		const TShared<render::Texture> texture = device->CreateTexture(textureInformation);
		const TShared<render::GpuBuffer> cpuBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), 4, GpuBufferFlag::None, GpuBufferMemory::Mapped));
		const TShared<render::Texture> renderTarget = device->CreateTexture(renderTargetInformation);
		B3D_TEST_ASSERT(structuredBuffer != nullptr && typedBuffer != nullptr && texture != nullptr && cpuBuffer != nullptr && renderTarget != nullptr)
		if(structuredBuffer == nullptr || typedBuffer == nullptr || texture == nullptr || cpuBuffer == nullptr || renderTarget == nullptr)
			return;

		// The buffers start with (100, 101, 102, 103) and (200, 201, 202, 203). The texture holds (10, 20, 30, 40) and (50, 60, 70, 80), the
		// latter in the texels the shader expects it in: the right half and the second column, read by samples and by a load respectively.
		const ImageSubresourcePitch pitch = texture->GetStagingBufferPitchForSubresource(0, 0);
		const TShared<render::GpuBuffer> uploads[] =
		{
			device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingWrite(4 * sizeof(u32))),
			device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingWrite(4 * sizeof(u32))),
			device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingWrite(pitch.RowPitch * pitch.SliceHeight * sizeof(u32)))
		};

		for(u32 uploadIndex = 0; uploadIndex < 3; uploadIndex++)
		{
			const render::GpuBufferMappedScope mapping = uploads[uploadIndex]->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			u32* words = static_cast<u32*>(mapping.GetMappedMemory());
			if(uploadIndex < 2)
			{
				for(u32 elementIndex = 0; elementIndex < 4; elementIndex++)
					words[elementIndex] = (uploadIndex + 1) * 100 + elementIndex;
			}
			else
			{
				for(u32 row = 0; row < kTextureSize; row++)
				{
					for(u32 column = 0; column < kTextureSize; column++)
					{
						const bool isSecondValue = column == 1 || column >= kTextureSize / 2;
						words[row * pitch.RowPitch + column] = isSecondValue ? 50 | (60 << 8) | (70 << 16) | (80u << 24) : 10 | (20 << 8) | (30 << 16) | (40u << 24);
					}
				}
			}
		}

		const GpuAccessState computeWrite(GpuStageFlag::ComputeShaderNonUniform, GpuAccessFlag::Write);
		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);
		const GpuAccessState textureTransferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write, GpuImageLayout::TransferDestination);
		const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
		const GpuAccessState hostRead(GpuStageFlag::Host, GpuAccessFlag::Read);

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);

		// Every resource returns to rest after its upload, which is where heaps read it and the defragmenter moves it
		{
			const TShared<GpuCommandBuffer> commands = pool->Create(GpuCommandBufferCreateInformation::Create("Relocation upload"));
			const GpuBufferBarrier uploadBarriers[] = { GpuBufferBarrier(structuredBuffer, GpuAccessState(), transferWrite), GpuBufferBarrier(typedBuffer, GpuAccessState(), transferWrite) };
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(uploadBarriers, 2)));
			commands->IssueBarriers(GpuTextureBarrier(texture, GpuBarrierTestUtility::GetDiscardedRestingState(*texture), textureTransferWrite));

			commands->CopyBufferToBuffer(uploads[0], structuredBuffer, 0, 0, 4 * sizeof(u32));
			commands->CopyBufferToBuffer(uploads[1], typedBuffer, 0, 0, 4 * sizeof(u32));
			commands->CopyBufferToTexture(uploads[2], texture, 0, 0, 0);

			const GpuBufferBarrier restBarriers[] = { GpuBufferBarrier(structuredBuffer, transferWrite, GpuBackendUtility::GetRestingState(*structuredBuffer, GQT_GRAPHICS)),
				GpuBufferBarrier(typedBuffer, transferWrite, GpuBackendUtility::GetRestingState(*typedBuffer, GQT_GRAPHICS)) };
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(restBarriers, 2)));
			commands->IssueBarriers(GpuTextureBarrier(texture, textureTransferWrite, GpuBackendUtility::GetRestingState(*texture, GQT_GRAPHICS)));

			context->SubmitCommandBuffer(commands);
			device->WaitUntilIdle();
		}

		GpuBindlessHeaps& heaps = *device->GetBindlessHeaps();
		fillerBuffers.Clear();
		fillerTextures.Clear();
		heaps.ProcessAllReleases();
		device->ReleaseUnpinnedResources(true);

		SamplerStateCreateInformation samplerInformation;
		samplerInformation.MinFilter = FO_POINT;
		samplerInformation.MagFilter = FO_POINT;
		samplerInformation.MipFilter = FO_POINT;
		samplerInformation.MipMax = 8.0f;
		const TShared<SamplerState> cachedSampler = device->FindOrCreateSamplerState(samplerInformation);

		const u32 indices[] =
		{
			structuredBuffer->GetBindlessIndex(),
			typedBuffer->GetBindlessIndex(),
			texture->GetBindlessIndex() | (cachedSampler->GetBindlessIndex() << 16),
			structuredBuffer->GetOrCreateBindlessIndex(GpuBufferViewType::Raw)
		};

		// Run passes until the tested resources move. Each pass moves the resources highest in memory first, which may be ones other
		// tests left behind.
		static constexpr u32 kMovedCount = 3;
		const IGpuResource* const originalNativeResources[kMovedCount] = { structuredBuffer->GetGpuResource(), typedBuffer->GetGpuResource(), texture->GetGpuResource() };
		const IGpuResource* const cpuBufferNativeResource = cpuBuffer->GetGpuResource();
		const IGpuResource* const renderTargetNativeResource = renderTarget->GetGpuResource();

		GpuMemoryDefragmenter& defragmenter = device->GetMemoryDefragmenter();
		const u64 initialMoveCount = defragmenter.GetStatistics().MoveCount;
		const bool wasEnabled = gGpuDefragmentation.Get();
		gGpuDefragmentation.Set(true);

		// The bindless slots keep the resources alive throughout. Only the relocation locks keep their allocations in place.
		{
			const GpuRelocationLock bufferLock = structuredBuffer->LockRelocation();
			const GpuRelocationLock textureLock = texture->LockRelocation();

			device->BeginFrame();
			device->WaitUntilIdle();
			device->EndFrame();

			B3D_TEST_ASSERT(structuredBuffer->GetGpuResource() == originalNativeResources[0])
			B3D_TEST_ASSERT(texture->GetGpuResource() == originalNativeResources[2])
		}

		bool isMoved[kMovedCount] = {};
		for(u32 passIndex = 0; passIndex < 256; passIndex++)
		{
			device->BeginFrame();
			if(defragmenter.GetStatistics().PendingMoveCount)
				device->WaitUntilIdle();

			device->EndFrame();
			device->WaitUntilIdle();
			heaps.ProcessAllReleases();
			device->ReleaseUnpinnedResources(true);

			const IGpuResource* const nativeResources[kMovedCount] = { structuredBuffer->GetGpuResource(), typedBuffer->GetGpuResource(), texture->GetGpuResource() };
			bool isEveryResourceMoved = true;
			for(u32 resourceIndex = 0; resourceIndex < kMovedCount; resourceIndex++)
			{
				isMoved[resourceIndex] |= nativeResources[resourceIndex] != originalNativeResources[resourceIndex];
				isEveryResourceMoved &= isMoved[resourceIndex];
			}

			if(isEveryResourceMoved || defragmenter.GetStatistics().LastPassMoveCount == 0)
				break;
		}

		gGpuDefragmentation.Set(wasEnabled);

		B3D_TEST_ASSERT(defragmenter.GetStatistics().MoveCount > initialMoveCount)
		B3D_TEST_ASSERT_MSG(isMoved[0] && isMoved[1] && isMoved[2], StringUtility::Format("Moved: structured buffer {0}, typed buffer {1}, texture {2}.",
			isMoved[0], isMoved[1], isMoved[2]))
		B3D_TEST_ASSERT(cpuBuffer->GetGpuResource() == cpuBufferNativeResource)
		B3D_TEST_ASSERT(renderTarget->GetGpuResource() == renderTargetNativeResource)

		// The moved resources keep their indices, and both bindless and directly bound accesses see their contents
		B3D_TEST_ASSERT(structuredBuffer->GetBindlessIndex() == indices[0])
		B3D_TEST_ASSERT(typedBuffer->GetBindlessIndex() == indices[1])
		B3D_TEST_ASSERT(texture->GetBindlessIndex() == (indices[2] & 0xFFFF))
		B3D_TEST_ASSERT(structuredBuffer->GetOrCreateBindlessIndex(GpuBufferViewType::Raw) == indices[3])

		static constexpr u32 kOutputCount = 7;
		const TShared<render::GpuBuffer> output = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kOutputCount, GpuBufferFlag::GpuWrite));
		const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead((kOutputCount + 4) * sizeof(u32)));
		const TShared<render::GpuParameterSet> parameterSet = context->GetParameterSetPool().Create(pipeline->GetParameterLayout()->GetSet(0), 0);
		parameterSet->SetStorageBuffer("Output", output);

		const TShared<GpuCommandBuffer> commands = pool->Create(GpuCommandBufferCreateInformation::Create("Relocated resource access"));
		commands->IssueBarriers(GpuBufferBarrier(output, GpuAccessState(), computeWrite));
		commands->SetGpuComputePipelineState(pipeline);
		commands->SetGpuParameterSet(parameterSet);
		commands->SetPushConstants(0, sizeof(indices), indices);
		commands->DispatchCompute(1);

		const GpuAccessState structuredRestingState = GpuBackendUtility::GetRestingState(*structuredBuffer, GQT_GRAPHICS);
		const GpuBufferBarrier copyBarriers[] = { GpuBufferBarrier(output, computeWrite, transferRead), GpuBufferBarrier(structuredBuffer, structuredRestingState, transferRead),
			GpuBufferBarrier(readback, GpuAccessState(), transferWrite) };
		commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(copyBarriers, 3)));
		commands->CopyBufferToBuffer(output, readback, 0, 0, kOutputCount * sizeof(u32));
		commands->CopyBufferToBuffer(structuredBuffer, readback, 0, kOutputCount * sizeof(u32), 4 * sizeof(u32));
		commands->IssueBarriers(GpuBufferBarrier(structuredBuffer, transferRead, structuredRestingState));
		commands->IssueBarriers(GpuBufferBarrier(readback, transferWrite, hostRead));
		context->SubmitCommandBuffer(commands);
		device->WaitUntilIdle();

		const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
		B3D_TEST_ASSERT(mapping.IsValid())
		if(!mapping.IsValid())
			return;

		const char* names[kOutputCount + 4] = { "structured buffer", "typed buffer", "texture load", "cached sampler", "global sampler", "raw buffer",
			"raw buffer wide load", "copy element 0", "copy element 1", "copy element 2", "copy element 3" };
		const u32 expected[kOutputCount + 4] = { 101, 202, 50, 60, 30, 102, 103, 100, 101, 102, 103 };
		const u32* actual = static_cast<const u32*>(mapping.GetMappedMemory());
		for(u32 outputIndex = 0; outputIndex < kOutputCount + 4; outputIndex++)
		{
			B3D_TEST_ASSERT_MSG(actual[outputIndex] == expected[outputIndex], StringUtility::Format("Read through the {0} after relocation: {1}, expected {2}.",
				names[outputIndex], actual[outputIndex], expected[outputIndex]))
		}
	}, "GpuBindlessTestSuite::TestRelocation", true);
}
