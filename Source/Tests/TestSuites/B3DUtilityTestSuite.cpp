//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DUtilityTestSuite.h"

#include "B3DECSTestSuite.h"
#include "B3DFileSystemTestSuite.h"
#include "Utility/B3DBitfield.h"
#include "Utility/B3DCommandLine.h"
#include "Utility/B3DTArray.h"
#include "Utility/B3DTime.h"
#include "Math/B3DComplex.h"
#include "Math/B3DMath.h"
#include "Reflection/B3DRTTIIterator.h"
#include "Reflection/B3DRTTIType.h"
#include "B3DUnitTestSerializableObjects.h"
#include "String/B3DHashedString.h"
#include "Threading/B3DSignal.h"
#include "Threading/B3DThreadPool.h"
#include "Utility/B3DMinHeap.h"
#include "Utility/B3DPool.h"
#include "Allocators/B3DSegregatedFitAllocator.h"
#include "Allocators/B3DTlsfAllocator.h"
#include "Allocators/B3DRangeAllocator.h"
#include "Allocators/B3DFrameAllocator.h"
#include "Allocators/B3DStackAllocator.h"
#include "Utility/B3DBoundingVolumeHierarchy.h"
#include "Utility/B3DSpatialTree.h"
#include "Utility/B3DBitstream.h"
#include "Utility/B3DBufferedBitstream.h"
#include "Utility/B3DQueue.h"
#include "Utility/B3DConfigVariable.h"
#include "Threading/B3DThread.h"
#include "Threading/B3DThreadEventQueue.h"
#include "Threading/B3DSingleConsumerQueue.h"
#include "Threading/B3DScheduler.h"

#include <algorithm>
#include <numeric>
#include <thread>

using namespace b3d;

/**
 * Verifies stack allocation from TLS destructors on either side of allocator cleanup.
 *
 * Which side each instance ends up on depends on the platform. MSVC destroys thread-local objects per module, so the
 * allocator's own cleanup guard (living in a different binary) can run either before or after these checks.
 */
class StackAllocatorExitCheck
{
public:
	StackAllocatorExitCheck(std::atomic<bool>& success, std::atomic<u32>& completed)
		: mSuccess(success), mCompleted(completed)
	{}

	~StackAllocatorExitCheck()
	{
		u8* data = MemStack::Alloc(3 * 1024 * 1024);
		data[0] = 71;
		data[3 * 1024 * 1024 - 1] = 93;
		u8* nestedData = MemStack::Alloc(37);
		std::memset(nestedData, 18, 37);
		if(data[0] != 71 || data[3 * 1024 * 1024 - 1] != 93)
			mSuccess = false;
		MemStack::DeallocLast(nestedData);
		MemStack::DeallocLast(data);

		mCompleted++;
	}

private:
	std::atomic<bool>& mSuccess;
	std::atomic<u32>& mCompleted;
};

struct DebugOctreeElement
{
	AABox Box;
	mutable SpatialTreeElementId OctreeId;
};

struct DebugOctreeData
{
	Vector<DebugOctreeElement> Elements;
};

struct DebugOctreeOptions
{
	enum
	{
		LoosePadding = 16,
		MinimumElementsPerNode = 8,
		MaximumElementsPerNode = 16,
		MaximumDepth = 12
	};

	static simd::AABox GetBounds(u32 elementIndex, void* context)
	{
		DebugOctreeData* octreeData = (DebugOctreeData*)context;
		return simd::AABox(octreeData->Elements[elementIndex].Box);
	}

	static void SetElementId(u32 elementIndex, const SpatialTreeElementId& id, void* context)
	{
		DebugOctreeData* octreeData = (DebugOctreeData*)context;
		octreeData->Elements[elementIndex].OctreeId = id;
	}
};

typedef TOctTree<u32, DebugOctreeOptions> DebugOctree;

/** Splits off a single element, which is the least balanced way to split. */
template<class ElementType>
struct TDebugSingleElementSplit
{
	using SplitElementType = ElementType;

	static u32 Split(TArrayView<SplitElementType> elements, u32 maximumElementsPerNode) { return 1; }
};

/** Elements are indices into an array of bounds, which is the context. */
template<class SplitTypeParameter>
struct TDebugBoundingVolumeOptions
{
	enum
	{
		MaximumElementsPerNode = 16
	};

	using SplitType = SplitTypeParameter;

	static AABox GetBounds(u32 elementIndex, void* context) { return (*(const Vector<AABox>*)context)[elementIndex]; }
};

struct DebugQuadtreeElement
{
	Area2 Box;
	mutable SpatialTreeElementId QuadtreeId;
};

struct DebugQuadtreeData
{
	Vector<DebugQuadtreeElement> Elements;
};

struct DebugQuadtreeOptions
{
	enum
	{
		LoosePadding = 8,
		MinimumElementsPerNode = 4,
		MaximumElementsPerNode = 8,
		MaximumDepth = 6,
	};

	static simd::Area2 GetBounds(u32 elem, void* context)
	{
		DebugQuadtreeData* quadtreeData = (DebugQuadtreeData*)context;
		return simd::Area2(quadtreeData->Elements[elem].Box);
	}

	static void SetElementId(u32 elem, const SpatialTreeElementId& id, void* context)
	{
		DebugQuadtreeData* quadtreeData = (DebugQuadtreeData*)context;
		quadtreeData->Elements[elem].QuadtreeId = id;
	}
};

typedef TQuadTree<u32, DebugQuadtreeOptions> DebugQuadtree;

// Tracks construction/destruction so TestPool can verify lifetimes. Sized to at least a pointer so it satisfies TPool's
// minimum element size requirement.
struct PoolLifetimeProbe
{
	PoolLifetimeProbe(i32 value)
		: Value(value)
	{
		++sLiveCount;
		++sConstructCount;
	}

	~PoolLifetimeProbe()
	{
		--sLiveCount;
		++sDestructCount;
	}

	i32 Value;
	i32 Padding = 0;

	static i32 sLiveCount;
	static i32 sConstructCount;
	static i32 sDestructCount;
};

i32 PoolLifetimeProbe::sLiveCount = 0;
i32 PoolLifetimeProbe::sConstructCount = 0;
i32 PoolLifetimeProbe::sDestructCount = 0;

/**
 * Tracks the lifetime of TArray elements by registering the address of every live instance. Unlike balanced
 * construction/destruction counts, the registry detects destroyed objects left inside the array, double destruction and
 * moved-from objects that are never destroyed.
 */
struct ArrayLifetimeProbe
{
	/** Value assigned to the source of a move, so moved-from leftovers are recognizable. */
	static constexpr i32 kMovedFromValue = -1;

	ArrayLifetimeProbe(i32 value)
		: Value(value)
	{
		GetLiveProbes().insert(this);
	}

	ArrayLifetimeProbe(const ArrayLifetimeProbe& other)
		: Value(other.Value)
	{
		CheckLive(other);
		GetLiveProbes().insert(this);
	}

	ArrayLifetimeProbe(ArrayLifetimeProbe&& other) noexcept
		: Value(other.Value)
	{
		CheckLive(other);
		other.Value = kMovedFromValue;
		GetLiveProbes().insert(this);
	}

	~ArrayLifetimeProbe()
	{
		if(GetLiveProbes().erase(this) == 0)
			++sInvalidUseCount;
	}

	ArrayLifetimeProbe& operator=(const ArrayLifetimeProbe& other)
	{
		CheckLive(*this);
		CheckLive(other);
		Value = other.Value;
		return *this;
	}

	ArrayLifetimeProbe& operator=(ArrayLifetimeProbe&& other) noexcept
	{
		CheckLive(*this);
		CheckLive(other);
		Value = other.Value;
		other.Value = kMovedFromValue;
		return *this;
	}

	/** Returns true if @p probe is constructed and not yet destroyed. */
	static bool IsLive(const ArrayLifetimeProbe& probe) { return GetLiveProbes().count(&probe) > 0; }

	/** Returns the addresses of all constructed and not yet destroyed probes. */
	static UnorderedSet<const ArrayLifetimeProbe*>& GetLiveProbes()
	{
		static UnorderedSet<const ArrayLifetimeProbe*> sLiveProbes;
		return sLiveProbes;
	}

	i32 Value;

	/** Number of copies, moves, assignments or destructions that involved a probe that was not live. */
	static i32 sInvalidUseCount;

private:
	static void CheckLive(const ArrayLifetimeProbe& probe)
	{
		if(!IsLive(probe))
			++sInvalidUseCount;
	}
};

i32 ArrayLifetimeProbe::sInvalidUseCount = 0;

UtilityTestSuite::UtilityTestSuite()
	: TestSuite("UtilityTestSuite")
{
	B3D_ADD_TEST(UtilityTestSuite::TestFixedFrameTime);
	B3D_ADD_TEST(UtilityTestSuite::TestAutomaticStackAllocator);
	B3D_ADD_TEST(UtilityTestSuite::TestAlignedFrameAllocations);
	B3D_ADD_TEST(UtilityTestSuite::TestFiberFrameAllocator);
	B3D_ADD_TEST(UtilityTestSuite::TestEnsure);
	B3D_ADD_TEST(UtilityTestSuite::TestOctree);
	B3D_ADD_TEST(UtilityTestSuite::TestBoundingVolumeHierarchy);
	B3D_ADD_TEST(UtilityTestSuite::TestBitfield);
	B3D_ADD_TEST(UtilityTestSuite::TestInlineArray);
	B3D_ADD_TEST(UtilityTestSuite::TestArray);
	B3D_ADD_TEST(UtilityTestSuite::TestArrayEraseLifetimes);
	B3D_ADD_TEST(UtilityTestSuite::TestComplex);
	B3D_ADD_TEST(UtilityTestSuite::TestMinHeap);
	B3D_ADD_TEST(UtilityTestSuite::TestQuadtree)
	B3D_ADD_TEST(UtilityTestSuite::TestVarInt)
	B3D_ADD_TEST(UtilityTestSuite::TestBitStream)
	B3D_ADD_TEST(UtilityTestSuite::TestBitStreamAlignment)
	B3D_ADD_TEST(UtilityTestSuite::TestNormalizedIntegerConversion)
	B3D_ADD_TEST(UtilityTestSuite::TestFloorAndCeilToInt)
	B3D_ADD_TEST(UtilityTestSuite::TestIsNaN)
	B3D_ADD_TEST(UtilityTestSuite::TestRTTIIterator)
	B3D_ADD_TEST(UtilityTestSuite::TestRTTIInterfaces)
	B3D_ADD_TEST(UtilityTestSuite::TestThreadEventQueue)
	B3D_ADD_TEST(UtilityTestSuite::TestThreadPoolJobHandles)
	B3D_ADD_TEST(UtilityTestSuite::TestThreadPoolConcurrentDispatch)
	B3D_ADD_TEST(UtilityTestSuite::TestThreadPoolStopAll)
	B3D_ADD_TEST(UtilityTestSuite::TestMPSCQueue)
	B3D_ADD_TEST(UtilityTestSuite::TestSPSCQueue)
	B3D_ADD_TEST(UtilityTestSuite::TestSingleConsumerQueueShutdown)
	B3D_ADD_TEST(UtilityTestSuite::TestSchedulerThreadUnbinding)
	B3D_ADD_TEST(UtilityTestSuite::TestSchedulerLastThreadUnbinding)
	B3D_ADD_TEST(UtilityTestSuite::TestSchedulerShutdown)
	B3D_ADD_TEST(UtilityTestSuite::TestCommandLine)
	B3D_ADD_TEST(UtilityTestSuite::TestHashedString)
	B3D_ADD_TEST(UtilityTestSuite::TestUnique)
	B3D_ADD_TEST(UtilityTestSuite::TestPool)
	B3D_ADD_TEST(UtilityTestSuite::TestSegregatedFitAllocator)
	B3D_ADD_TEST(UtilityTestSuite::TestTlsfAllocator)
	B3D_ADD_TEST(UtilityTestSuite::TestRangeAllocator)
	B3D_ADD_TEST(UtilityTestSuite::TestEvent)
}

void UtilityTestSuite::TestAlignedFrameAllocations()
{
	// Exercise alignment within a block and on a new block, including the 256-byte alignment used by ray tracing scratch data.
	FrameAllocatorScope frameScope;
	FrameAllocator allocator(1024);
#if B3D_DEBUG && B3D_BUILD_TYPE_DEVELOPMENT
	// Check all memory on every allocation
	ConfigVariable* const checkFrequencyVariable = GetConfigVariableManager().FindVariable("debug.FrameAllocatorCheckFrequency");
	B3D_TEST_ASSERT(checkFrequencyVariable != nullptr && std::strcmp(checkFrequencyVariable->GetTypeName(), "u32") == 0)
	if(checkFrequencyVariable == nullptr)
		return;

	TConfigVariable<u32>& checkFrequency = *static_cast<TConfigVariable<u32>*>(checkFrequencyVariable);
	const u32 previousCheckFrequency = checkFrequency;
	checkFrequency.Set(1);
#endif

	// Reject oversized requests before allocating a block or advancing the current allocation offset.
	constexpr size_t kMaxSize = std::numeric_limits<size_t>::max();
	B3D_TEST_ASSERT(allocator.Allocate(kMaxSize) == nullptr)
	B3D_TEST_ASSERT(allocator.AllocateAligned(kMaxSize, 256) == nullptr)
	B3D_TEST_ASSERT(allocator.AllocateAligned(0xFFFFFF08u, 256) == nullptr)
	B3D_TEST_ASSERT(allocator.AllocateAligned(4, 0) == nullptr)
	B3D_TEST_ASSERT(allocator.AllocateAligned(4, 3) == nullptr)
#if B3D_DEBUG
	B3D_TEST_ASSERT(allocator.Allocate(std::numeric_limits<u32>::max()) == nullptr)
#endif

	// A byte count just over 4 GB would look like a small allocation if narrowed before validation.
	if constexpr(sizeof(size_t) > sizeof(u32))
	{
		constexpr size_t kLargeSize = (size_t)std::numeric_limits<u32>::max() + 17;
		B3D_TEST_ASSERT(allocator.Allocate(kLargeSize) == nullptr)
		B3D_TEST_ASSERT(B3DFrameAllocate(kLargeSize) == nullptr)
		B3D_TEST_ASSERT(B3DFrameAllocateAligned(kLargeSize, 256) == nullptr)
		B3D_TEST_ASSERT(B3DFrameAllocateAligned(16, kLargeSize) == nullptr)
	}

	StdFrameAlloc<u32> typedAllocator(&allocator);
	constexpr size_t kOverflowCount = kMaxSize / sizeof(u32) + 2;
	B3D_TEST_ASSERT(typedAllocator.allocate(kOverflowCount) == nullptr)
	B3D_TEST_ASSERT(B3DFrameAllocate<u32>(kOverflowCount) == nullptr)

	// A byte allocation can leave the next address misaligned for a typed allocation.
	u8* const prefix = allocator.Allocate(1);
	u32* const value = allocator.Allocate<u32>(1);
	B3D_TEST_ASSERT(prefix != nullptr)
	B3D_TEST_ASSERT(value != nullptr && reinterpret_cast<uintptr_t>(value) % alignof(u32) == 0)

	B3D_TEST_ASSERT(allocator.AllocateAligned(0xFFFFFFFEu, 256) == nullptr)

	u8* const aligned = allocator.AllocateAligned(64, 256);
	u8* const large = allocator.AllocateAligned(2048, 256);
	B3D_TEST_ASSERT(aligned != nullptr && reinterpret_cast<uintptr_t>(aligned) % 256 == 0)
	B3D_TEST_ASSERT(large != nullptr && reinterpret_cast<uintptr_t>(large) % 256 == 0)

#if B3D_DEBUG
	B3D_TEST_ASSERT(allocator.CheckMemory())

	// A write past the end of an allocation must be detected
	const u8 original = large[2048];
	large[2048] = (u8)~original;
	B3D_TEST_ASSERT(!allocator.CheckMemory())
	large[2048] = original;
	B3D_TEST_ASSERT(allocator.CheckMemory())
#endif

	allocator.Free(large);
	allocator.Free(aligned);
	allocator.Free((u8*)value);
	allocator.Free(prefix);
	allocator.Clear();

#if B3D_DEBUG && B3D_BUILD_TYPE_DEVELOPMENT
	checkFrequency.Set(previousCheckFrequency);
#endif
}

void UtilityTestSuite::TestFiberFrameAllocator()
{
	bool success = true;
	u32 completedTasks = 0;
	std::thread thread([&success, &completedTasks]()
	{
		FrameAllocatorScope threadScope;
		FrameAllocator& threadAllocator = GetFrameAllocator();
		SchedulerCreateInformation createInformation;
		Scheduler scheduler(createInformation);
		scheduler.BindToCurrentThread();

		Fiber* mainFiber = Fiber::Get();
		for(u32 iteration = 0; iteration < 3; iteration++)
		{
			Fiber* workerFibers[2];
			FrameAllocator* workerAllocators[2];
			{
				FrameAllocatorScope mainScope;
				FrameVector<u8> mainData(128, 17);
				for(u32 workerIndex = 0; workerIndex < std::size(workerFibers); workerIndex++)
				{
					scheduler.Post(SchedulerTask([mainFiber, workerIndex, &workerFibers, &workerAllocators, &success, &completedTasks]()
					{
						workerFibers[workerIndex] = Fiber::Get();
						workerAllocators[workerIndex] = &GetFrameAllocator();
						FrameAllocatorScope workerScope;
						FrameVector<u8> workerData(128, 42);
						FrameVector<u8> largeData(8192, 67);
						mainFiber->TryResume();
						workerFibers[workerIndex]->Wait();

						if(&GetFrameAllocator() != workerAllocators[workerIndex] || workerData.front() != 42 || largeData.back() != 67)
							success = false;

						completedTasks++;
						mainFiber->TryResume();
					}, SchedulerTaskFlag::SameThread));

					mainFiber->Wait();
					if(&GetFrameAllocator() != &threadAllocator || workerAllocators[workerIndex] == &threadAllocator || mainData.front() != 17)
						success = false;
				}

				if(workerAllocators[0] == workerAllocators[1])
					success = false;
			}

			// Reuse the main frame while both later frames are still open, then close them in creation order.
			FrameAllocatorScope replacementScope;
			FrameVector<u8> replacementData(512, 93);
			for(Fiber* workerFiber : workerFibers)
			{
				workerFiber->TryResume();
				mainFiber->Wait();
				if(&GetFrameAllocator() != &threadAllocator || replacementData.back() != 93)
					success = false;
			}
		}

		Scheduler::UnbindFromCurrentThread();
		if(&GetFrameAllocator() != &threadAllocator)
			success = false;
	});

	thread.join();
	B3D_TEST_ASSERT(success);
	B3D_TEST_ASSERT(completedTasks == 6);
}

void UtilityTestSuite::TestFixedFrameTime()
{
	Time time;
	time.SetFixedDeltaTime(1.0f / 60.0f);
	const u64 frameDuration = time.GetFixedDeltaTimeUs();
	B3D_TEST_ASSERT(frameDuration > 0);

	SceneTime sceneTime;
	sceneTime.SetFixedDeltaTimeUs(frameDuration);
	for(u64 frameIndex = 0; frameIndex < 50; frameIndex++)
	{
		time.Update();
		sceneTime.Update();
		B3D_TEST_ASSERT(time.GetLastFrameTime() == (float)(frameIndex * frameDuration * Time::kMicrosecToSec));
		B3D_TEST_ASSERT(time.GetFrameDelta() == (frameIndex == 0 ? 0.0f : (float)(frameDuration * Time::kMicrosecToSec)));

		u64 step;
		const u32 stepCount = sceneTime.GetFixedUpdateStep(step);
		B3D_TEST_ASSERT(stepCount == (frameIndex == 0 ? 0u : 1u));
		if(stepCount > 0)
			sceneTime.AdvanceFixedUpdate(step);

		B3D_TEST_ASSERT(sceneTime.GetLastFixedUpdateTime() == time.GetLastFrameTime());
		B3D_TEST_ASSERT(sceneTime.GetFixedUpdateStep(step) == 0);
	}

	// A frame spanning one and a half physics steps leaves half a step for the following frame.
	sceneTime.SetFixedDeltaTimeUs(frameDuration * 3 / 2);
	sceneTime.Update();
	u64 step;
	B3D_TEST_ASSERT(sceneTime.GetFixedUpdateStep(step) == 1);
	sceneTime.AdvanceFixedUpdate(step);
	sceneTime.Update();
	B3D_TEST_ASSERT(sceneTime.GetFixedUpdateStep(step) == 2);
}

void UtilityTestSuite::TestAutomaticStackAllocator()
{
	std::atomic<bool> success(true);
	std::atomic<u32> completed(0);
	std::thread threads[8];
	for(u32 threadIndex = 0; threadIndex < std::size(threads); threadIndex++)
	{
		threads[threadIndex] = std::thread([&success, &completed, threadIndex]()
		{
			thread_local StackAllocatorExitCheck afterCleanup(success, completed);
			(void)afterCleanup;
			u8* outer = MemStack::Alloc(31);
			std::memset(outer, (int)threadIndex, 31);
			thread_local StackAllocatorExitCheck beforeCleanup(success, completed);
			(void)beforeCleanup;

			for(u32 iteration = 0; iteration < 16; iteration++)
			{
				u8* data[4];
				for(u32 allocationIndex = 0; allocationIndex < std::size(data); allocationIndex++)
				{
					const u32 size = allocationIndex * 1024 * 1024 + iteration;
					data[allocationIndex] = MemStack::Alloc(size);
					std::memset(data[allocationIndex], (int)(threadIndex + allocationIndex), size);
				}

				for(u32 allocationIndex = (u32)std::size(data); allocationIndex-- > 0;)
				{
					const u32 size = allocationIndex * 1024 * 1024 + iteration;
					for(u32 byteIndex = 0; byteIndex < size; byteIndex++)
					{
						if(data[allocationIndex][byteIndex] != (u8)(threadIndex + allocationIndex))
							success = false;
					}
					MemStack::DeallocLast(data[allocationIndex]);
				}
			}

			for(u32 byteIndex = 0; byteIndex < 31; byteIndex++)
			{
				if(outer[byteIndex] != (u8)threadIndex)
					success = false;
			}
			MemStack::DeallocLast(outer);
		});
	}

	for(std::thread& thread : threads)
		thread.join();
	B3D_TEST_ASSERT(success);
	B3D_TEST_ASSERT(completed == 2 * std::size(threads));
}

void UtilityTestSuite::TestEnsure()
{
	u32 evaluationCount = 0;
	B3D_TEST_ASSERT(B3D_ENSURE(++evaluationCount == 1));
	B3D_TEST_ASSERT(B3D_ENSURE_LOG(++evaluationCount == 2, "Successful ensure must not log"));

	for(u32 iteration = 0; iteration < 2; iteration++)
	{
		LoggingScope logScope(*this);
		logScope.ExpectError("Repeated ensure failure");
		logScope.ExpectError("UtilityTestSuite::TestEnsure");
		B3D_TEST_ASSERT(!B3D_ENSURE(++evaluationCount == 0));
		B3D_TEST_ASSERT(!B3D_ENSURE_LOG(++evaluationCount == 0, "Repeated ensure failure {0}", evaluationCount));
	}

	B3D_TEST_ASSERT(evaluationCount == 6);

	auto fnEnsureOnce = [](bool condition) { return B3D_ENSURE_ONCE(condition); };
	auto fnEnsureOnceLog = [](bool condition) { return B3D_ENSURE_ONCE_LOG(condition, "Ensure once failure"); };
	B3D_TEST_ASSERT(fnEnsureOnce(true));
	B3D_TEST_ASSERT(fnEnsureOnceLog(true));
	{
		LoggingScope logScope(*this);
		logScope.ExpectError("Ensure once failure");
		logScope.ExpectError("UtilityTestSuite::TestEnsure");
		B3D_TEST_ASSERT(!fnEnsureOnce(false));
		B3D_TEST_ASSERT(!fnEnsureOnceLog(false));
	}

	// Repeated failures at these call sites must remain false without logging again.
	B3D_TEST_ASSERT(!fnEnsureOnce(false));
	B3D_TEST_ASSERT(!fnEnsureOnceLog(false));
	B3D_TEST_ASSERT(fnEnsureOnce(true));
	B3D_TEST_ASSERT(fnEnsureOnceLog(true));
}

void UtilityTestSuite::TestBitfield()
{
	static constexpr u32 kCount = 100;
	static constexpr u32 kExtraCount = 32;

	TBitfield bitfield(true, kCount);

	// Basic iteration
	u32 i = 0;
	for(auto iter : bitfield)
	{
		B3D_TEST_ASSERT(iter == true)
		i++;
	}

	u32 curCount = kCount;
	B3D_TEST_ASSERT(i == curCount);

	// Dynamic additon
	bitfield.Add(false);
	bitfield.Add(false);
	bitfield.Add(true);
	bitfield.Add(false);
	curCount += 4;

	// Realloc
	curCount += kExtraCount;
	for(uint32_t j = 0; j < 32; j++)
		bitfield.Add(false);

	B3D_TEST_ASSERT(bitfield.Size() == curCount);

	B3D_TEST_ASSERT(bitfield[kCount + 0] == false);
	B3D_TEST_ASSERT(bitfield[kCount + 1] == false);
	B3D_TEST_ASSERT(bitfield[kCount + 2] == true);
	B3D_TEST_ASSERT(bitfield[kCount + 3] == false);

	// Modify during iteration
	i = 0;
	for(auto iter : bitfield)
	{
		if(i >= 50 && i <= 70)
			iter = false;

		i++;
	}

	// Modify directly using []
	bitfield[5] = false;
	bitfield[6] = false;

	for(u32 j = 50; j < 70; j++)
		B3D_TEST_ASSERT(bitfield[j] == false);

	B3D_TEST_ASSERT(bitfield[5] == false);
	B3D_TEST_ASSERT(bitfield[6] == false);

	// Removal
	bitfield.Remove(10);
	bitfield.Remove(10);
	curCount -= 2;

	for(u32 j = 48; j < 68; j++)
		B3D_TEST_ASSERT(bitfield[j] == false);

	B3D_TEST_ASSERT(bitfield[5] == false);
	B3D_TEST_ASSERT(bitfield[6] == false);

	B3D_TEST_ASSERT(bitfield.Size() == curCount);

	// Find
	B3D_TEST_ASSERT(bitfield.Find(true) == 0);
	B3D_TEST_ASSERT(bitfield.Find(false) == 5);

	// Resize, starting mid-dword and spanning several dwords
	const bool lastBit = bitfield[curCount - 1];
	bitfield.Resize(curCount + 70, true);
	B3D_TEST_ASSERT(bitfield[curCount - 1] == lastBit);
	for(u32 j = curCount; j < curCount + 70; j++)
		B3D_TEST_ASSERT(bitfield[j] == true);

	bitfield.Resize(curCount);
	bitfield.Resize(curCount + 70, false);
	B3D_TEST_ASSERT(bitfield[curCount - 1] == lastBit);
	for(u32 j = curCount; j < curCount + 70; j++)
		B3D_TEST_ASSERT(bitfield[j] == false);

	// Runs of bits set in both bitfields: one within a dword, one crossing two dword boundaries, one cut by the mask, and one
	// cut by the count
	TBitfield bits(false, 200);
	TBitfield mask(true, 200);
	for(u32 j = 3; j < 7; j++)
		bits[j] = true;

	for(u32 j = 30; j < 70; j++)
		bits[j] = true;

	for(u32 j = 100; j < 110; j++)
		bits[j] = true;

	mask[105] = false;
	for(u32 j = 150; j < 200; j++)
		bits[j] = true;

	TArray<TIndexRange<u64>> runs;
	bits.ForEachSetRange(mask, 160, [&runs](const TIndexRange<u64>& run) { runs.Add(run); });

	B3D_TEST_ASSERT(runs.Size() == 5);
	if(runs.Size() == 5)
	{
		B3D_TEST_ASSERT(runs[0].First == 3 && runs[0].Count == 4);
		B3D_TEST_ASSERT(runs[1].First == 30 && runs[1].Count == 40);
		B3D_TEST_ASSERT(runs[2].First == 100 && runs[2].Count == 5);
		B3D_TEST_ASSERT(runs[3].First == 106 && runs[3].Count == 4);
		B3D_TEST_ASSERT(runs[4].First == 150 && runs[4].Count == 10);
	}
}

void UtilityTestSuite::TestOctree()
{
	DebugOctreeData octreeData;
	DebugOctree octree(Vector3::kZero, 800.0f, &octreeData);

	struct SizeAndCount
	{
		float SizeMin;
		float SizeMax;
		u32 Count;
	};

	SizeAndCount types[]{
		{ 0.02f, 0.2f, 2000 }, // Very small objects
		{ 0.2f, 1.0f, 2000 }, // Small objects
		{ 1.0f, 5.0f, 5000 }, // Medium sized objects
		{ 5.0f, 30.0f, 4000 }, // Large objects
		{ 30.0f, 100.0f, 2000 } // Very large objects
	};

	float placementExtents = 750.0f;
	for(u32 i = 0; i < sizeof(types) / sizeof(types[0]); i++)
	{
		for(u32 j = 0; j < types[i].Count; j++)
		{
			Vector3 position(
				((rand() / (float)RAND_MAX) * 2.0f - 1.0f) * placementExtents,
				((rand() / (float)RAND_MAX) * 2.0f - 1.0f) * placementExtents,
				((rand() / (float)RAND_MAX) * 2.0f - 1.0f) * placementExtents);

			Vector3 extents(
				types[i].SizeMin + ((rand() / (float)RAND_MAX)) * (types[i].SizeMax - types[i].SizeMin) * 0.5f,
				types[i].SizeMin + ((rand() / (float)RAND_MAX)) * (types[i].SizeMax - types[i].SizeMin) * 0.5f,
				types[i].SizeMin + ((rand() / (float)RAND_MAX)) * (types[i].SizeMax - types[i].SizeMin) * 0.5f);

			DebugOctreeElement elem;
			elem.Box = AABox(position - extents, position + extents);

			u32 elemIdx = (u32)octreeData.Elements.size();
			octreeData.Elements.push_back(elem);
			octree.AddElement(elemIdx);
		}
	}

	DebugOctreeElement manualElems[3];
	manualElems[0].Box = AABox(Vector3(100.0f, 100.0f, 100.f), Vector3(110.0f, 115.0f, 110.0f));
	manualElems[1].Box = AABox(Vector3(200.0f, 100.0f, 100.f), Vector3(250.0f, 150.0f, 150.0f));
	manualElems[2].Box = AABox(Vector3(90.0f, 90.0f, 90.f), Vector3(105.0f, 105.0f, 110.0f));

	for(u32 i = 0; i < 3; i++)
	{
		u32 elemIdx = (u32)octreeData.Elements.size();
		octreeData.Elements.push_back(manualElems[i]);
		octree.AddElement(elemIdx);
	}

	AABox queryBounds = manualElems[0].Box;
	DebugOctree::AreaIntersectIterator interIter(octree, queryBounds);

	Vector<u32> overlapElements;
	while(interIter.MoveNext())
	{
		u32 element = interIter.GetElement();
		overlapElements.push_back(element);

		// Manually check for intersections
		B3D_TEST_ASSERT(octreeData.Elements[element].Box.Intersects(queryBounds));
	}

	// Ensure that all we have found all possible overlaps by manually testing all elements
	u32 elemIdx = 0;
	for(auto& entry : octreeData.Elements)
	{
		if(entry.Box.Intersects(queryBounds))
		{
			auto iterFind = std::find(overlapElements.begin(), overlapElements.end(), elemIdx);
			B3D_TEST_ASSERT(iterFind != overlapElements.end());
		}

		elemIdx++;
	}

	// Ensure nothing goes wrong during element removal
	for(auto& entry : octreeData.Elements)
		octree.RemoveElement(entry.OctreeId);
}

/** Compares searches of a bounding volume hierarchy with checking all of its elements. */
template<class SplitType>
static bool ValidateBoundingVolumeHierarchy(Vector<AABox> elementBounds)
{
	using TreeType = TBoundingVolumeHierarchy<u32, TDebugBoundingVolumeOptions<SplitType>>;

	Vector<u32> elements(elementBounds.size());
	std::iota(elements.begin(), elements.end(), 0);
	const TreeType tree(elements, &elementBounds);

	// Every element is in the tree once
	Vector<u32> treeElements = tree.GetElements();
	std::sort(treeElements.begin(), treeElements.end());
	if(treeElements != elements)
		return false;

	// Leaf nodes aren't too large, are visited in the order of their elements, and contain them
	treeElements.clear();
	typename TreeType::NodeIterator nodeIterator(tree);
	while(nodeIterator.MoveNext())
	{
		const TArrayView<const u32> nodeElements = nodeIterator.GetElements();
		if(nodeIterator.GetCurrent().IsLeaf() == nodeElements.IsEmpty() || nodeElements.Size() > 16)
			return false;

		for(const u32 elementIndex : nodeElements)
		{
			if(!nodeIterator.GetCurrent().GetBounds().Contains(elementBounds[elementIndex]))
				return false;

			treeElements.push_back(elementIndex);
		}

		nodeIterator.PushChildren();
	}

	if(treeElements != tree.GetElements())
		return false;

	// Only the root is visited if no child nodes are added
	typename TreeType::NodeIterator rootIterator(tree);
	if(rootIterator.MoveNext() != !elements.empty() || rootIterator.MoveNext())
		return false;

	// Search around some of the elements, everywhere, and outside of all elements
	Vector<AABox> searchBounds = { AABox(Vector3(-1e6f, -1e6f, -1e6f), Vector3(1e6f, 1e6f, 1e6f)), AABox(Vector3(1e6f, 0.0f, 0.0f), Vector3(2e6f, 1.0f, 1.0f)) };
	for(u64 elementIndex = 0; elementIndex < elementBounds.size(); elementIndex += 37)
		searchBounds.push_back(elementBounds[elementIndex]);

	for(const AABox& bounds : searchBounds)
	{
		Vector<u32> expectedElements;
		for(const u32 elementIndex : elements)
		{
			if(elementBounds[elementIndex].Intersects(bounds))
				expectedElements.push_back(elementIndex);
		}

		Vector<u32> foundElements;
		typename TreeType::AreaIntersectIterator areaIterator(tree, bounds);
		while(areaIterator.MoveNext())
			foundElements.push_back(areaIterator.GetElement());

		std::sort(foundElements.begin(), foundElements.end());
		if(foundElements != expectedElements)
			return false;
	}

	return true;
}

void UtilityTestSuite::TestBoundingVolumeHierarchy()
{
	const auto fnValidate = [](const Vector<AABox>& elementBounds)
	{
		return ValidateBoundingVolumeHierarchy<BoundingVolumeMedianSplit>(elementBounds) && ValidateBoundingVolumeHierarchy<BoundingVolumeSurfaceAreaSplit>(elementBounds) &&
			ValidateBoundingVolumeHierarchy<TDebugSingleElementSplit<BoundingVolumeElement>>(elementBounds) &&
			ValidateBoundingVolumeHierarchy<TDebugSingleElementSplit<BoundingVolumeElementCenter>>(elementBounds);
	};

	// Element counts around the number of elements that fit in a node, with sizes from very small to very large
	Random random(1234);
	for(const u32 elementCount : { 0u, 1u, 2u, 16u, 17u, 32u, 33u, 48u, 49u, 1000u, 5000u })
	{
		Vector<AABox> elementBounds;
		for(u32 elementIndex = 0; elementIndex < elementCount; elementIndex++)
		{
			const Vector3 center(random.GetSNorm() * 500.0f, random.GetSNorm() * 20.0f, random.GetSNorm() * 500.0f);
			const float size = std::pow(10.0f, random.GetSNorm() * 2.5f - 0.5f);
			const Vector3 extents = Vector3(random.GetUNorm(), random.GetUNorm(), random.GetUNorm()) * size;

			elementBounds.push_back(AABox(center - extents, center + extents));
		}

		B3D_TEST_ASSERT(fnValidate(elementBounds))
	}

	// All elements at the same position
	B3D_TEST_ASSERT(fnValidate(Vector<AABox>(1000, AABox(Vector3(1.0f, 2.0f, 3.0f), Vector3(2.0f, 3.0f, 4.0f)))))

	// Some elements without an end
	Vector<AABox> infiniteBounds;
	for(u32 elementIndex = 0; elementIndex < 1000; elementIndex++)
	{
		const Vector3 position(random.GetSNorm() * 500.0f, 0.0f, random.GetSNorm() * 500.0f);
		infiniteBounds.push_back(AABox(position, position + Vector3::kOne));
		if(elementIndex % 100 == 0)
			infiniteBounds.back().Maximum.X = std::numeric_limits<float>::infinity();
		if(elementIndex % 200 == 0)
			infiniteBounds.back().Minimum.X = -std::numeric_limits<float>::infinity();
	}

	infiniteBounds.push_back(AABox(Vector3(1e20f, 0.0f, 0.0f), Vector3(1e21f, 1.0f, 1.0f)));

	B3D_TEST_ASSERT(fnValidate(infiniteBounds))

	// Distances between elements grow quickly, so that there's no split with a similar number of elements in areas of a similar size
	Vector<AABox> unevenBounds;
	for(u32 elementIndex = 0; elementIndex < 2000; elementIndex++)
	{
		const Vector3 position(std::pow(1.01f, (float)elementIndex) * 0.0001f, 0.0f, 0.0f);
		unevenBounds.push_back(AABox(position, position));
	}

	B3D_TEST_ASSERT(fnValidate(unevenBounds))

	// Bounds without a surface area must not result in more nodes than needed
	Vector<AABox> lineBounds;
	for(u32 elementIndex = 0; elementIndex < 1024; elementIndex++)
		lineBounds.push_back(AABox(Vector3((float)elementIndex, 0.0f, 0.0f), Vector3((float)elementIndex, 0.0f, 0.0f)));

	Vector<u32> lineElements(lineBounds.size());
	std::iota(lineElements.begin(), lineElements.end(), 0);

	using LineTree = TBoundingVolumeHierarchy<u32, TDebugBoundingVolumeOptions<BoundingVolumeSurfaceAreaSplit>>;
	const LineTree lineTree(lineElements, &lineBounds);

	u32 leafNodeCount = 0;
	LineTree::NodeIterator lineNodeIterator(lineTree);
	while(lineNodeIterator.MoveNext())
	{
		if(lineNodeIterator.GetCurrent().IsLeaf())
			leafNodeCount++;

		lineNodeIterator.PushChildren();
	}

	B3D_TEST_ASSERT(leafNodeCount == 64)

	// Median split must separate the elements along the longest axis, no matter how they are ordered or how many have the same center
	const auto fnValidateMedianSplit = [](const Vector<float>& centers)
	{
		Vector<BoundingVolumeElementCenter> splitElements;
		for(u32 elementIndex = 0; elementIndex < (u32)centers.size(); elementIndex++)
			splitElements.push_back(BoundingVolumeElementCenter(AABox(Vector3(0.0f, 0.0f, centers[elementIndex]), Vector3(0.0f, 0.0f, centers[elementIndex])), elementIndex));

		const u32 firstChildElementCount = BoundingVolumeMedianSplit::Split(TArrayView<BoundingVolumeElementCenter>(splitElements), 16);
		if(firstChildElementCount != Math::DivideAndRoundUp(Math::DivideAndRoundUp((u32)centers.size(), 16u), 2u) * 16)
			return false;

		float firstChildMaximum = -std::numeric_limits<float>::infinity();
		float secondChildMinimum = std::numeric_limits<float>::infinity();
		Vector<bool> isElementFound(centers.size(), false);
		for(u32 elementIndex = 0; elementIndex < (u32)splitElements.size(); elementIndex++)
		{
			const BoundingVolumeElementCenter& element = splitElements[elementIndex];
			if(isElementFound[element.ElementIndex] || element.Center.Z != centers[element.ElementIndex])
				return false;

			isElementFound[element.ElementIndex] = true;
			if(elementIndex < firstChildElementCount)
				firstChildMaximum = Math::Max(firstChildMaximum, element.Center.Z);
			else
				secondChildMinimum = Math::Min(secondChildMinimum, element.Center.Z);
		}

		return firstChildMaximum <= secondChildMinimum;
	};

	for(const u32 elementCount : { 17u, 128u, 129u, 200u, 1000u, 20000u })
	{
		Vector<float> randomCenters, fewDifferentCenters, mostlyEqualCenters, ascendingCenters, descendingCenters, repeatingCenters;
		for(u32 elementIndex = 0; elementIndex < elementCount; elementIndex++)
		{
			randomCenters.push_back(random.GetSNorm());
			fewDifferentCenters.push_back((float)(random.Get() % 3));
			mostlyEqualCenters.push_back(random.Get() % 50 == 0 ? random.GetSNorm() : 0.5f);
			ascendingCenters.push_back((float)elementIndex);
			descendingCenters.push_back(-(float)elementIndex);
			repeatingCenters.push_back((float)(elementIndex % (elementCount / 16)));
		}

		B3D_TEST_ASSERT(fnValidateMedianSplit(randomCenters))
		B3D_TEST_ASSERT(fnValidateMedianSplit(fewDifferentCenters))
		B3D_TEST_ASSERT(fnValidateMedianSplit(mostlyEqualCenters))
		B3D_TEST_ASSERT(fnValidateMedianSplit(ascendingCenters))
		B3D_TEST_ASSERT(fnValidateMedianSplit(descendingCenters))
		B3D_TEST_ASSERT(fnValidateMedianSplit(repeatingCenters))
	}
}

void UtilityTestSuite::TestInlineArray()
{
	struct SomeElem
	{
		int A = 10;
		int B = 0;
	};

	// Make sure initial construction works
	TInlineArray<SomeElem, 4> v(4);
	B3D_TEST_ASSERT(v.size() == 4);
	B3D_TEST_ASSERT(v.capacity() == 4);
	B3D_TEST_ASSERT(v[0].A == 10);
	B3D_TEST_ASSERT(v[3].A == 10);
	B3D_TEST_ASSERT(v[3].B == 0);

	// Making the vector dynamic
	v.Add({ 3, 4 });
	B3D_TEST_ASSERT(v.size() == 5);
	B3D_TEST_ASSERT(v[0].A == 10);
	B3D_TEST_ASSERT(v[3].A == 10);
	B3D_TEST_ASSERT(v[3].B == 0);
	B3D_TEST_ASSERT(v[4].A == 3);
	B3D_TEST_ASSERT(v[4].B == 4);

	// Make a copy
	TInlineArray<SomeElem, 4> v2 = v;
	B3D_TEST_ASSERT(v2.size() == 5);
	B3D_TEST_ASSERT(v2[0].A == 10);
	B3D_TEST_ASSERT(v2[3].A == 10);
	B3D_TEST_ASSERT(v2[3].B == 0);
	B3D_TEST_ASSERT(v2[4].A == 3);
	B3D_TEST_ASSERT(v2[4].B == 4);

	// Pop an element
	v2.Pop();
	B3D_TEST_ASSERT(v2.size() == 4);
	B3D_TEST_ASSERT(v2[0].A == 10);
	B3D_TEST_ASSERT(v2[3].A == 10);
	B3D_TEST_ASSERT(v2[3].B == 0);

	// Make a static only copy
	TInlineArray<SomeElem, 4> v3 = v2;
	B3D_TEST_ASSERT(v3.size() == 4);
	B3D_TEST_ASSERT(v3.capacity() == 4);
	B3D_TEST_ASSERT(v3[0].A == 10);
	B3D_TEST_ASSERT(v3[3].A == 10);
	B3D_TEST_ASSERT(v3[3].B == 0);

	// Remove an element
	v.Remove(2);
	B3D_TEST_ASSERT(v.size() == 4);
	B3D_TEST_ASSERT(v[0].A == 10);
	B3D_TEST_ASSERT(v[2].A == 10);
	B3D_TEST_ASSERT(v[3].A == 3);
	B3D_TEST_ASSERT(v[3].B == 4);

	// Move a static vector
	TInlineArray<SomeElem, 4> v4 = std::move(v3);
	B3D_TEST_ASSERT(v3.size() == 0);
	B3D_TEST_ASSERT(v4.size() == 4);
	B3D_TEST_ASSERT(v4.capacity() == 4);
	B3D_TEST_ASSERT(v4[0].A == 10);
	B3D_TEST_ASSERT(v4[3].A == 10);
	B3D_TEST_ASSERT(v4[3].B == 0);

	// Move a dynamic vector
	TInlineArray<SomeElem, 4> v5 = std::move(v2);
	B3D_TEST_ASSERT(v2.size() == 0);
	B3D_TEST_ASSERT(v5.size() == 4);
	B3D_TEST_ASSERT(v5[0].A == 10);
	B3D_TEST_ASSERT(v5[3].A == 10);
	B3D_TEST_ASSERT(v5[3].B == 0);

	// Move a dynamic vector into a dynamic vector
	v.Add({ 33, 44 });
	TInlineArray<SomeElem, 4> v6 = std::move(v);
	B3D_TEST_ASSERT(v.size() == 0);
	B3D_TEST_ASSERT(v6.size() == 5);
	B3D_TEST_ASSERT(v6[0].A == 10);
	B3D_TEST_ASSERT(v6[3].A == 3);
	B3D_TEST_ASSERT(v6[3].B == 4);
	B3D_TEST_ASSERT(v6[4].A == 33);
	B3D_TEST_ASSERT(v6[4].B == 44);
}

void UtilityTestSuite::TestArray()
{
	struct SomeElem
	{
		int A = 10;
		int B = 0;
	};

	// Make sure initial construction works
	TArray<SomeElem> v(4);
	B3D_TEST_ASSERT(v.Size() == 4);
	B3D_TEST_ASSERT(v.Capacity() == 4);
	B3D_TEST_ASSERT(v[0].A == 10);
	B3D_TEST_ASSERT(v[3].A == 10);
	B3D_TEST_ASSERT(v[3].B == 0);

	// Add an element
	v.Add({ 3, 4 });
	B3D_TEST_ASSERT(v.Size() == 5);
	B3D_TEST_ASSERT(v[0].A == 10);
	B3D_TEST_ASSERT(v[3].A == 10);
	B3D_TEST_ASSERT(v[3].B == 0);
	B3D_TEST_ASSERT(v[4].A == 3);
	B3D_TEST_ASSERT(v[4].B == 4);

	// Make a copy
	TArray<SomeElem> v2 = v;
	B3D_TEST_ASSERT(v2.Size() == 5);
	B3D_TEST_ASSERT(v2[0].A == 10);
	B3D_TEST_ASSERT(v2[3].A == 10);
	B3D_TEST_ASSERT(v2[3].B == 0);
	B3D_TEST_ASSERT(v2[4].A == 3);
	B3D_TEST_ASSERT(v2[4].B == 4);

	// Pop an element
	v2.Pop();
	B3D_TEST_ASSERT(v2.Size() == 4);
	B3D_TEST_ASSERT(v2[0].A == 10);
	B3D_TEST_ASSERT(v2[3].A == 10);
	B3D_TEST_ASSERT(v2[3].B == 0);

	// Remove an element
	v.Remove(2);
	B3D_TEST_ASSERT(v.Size() == 4);
	B3D_TEST_ASSERT(v[0].A == 10);
	B3D_TEST_ASSERT(v[2].A == 10);
	B3D_TEST_ASSERT(v[3].A == 3);
	B3D_TEST_ASSERT(v[3].B == 4);

	// Insert an element
	v.Insert(v.begin() + 2, { 99, 100 });
	B3D_TEST_ASSERT(v.Size() == 5);
	B3D_TEST_ASSERT(v[0].A == 10);
	B3D_TEST_ASSERT(v[2].A == 99);
	B3D_TEST_ASSERT(v[3].A == 10);
	B3D_TEST_ASSERT(v[4].A == 3);
	B3D_TEST_ASSERT(v[4].B == 4);

	// Insert a list
	v.Insert(v.begin() + 1, { { 55, 100 }, { 56, 100 }, { 57, 100 } });
	B3D_TEST_ASSERT(v.Size() == 8);
	B3D_TEST_ASSERT(v[0].A == 10);
	B3D_TEST_ASSERT(v[1].A == 55);
	B3D_TEST_ASSERT(v[2].A == 56);
	B3D_TEST_ASSERT(v[3].A == 57);
	B3D_TEST_ASSERT(v[4].A == 10);
	B3D_TEST_ASSERT(v[5].A == 99);
	B3D_TEST_ASSERT(v[6].A == 10);
	B3D_TEST_ASSERT(v[7].A == 3);
	B3D_TEST_ASSERT(v[7].B == 4);

	// Erase a range of elements
	v.Erase(v.begin() + 2, v.begin() + 5);
	B3D_TEST_ASSERT(v.Size() == 5);
	B3D_TEST_ASSERT(v[0].A == 10);
	B3D_TEST_ASSERT(v[1].A == 55);
	B3D_TEST_ASSERT(v[2].A == 99);
	B3D_TEST_ASSERT(v[3].A == 10);
	B3D_TEST_ASSERT(v[4].A == 3);
	B3D_TEST_ASSERT(v[4].B == 4);

	// Insert a range
	v.Insert(v.begin() + 1, v2.begin() + 1, v2.begin() + 3);
	B3D_TEST_ASSERT(v.Size() == 7);
	B3D_TEST_ASSERT(v[0].A == 10);
	B3D_TEST_ASSERT(v[1].A == 10);
	B3D_TEST_ASSERT(v[2].A == 10);
	B3D_TEST_ASSERT(v[3].A == 55);
	B3D_TEST_ASSERT(v[4].A == 99);
	B3D_TEST_ASSERT(v[5].A == 10);
	B3D_TEST_ASSERT(v[6].A == 3);
	B3D_TEST_ASSERT(v[6].B == 4);

	// Shrink capacity
	//v.Shrink();
	//B3D_TEST_ASSERT(v.Size() == v.Capacity());
	//B3D_TEST_ASSERT(v[0].A == 10);
	//B3D_TEST_ASSERT(v[1].A == 10);
	//B3D_TEST_ASSERT(v[2].A == 10);
	//B3D_TEST_ASSERT(v[3].A == 55);
	//B3D_TEST_ASSERT(v[4].A == 99);
	//B3D_TEST_ASSERT(v[5].A == 10);
	//B3D_TEST_ASSERT(v[6].A == 3);
	//B3D_TEST_ASSERT(v[6].B == 4);

	// Move it
	TArray<SomeElem> v3 = std::move(v2);
	B3D_TEST_ASSERT(v2.Size() == 0);
	B3D_TEST_ASSERT(v3.Size() == 4);
	B3D_TEST_ASSERT(v3[0].A == 10);
	B3D_TEST_ASSERT(v3[3].A == 10);
	B3D_TEST_ASSERT(v3[3].B == 0);
}

void UtilityTestSuite::TestArrayEraseLifetimes()
{
	// Range erase must destroy the moved-from leftovers past the new end, and leave every remaining element live
	ArrayLifetimeProbe::sInvalidUseCount = 0;
	{
		TArray<ArrayLifetimeProbe> probes;
		probes.Reserve(7);
		for(i32 value = 0; value < 7; value++)
			probes.EmplaceBack(value);

		auto fnCheckProbes = [this, &probes](std::initializer_list<i32> expectedValues)
		{
			B3D_TEST_ASSERT(probes.Size() == expectedValues.size());
			B3D_TEST_ASSERT(ArrayLifetimeProbe::GetLiveProbes().size() == expectedValues.size());

			u64 elementIndex = 0;
			for(i32 expectedValue : expectedValues)
			{
				B3D_TEST_ASSERT(ArrayLifetimeProbe::IsLive(probes[elementIndex]));
				B3D_TEST_ASSERT(probes[elementIndex].Value == expectedValue);
				elementIndex++;
			}
		};

		// Erase a middle range
		auto iterNext = probes.Erase(probes.begin() + 2, probes.begin() + 4);
		B3D_TEST_ASSERT(iterNext == probes.begin() + 2);
		fnCheckProbes({ 0, 1, 4, 5, 6 });

		// Erase a leading range
		iterNext = probes.Erase(probes.begin(), probes.begin() + 2);
		B3D_TEST_ASSERT(iterNext == probes.begin());
		fnCheckProbes({ 4, 5, 6 });

		// Erase an empty range
		iterNext = probes.Erase(probes.begin() + 1, probes.begin() + 1);
		B3D_TEST_ASSERT(iterNext == probes.begin() + 1);
		fnCheckProbes({ 4, 5, 6 });

		// Erase a trailing range
		iterNext = probes.Erase(probes.begin() + 1, probes.end());
		B3D_TEST_ASSERT(iterNext == probes.end());
		fnCheckProbes({ 4 });

		// Erase a single element
		probes.Add(ArrayLifetimeProbe(7));
		probes.Add(ArrayLifetimeProbe(8));
		probes.Erase(probes.begin());
		fnCheckProbes({ 7, 8 });
	}

	B3D_TEST_ASSERT(ArrayLifetimeProbe::GetLiveProbes().empty());
	B3D_TEST_ASSERT(ArrayLifetimeProbe::sInvalidUseCount == 0);

	// Strings longer than the small-string buffer own heap memory, so a destroyed element shows up as wrong contents
	{
		TArray<String> strings;
		for(u32 stringIndex = 0; stringIndex < 6; stringIndex++)
			strings.Add("Long array element string number " + ToString(stringIndex));

		strings.Erase(strings.begin() + 1, strings.begin() + 3);
		B3D_TEST_ASSERT(strings.Size() == 4);
		B3D_TEST_ASSERT(strings[0] == "Long array element string number 0");
		B3D_TEST_ASSERT(strings[1] == "Long array element string number 3");
		B3D_TEST_ASSERT(strings[2] == "Long array element string number 4");
		B3D_TEST_ASSERT(strings[3] == "Long array element string number 5");

		strings.Erase(strings.begin(), strings.begin() + 2);
		B3D_TEST_ASSERT(strings.Size() == 2);
		B3D_TEST_ASSERT(strings[0] == "Long array element string number 4");
		B3D_TEST_ASSERT(strings[1] == "Long array element string number 5");
	}

	// Shared pointer reference counts reveal both destroyed live elements and leaked moved-from elements
	{
		TArray<TShared<i32>> owners;
		for(i32 value = 0; value < 5; value++)
			owners.Add(B3DMakeShared<i32>(value));

		{
			TArray<TShared<i32>> references = owners;
			references.Erase(references.begin(), references.begin() + 2);
			B3D_TEST_ASSERT(references.Size() == 3);
			B3D_TEST_ASSERT(references[0] == owners[2]);
			B3D_TEST_ASSERT(references[1] == owners[3]);
			B3D_TEST_ASSERT(references[2] == owners[4]);

			B3D_TEST_ASSERT(owners[0].use_count() == 1);
			B3D_TEST_ASSERT(owners[1].use_count() == 1);
			B3D_TEST_ASSERT(owners[2].use_count() == 2);
			B3D_TEST_ASSERT(owners[3].use_count() == 2);
			B3D_TEST_ASSERT(owners[4].use_count() == 2);
		}

		for(const TShared<i32>& owner : owners)
			B3D_TEST_ASSERT(owner.use_count() == 1);
	}
}

void UtilityTestSuite::TestComplex()
{
	// Use a tolerance for floating point comparisons to handle precision differences across build configurations
	constexpr float kTolerance = 0.01f;

	Complex<float> c(10.0, 4.0);
	B3D_TEST_ASSERT(c.Real() == 10.0);
	B3D_TEST_ASSERT(c.Imag() == 4.0);

	Complex<float> c2(15.0, 5.0);
	B3D_TEST_ASSERT(c2.Real() == 15.0);
	B3D_TEST_ASSERT(c2.Imag() == 5.0);

	Complex<float> c3 = c + c2;
	B3D_TEST_ASSERT(c3.Real() == 25.0);
	B3D_TEST_ASSERT(c3.Imag() == 9.0);

	Complex<float> c4 = c - c2;
	B3D_TEST_ASSERT(c4.Real() == -5.0);
	B3D_TEST_ASSERT(c4.Imag() == -1.0);

	Complex<float> c5 = c * c2;
	B3D_TEST_ASSERT(c5.Real() == 130.0);
	B3D_TEST_ASSERT(c5.Imag() == 110.0);

	Complex<float> c6 = c / c2;
	B3D_TEST_ASSERT(Math::ApproxEquals(c6.Real(), 0.68f, kTolerance));
	B3D_TEST_ASSERT(Math::ApproxEquals(c6.Imag(), 0.04f, kTolerance));

	B3D_TEST_ASSERT(Math::ApproxEquals(Complex<float>::Abs(c), 10.7703295f, kTolerance));
	B3D_TEST_ASSERT(Math::ApproxEquals(Complex<float>::Arg(c), 0.380506366f, kTolerance));
	B3D_TEST_ASSERT(Complex<float>::Norm(c) == 116);

	Complex<float> c7 = Complex<float>::Conj(c);
	B3D_TEST_ASSERT(c7.Real() == 10);
	B3D_TEST_ASSERT(c7.Imag() == -4);
	c7 = 0;

	c7 = Complex<float>::Polar(2.0, 0.5);
	B3D_TEST_ASSERT(Math::ApproxEquals(c7.Real(), 1.75516510f, kTolerance));
	B3D_TEST_ASSERT(Math::ApproxEquals(c7.Imag(), 0.958851099f, kTolerance));
	c7 = 0;

	c7 = Complex<float>::Cos(c);
	B3D_TEST_ASSERT(Math::ApproxEquals(c7.Real(), -22.9135609f, kTolerance));
	B3D_TEST_ASSERT(Math::ApproxEquals(c7.Imag(), 14.8462915f, kTolerance));
	c7 = 0;

	c7 = Complex<float>::Cosh(c);
	B3D_TEST_ASSERT(Math::ApproxEquals(c7.Real(), -7198.72949f, kTolerance));
	B3D_TEST_ASSERT(Math::ApproxEquals(c7.Imag(), -8334.84180f, kTolerance));
	c7 = 0;

	c7 = Complex<float>::Exp(c);
	B3D_TEST_ASSERT(Math::ApproxEquals(c7.Real(), -14397.4580f, kTolerance));
	B3D_TEST_ASSERT(Math::ApproxEquals(c7.Imag(), -16669.6836f, kTolerance));
	c7 = 0;

	c7 = Complex<float>::Log(c);
	B3D_TEST_ASSERT(Math::ApproxEquals(c7.Real(), 2.37679505f, kTolerance));
	B3D_TEST_ASSERT(Math::ApproxEquals(c7.Imag(), 0.380506366f, kTolerance));
	c7 = 0;

	c7 = Complex<float>::Pow(c, 2.0);
	B3D_TEST_ASSERT(Math::ApproxEquals(c7.Real(), 84.0000000f, kTolerance));
	B3D_TEST_ASSERT(Math::ApproxEquals(c7.Imag(), 80.0f, kTolerance));
	c7 = 0;

	c7 = Complex<float>::Sin(c);
	B3D_TEST_ASSERT(Math::ApproxEquals(c7.Real(), -14.8562555f, kTolerance));
	B3D_TEST_ASSERT(Math::ApproxEquals(c7.Imag(), -22.8981915f, kTolerance));
	c7 = 0;

	c7 = Complex<float>::Sinh(c);
	B3D_TEST_ASSERT(Math::ApproxEquals(c7.Real(), -7198.72900f, kTolerance));
	B3D_TEST_ASSERT(Math::ApproxEquals(c7.Imag(), -8334.84277f, kTolerance));
	c7 = 0;

	c7 = Complex<float>::Sqrt(c);
	B3D_TEST_ASSERT(Math::ApproxEquals(c7.Real(), 3.22260213f, kTolerance));
	B3D_TEST_ASSERT(Math::ApproxEquals(c7.Imag(), 0.620616496f, kTolerance));
	c7 = 0;
}

void UtilityTestSuite::TestMinHeap()
{
	struct SomeElem
	{
		int A;
		int B;
	};

	MinHeap<SomeElem, int> m;
	m.Resize(8);
	B3D_TEST_ASSERT(m.Valid() == true);

	SomeElem elements;
	elements.A = 4;
	elements.B = 5;

	m.Insert(elements, 10);
	B3D_TEST_ASSERT(m[0].Key.A == 4);
	B3D_TEST_ASSERT(m[0].Key.B == 5);
	B3D_TEST_ASSERT(m[0].Value == 10);
	B3D_TEST_ASSERT(m.Size() == 1);

	int v = 11;
	m.Insert(elements, v);
	B3D_TEST_ASSERT(m[1].Key.A == 4);
	B3D_TEST_ASSERT(m[1].Key.B == 5);
	B3D_TEST_ASSERT(m[1].Value == 11);
	B3D_TEST_ASSERT(m.Size() == 2);

	SomeElem minKey;
	int minValue;

	m.Minimum(minKey, minValue);
	B3D_TEST_ASSERT(minKey.A == 4);
	B3D_TEST_ASSERT(minKey.B == 5);
	B3D_TEST_ASSERT(minValue == 10);

	m.Erase(elements, v);
	B3D_TEST_ASSERT(m.Size() == 1);
}

void UtilityTestSuite::TestQuadtree()
{
	DebugQuadtreeData quadtreeData;
	DebugQuadtree quadtree(Vector2(0, 0), 800.0f, &quadtreeData);

	struct SizeAndCount
	{
		float SizeMin;
		float SizeMax;
		u32 Count;
	};

	SizeAndCount types[]{
		{ 0.02f, 0.2f, 2000 }, // Very small objects
		{ 0.2f, 1.0f, 2000 }, // Small objects
		{ 1.0f, 5.0f, 5000 }, // Medium sized objects
		{ 5.0f, 30.0f, 4000 }, // Large objects
		{ 30.0f, 100.0f, 2000 } // Very large objects
	};

	float placementExtents = 750.0f;
	for(u32 i = 0; i < sizeof(types) / sizeof(types[0]); i++)
	{
		for(u32 j = 0; j < types[i].Count; j++)
		{
			Size2 extents(
				types[i].SizeMin + ((rand() / (float)RAND_MAX)) * (types[i].SizeMax - types[i].SizeMin) * 0.5f,
				types[i].SizeMin + ((rand() / (float)RAND_MAX)) * (types[i].SizeMax - types[i].SizeMin) * 0.5f);

			Vector2 position(
				((rand() / (float)RAND_MAX) * 2.0f - 1.0f) * placementExtents - extents.Width,
				((rand() / (float)RAND_MAX) * 2.0f - 1.0f) * placementExtents - extents.Height);

			DebugQuadtreeElement elem;
			elem.Box = Area2(position, extents * 2.0f);

			u32 elemIdx = (u32)quadtreeData.Elements.size();
			quadtreeData.Elements.push_back(elem);
			quadtree.AddElement(elemIdx);
		}
	}

	DebugQuadtreeElement manualElems[3];
	manualElems[0].Box = Area2(Vector2(100.0f, 100.0f), Size2(110.0f, 115.0f));
	manualElems[1].Box = Area2(Vector2(200.0f, 100.0f), Size2(250.0f, 150.0f));
	manualElems[2].Box = Area2(Vector2(90.0f, 90.0f), Size2(105.0f, 105.0f));

	for(u32 i = 0; i < 3; i++)
	{
		u32 elemIdx = (u32)quadtreeData.Elements.size();
		quadtreeData.Elements.push_back(manualElems[i]);
		quadtree.AddElement(elemIdx);
	}

	Area2 queryBounds = manualElems[0].Box;
	DebugQuadtree::AreaIntersectIterator interIter(quadtree, queryBounds);

	Vector<u32> overlapElements;
	while(interIter.MoveNext())
	{
		u32 element = interIter.GetElement();
		overlapElements.push_back(element);

		// Manually check for intersections
		B3D_ASSERT(quadtreeData.Elements[element].Box.Overlaps(queryBounds));
	}

	// Ensure that all we have found all possible overlaps by manually testing all elements
	u32 elemIdx = 0;
	for(auto& entry : quadtreeData.Elements)
	{
		if(entry.Box.Overlaps(queryBounds))
		{
			auto iterFind = std::find(overlapElements.begin(), overlapElements.end(), elemIdx);
			B3D_ASSERT(iterFind != overlapElements.end());
		}

		elemIdx++;
	}

	// Ensure nothing goes wrong during element removal
	for(auto& entry : quadtreeData.Elements)
		quadtree.RemoveElement(entry.QuadtreeId);
}

void UtilityTestSuite::TestVarInt()
{
	u32 u0 = 0;
	u32 u1 = 127;
	u32 u2 = 255;
	u32 u3 = 123456;

	i32 i0 = 0;
	i32 i1 = 127;
	i32 i2 = -1;
	i32 i3 = -123456;
	i32 i4 = 123456;

	u8 output[50];

	u32 writeIdx = Bitwise::EncodeVarInt(u0, output);
	B3D_TEST_ASSERT(writeIdx == 1);

	writeIdx += Bitwise::EncodeVarInt(u1, output + writeIdx);
	B3D_TEST_ASSERT(writeIdx == 2);

	writeIdx += Bitwise::EncodeVarInt(u2, output + writeIdx);
	B3D_TEST_ASSERT(writeIdx == 4);

	writeIdx += Bitwise::EncodeVarInt(u3, output + writeIdx);

	writeIdx += Bitwise::EncodeVarInt(i0, output + writeIdx);
	writeIdx += Bitwise::EncodeVarInt(i1, output + writeIdx);
	writeIdx += Bitwise::EncodeVarInt(i2, output + writeIdx);
	writeIdx += Bitwise::EncodeVarInt(i3, output + writeIdx);
	writeIdx += Bitwise::EncodeVarInt(i4, output + writeIdx);

	u32 readIdx = 0;
	u32 uv;
	readIdx += Bitwise::DecodeVarInt(uv, output + readIdx, writeIdx - readIdx);
	B3D_TEST_ASSERT(uv == u0);
	B3D_TEST_ASSERT(writeIdx > readIdx);

	readIdx += Bitwise::DecodeVarInt(uv, output + readIdx, writeIdx - readIdx);
	B3D_TEST_ASSERT(uv == u1);
	B3D_TEST_ASSERT(writeIdx > readIdx);

	readIdx += Bitwise::DecodeVarInt(uv, output + readIdx, writeIdx - readIdx);
	B3D_TEST_ASSERT(uv == u2);
	B3D_TEST_ASSERT(writeIdx > readIdx);

	readIdx += Bitwise::DecodeVarInt(uv, output + readIdx, writeIdx - readIdx);
	B3D_TEST_ASSERT(uv == u3);
	B3D_TEST_ASSERT(writeIdx > readIdx);

	i32 iv;
	readIdx += Bitwise::DecodeVarInt(iv, output + readIdx, writeIdx - readIdx);
	B3D_TEST_ASSERT(iv == i0);
	B3D_TEST_ASSERT(writeIdx > readIdx);

	readIdx += Bitwise::DecodeVarInt(iv, output + readIdx, writeIdx - readIdx);
	B3D_TEST_ASSERT(iv == i1);
	B3D_TEST_ASSERT(writeIdx > readIdx);

	readIdx += Bitwise::DecodeVarInt(iv, output + readIdx, writeIdx - readIdx);
	B3D_TEST_ASSERT(iv == i2);
	B3D_TEST_ASSERT(writeIdx > readIdx);

	readIdx += Bitwise::DecodeVarInt(iv, output + readIdx, writeIdx - readIdx);
	B3D_TEST_ASSERT(iv == i3);
	B3D_TEST_ASSERT(writeIdx > readIdx);

	readIdx += Bitwise::DecodeVarInt(iv, output + readIdx, writeIdx - readIdx);
	B3D_TEST_ASSERT(iv == i4);
	B3D_TEST_ASSERT(writeIdx == readIdx);
}

void UtilityTestSuite::TestIsNaN()
{
	B3D_TEST_ASSERT(Math::IsNaN(std::numeric_limits<float>::quiet_NaN()))
	B3D_TEST_ASSERT(Math::IsNaN(-std::numeric_limits<float>::quiet_NaN()))
	B3D_TEST_ASSERT(Math::IsNaN(std::numeric_limits<double>::quiet_NaN()))
	B3D_TEST_ASSERT(Vector3(0.0f, std::numeric_limits<float>::quiet_NaN(), 0.0f).IsNaN())

	for(const float value : { 0.0f, -0.0f, 1.0f, -1.0f, std::numeric_limits<float>::max(), std::numeric_limits<float>::denorm_min(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity() })
	{
		B3D_TEST_ASSERT(!Math::IsNaN(value))
		B3D_TEST_ASSERT(!Math::IsNaN((double)value))
	}
}

void UtilityTestSuite::TestFloorAndCeilToInt()
{
	// Large numbers have few bits left for the fraction, so adding to them before the conversion can round them to the next integer
	const float values[] = { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f, 1.0000001f, 2.0f, 3.0f, 99.999f, 1000.0f, 1000.5f, 8191.0f, 100000.0f, 100000.25f, 8388607.5f, 16777216.0f, 1000000000.0f };
	for(const float value : values)
	{
		B3D_TEST_ASSERT(Math::FloorToInt(value) == (i32)std::floor(value))
		B3D_TEST_ASSERT(Math::FloorToInt(-value) == (i32)std::floor(-value))
		B3D_TEST_ASSERT(Math::CeilToInt(value) == (i32)std::ceil(value))
		B3D_TEST_ASSERT(Math::CeilToInt(-value) == (i32)std::ceil(-value))
		B3D_TEST_ASSERT(Math::CeilToPosInt(value) == (u32)std::ceil(value))
	}

	B3D_TEST_ASSERT(Math::FloorToInt(-3.0) == -3)
	B3D_TEST_ASSERT(Math::FloorToInt(-3.000000001) == -4)
}

void UtilityTestSuite::TestNormalizedIntegerConversion()
{
	for(const u32 bits : { 1u, 5u, 8u, 10u, 16u })
	{
		const u32 maximumValue = (1u << bits) - 1;

		bool unormRoundTrips = true;
		bool snormRoundTrips = true;
		for(u32 value = 0; value <= maximumValue; value++)
		{
			unormRoundTrips &= Bitwise::UnormToUint(Bitwise::UintToUnorm(value, bits), bits) == value;
			snormRoundTrips &= Bitwise::SnormToUint(Bitwise::UintToSnorm(value, bits), bits) == value;
		}

		B3D_TEST_ASSERT(unormRoundTrips)
		B3D_TEST_ASSERT(snormRoundTrips)
	}

	bool templateUnormRoundTrips = true;
	for(u32 value = 0; value <= 255; value++)
		templateUnormRoundTrips &= Bitwise::UnormToUint<8>(Bitwise::UintToUnorm<8>(value)) == value;

	B3D_TEST_ASSERT(templateUnormRoundTrips)

	// Floats just below 1 convert to the largest value, not past it
	B3D_TEST_ASSERT(Bitwise::UnormToUint(0.999f, 8) == 255)
	B3D_TEST_ASSERT(Bitwise::UnormToUint<8>(0.999f) == 255)
	B3D_TEST_ASSERT(Bitwise::UnormToUint<16>(0.999999f) == 65535)

	// Signed values use the bit count they are given
	B3D_TEST_ASSERT(Bitwise::UintToSnorm(0, 16) == -1.0f && Bitwise::UintToSnorm(65535, 16) == 1.0f)
}

void UtilityTestSuite::TestBitStream()
{
	uint32_t v0 = 12345;
	bool v1 = true;
	uint32_t v2 = 67890;
	bool v3 = true;
	bool v4 = false;
	uint32_t v5 = 987;
	String v6 = "Some test string";
	int32_t v7 = -777;
	uint64_t v8 = 1919191919191919ULL;
	float v9 = 0.3333f;
	float v10 = 10.54321f;

	uint64_t v11 = 5555555555ULL;

	Bitstream bs;

	bs.Write(v0); // 0  - 32
	bs.Write(v1); // 32 - 33
	bs.Write(v2); // 33 - 65
	bs.Write(v3); // 65 - 66
	bs.Write(v4); // 66 - 67

	bs.WriteBits((uint8_t*)&v5, 10); // 67 - 77
	bs.Write(v6); // 77 - 213
	bs.WriteVarInt(v7); // 213 - 229
	bs.WriteVarIntDelta(v7, 0); // 229 - 246
	bs.WriteVarInt(v8); // 246 - 310
	bs.WriteVarIntDelta(v8, v8); // 310 - 311
	bs.WriteNorm(v9); // 311 - 327
	bs.WriteRange(v10, 5.0f, 15.0f); // 327 - 343
	bs.WriteRange(v5, 500U, 1000U); // 343 - 352

	bs.Align(); // 352
	bs.Write(v11); // 352 - 416

	B3D_TEST_ASSERT(bs.Size() == 416);

	uint32_t uv;
	uint64_t ulv;
	int32_t iv;
	bool bv;
	float fv;
	String sv;

	bs.Seek(0);
	bs.Read(uv);
	B3D_TEST_ASSERT(uv == v0);

	bs.Read(bv);
	B3D_TEST_ASSERT(bv == v1);

	bs.Read(uv);
	B3D_TEST_ASSERT(uv == v2);

	bs.Read(bv);
	B3D_TEST_ASSERT(bv == v3);

	bs.Read(bv);
	B3D_TEST_ASSERT(bv == v4);

	uv = 0;
	bs.ReadBits((uint8_t*)&uv, 10);
	B3D_TEST_ASSERT(uv == v5);

	bs.Read(sv);
	B3D_TEST_ASSERT(sv == v6);

	bs.ReadVarInt(iv);
	B3D_TEST_ASSERT(iv == v7);

	bs.ReadVarIntDelta(iv, 0);
	B3D_TEST_ASSERT(iv == v7);

	bs.ReadVarInt(ulv);
	B3D_TEST_ASSERT(ulv == v8);

	bs.ReadVarIntDelta(v8, v8);
	B3D_TEST_ASSERT(ulv == v8);

	bs.ReadNorm(fv);
	B3D_TEST_ASSERT(Math::ApproxEquals(fv, v9, 0.01f));

	bs.ReadRange(fv, 5.0f, 15.0f);
	B3D_TEST_ASSERT(Math::ApproxEquals(fv, v10, 0.01f));

	bs.ReadRange(uv, 500U, 1000U);
	B3D_TEST_ASSERT(uv == v5);

	bs.Align();
	bs.Read(ulv);
	B3D_TEST_ASSERT(ulv == v11);
}

void UtilityTestSuite::TestBitStreamAlignment()
{
	static constexpr u32 kBufferByteCount = 16;

	u8 value = 0xAB;

	// Larger than the capacity
	{
		Bitstream bitstream(kBufferByteCount);
		bitstream.Write(true);
		B3D_TEST_ASSERT(bitstream.Align(4096) == 4096 * 8 - 1)
		B3D_TEST_ASSERT(bitstream.Tell() == 4096 * 8)

		bitstream.WriteBytes(value);
		bitstream.Seek(0);
		bitstream.Align(4096);
		B3D_TEST_ASSERT(bitstream.Tell() == 0)

		u8 readValue = 0;
		bitstream.Seek(4096 * 8);
		bitstream.ReadBytes(readValue);
		B3D_TEST_ASSERT(readValue == value)
	}

	// The buffer starts again at 0 on each flush, while positions are relative to the data stream
	const TShared<MemoryDataStream> dataStream = B3DMakeShared<MemoryDataStream>();
	{
		Bitstream buffer;
		BufferedBitstreamWriter writer(&buffer, dataStream, kBufferByteCount, kBufferByteCount);

		writer.WriteBytes(value); // 0 - 1
		writer.Flush(true);
		B3D_TEST_ASSERT(writer.Tell() == 8)

		writer.WriteBytes(value); // 1 - 2
		writer.Align(512); // 2 - 512
		B3D_TEST_ASSERT(writer.Tell() == 512 * 8)

		writer.WriteBytes(value); // 512 - 513
		writer.Flush(true);
		B3D_TEST_ASSERT(writer.CalculatePaddingByteCount(1) == 0)
		B3D_TEST_ASSERT(writer.CalculatePaddingByteCount(4096) == 4096 - 513)

		writer.SkipBytes(600); // 513 - 1113
		B3D_TEST_ASSERT(writer.Tell() == 1113 * 8)
		B3D_TEST_ASSERT(writer.CalculatePaddingByteCount(4096) == 4096 - 1113)
		writer.Seek(513 * 8);
		B3D_TEST_ASSERT(writer.Tell() == 513 * 8)

		writer.WritePadding(4096 - 513); // 513 - 4096
		B3D_TEST_ASSERT(writer.Tell() == 4096 * 8)
		B3D_TEST_ASSERT(writer.CalculatePaddingByteCount(4096) == 0)

		writer.WriteBytes(value); // 4096 - 4097
		writer.Flush(true);
	}

	B3D_TEST_ASSERT(dataStream->Size() == 4097)
	B3D_TEST_ASSERT(std::all_of(dataStream->Data() + 513, dataStream->Data() + 4096, [](u8 byte) { return byte == 0; }))

	{
		dataStream->Seek(0);

		Bitstream buffer;
		BufferedBitstreamReader reader(&buffer, dataStream, dataStream->Size(), kBufferByteCount, kBufferByteCount);
		reader.SkipBytes(1);

		for(const u32 alignment : { 1, 512, 4096 })
		{
			reader.Align(alignment);
			B3D_TEST_ASSERT(reader.Tell() == (alignment * 8))

			u8 readValue = 0;
			reader.ReadBytes(readValue);
			B3D_TEST_ASSERT(readValue == value)
		}
	}
}

void UtilityTestSuite::TestRTTIIterator()
{
	Vector<int> values = { 5, 10, 33, 24, 16 };

	TRTTIIterator<Vector<int>, true> rttiVectorIterator(values);
	B3D_TEST_ASSERT(rttiVectorIterator.SupportsSeekToIndex());
	B3D_TEST_ASSERT(!rttiVectorIterator.SupportsSeekToKey());

	auto vectorIterator = values.begin();
	for(; rttiVectorIterator.IsValid(); ++rttiVectorIterator, ++vectorIterator)
	{
		B3D_TEST_ASSERT(*rttiVectorIterator == *vectorIterator)
	}

	rttiVectorIterator.SeekToEnd();
	rttiVectorIterator = 100;
	rttiVectorIterator.SeekToEnd();
	rttiVectorIterator = 200;
	rttiVectorIterator.SeekToEnd();
	rttiVectorIterator = 500;
	B3D_TEST_ASSERT(rttiVectorIterator.GetElementCount() == 8)

	rttiVectorIterator.SeekToBeginning();
	vectorIterator = values.begin();
	for(; rttiVectorIterator.IsValid(); ++rttiVectorIterator, ++vectorIterator)
	{
		B3D_TEST_ASSERT(*rttiVectorIterator == *vectorIterator)
	}

	rttiVectorIterator.SeekToIndex(3);
	B3D_TEST_ASSERT(*rttiVectorIterator == values[3])

	rttiVectorIterator.SeekToIndex(5);
	B3D_TEST_ASSERT(*rttiVectorIterator == 100)

	rttiVectorIterator = 1000;
	B3D_TEST_ASSERT(*rttiVectorIterator == 1000)
	B3D_TEST_ASSERT(rttiVectorIterator.GetElementCount() == 8)

	rttiVectorIterator.SeekToIndex(50);
	B3D_TEST_ASSERT(!rttiVectorIterator.IsValid())

	rttiVectorIterator.SeekToEnd();
	rttiVectorIterator = 5000;
	B3D_TEST_ASSERT(*rttiVectorIterator == 5000)
	B3D_TEST_ASSERT(rttiVectorIterator.GetElementCount() == 9)

	Map<int, int> mapValues;
	mapValues[5] = 500;
	mapValues[10] = 1000;
	mapValues[33] = 3300;
	mapValues[24] = 2400;
	mapValues[16] = 1600;

	TRTTIIterator<Map<int, int>, true> rttiMapIterator(mapValues);
	B3D_TEST_ASSERT(rttiMapIterator.SupportsSeekToKey())

	auto mapIterator = mapValues.begin();
	for(; rttiMapIterator.IsValid(); ++rttiMapIterator, ++mapIterator)
	{
		B3D_TEST_ASSERT(*rttiMapIterator == *mapIterator)
	}

	rttiMapIterator.SeekToEnd();
	rttiMapIterator = std::make_pair(100, 10000);
	rttiMapIterator.SeekToEnd();
	rttiMapIterator = std::make_pair(200, 20000);
	rttiMapIterator.SeekToEnd();
	rttiMapIterator = std::make_pair(500, 50000);

	B3D_TEST_ASSERT(rttiMapIterator.GetElementCount() == 8)

	rttiMapIterator.SeekToBeginning();
	mapIterator = mapValues.begin();
	for(; rttiMapIterator.IsValid(); ++rttiMapIterator, ++mapIterator)
	{
		B3D_TEST_ASSERT(*rttiMapIterator == *mapIterator)
	}

	rttiMapIterator.SeekToBeginning();
	const void* pair5 = rttiMapIterator.GetValue();
	rttiMapIterator.SeekToKey(pair5);
	B3D_TEST_ASSERT((*rttiMapIterator).first == 5)
	B3D_TEST_ASSERT((*rttiMapIterator).second == mapValues[5])

	const auto pair33 = std::make_pair(33, 3300);
	rttiMapIterator.SeekToKey(&pair33);
	B3D_TEST_ASSERT((*rttiMapIterator).first == pair33.first)
	B3D_TEST_ASSERT((*rttiMapIterator).second == mapValues[33])

	const auto pair100 = std::make_pair(100, 10000);
	rttiMapIterator.SeekToKey(&pair100);
	B3D_TEST_ASSERT((*rttiMapIterator).first == pair100.first)
	B3D_TEST_ASSERT((*rttiMapIterator).second == mapValues[100])

	rttiMapIterator = std::make_pair(800, 33333);
	B3D_TEST_ASSERT((*rttiMapIterator).first == 800)
	B3D_TEST_ASSERT((*rttiMapIterator).second == 33333)
	B3D_TEST_ASSERT((*rttiMapIterator).second == mapValues[800])
	B3D_TEST_ASSERT(mapValues.find(100) == mapValues.end())
	B3D_TEST_ASSERT(rttiMapIterator.GetElementCount() == 8)

	const auto pair70 = std::make_pair(70, 0);
	rttiMapIterator.SeekToKey(&pair70);
	B3D_TEST_ASSERT(!rttiMapIterator.IsValid())

	rttiMapIterator.SeekToEnd();
	rttiMapIterator = std::make_pair(1200, 66666);
	B3D_TEST_ASSERT((*rttiMapIterator).first == 1200)
	B3D_TEST_ASSERT((*rttiMapIterator).second == 66666)
	B3D_TEST_ASSERT((*rttiMapIterator).second == mapValues[1200])
	B3D_TEST_ASSERT(rttiMapIterator.GetElementCount() == 9)
}

void UtilityTestSuite::TestRTTIInterfaces()
{
	// Interface registered by the object's own type, as a second base class
	{
		UnitTestInterfaceObjectA object;
		IReflectable* reflectable = &object;

		IUnitTestInterfaceA* const interfaceA = reflectable->AsInterface<IUnitTestInterfaceA>();
		B3D_TEST_ASSERT(interfaceA == static_cast<IUnitTestInterfaceA*>(&object));
		B3D_TEST_ASSERT(interfaceA->GetInterfaceAValue() == 11);

		// Interface the class doesn't implement
		B3D_TEST_ASSERT(reflectable->AsInterface<IUnitTestInterfaceB>() == nullptr);

		// Const form
		const IReflectable* constReflectable = &object;
		const IUnitTestInterfaceA* const constInterfaceA = constReflectable->AsInterface<IUnitTestInterfaceA>();
		B3D_TEST_ASSERT(constInterfaceA == static_cast<const IUnitTestInterfaceA*>(&object));
	}

	// Interfaces registered by the object's own type and by its base type
	{
		UnitTestInterfaceObjectB object;
		IReflectable* reflectable = &object;

		IUnitTestInterfaceA* const interfaceA = reflectable->AsInterface<IUnitTestInterfaceA>();
		B3D_TEST_ASSERT(interfaceA == static_cast<IUnitTestInterfaceA*>(&object));
		B3D_TEST_ASSERT(interfaceA->GetInterfaceAValue() == 11);

		IUnitTestInterfaceB* const interfaceB = reflectable->AsInterface<IUnitTestInterfaceB>();
		B3D_TEST_ASSERT(interfaceB == static_cast<IUnitTestInterfaceB*>(&object));
		B3D_TEST_ASSERT(interfaceB->GetInterfaceBValue() == 22);
	}

	// B3DRTTIInterfaceCast
	{
		IReflectable* nullObject = nullptr;
		B3D_TEST_ASSERT(B3DRTTIInterfaceCast<IUnitTestInterfaceA>(nullObject) == nullptr);

		const IReflectable* constNullObject = nullptr;
		B3D_TEST_ASSERT(B3DRTTIInterfaceCast<IUnitTestInterfaceA>(constNullObject) == nullptr);

		const TShared<IReflectable> nullSharedObject;
		B3D_TEST_ASSERT(B3DRTTIInterfaceCast<IUnitTestInterfaceA>(nullSharedObject) == nullptr);

		const TShared<UnitTestInterfaceObjectB> objectB = B3DMakeShared<UnitTestInterfaceObjectB>();
		const TShared<IReflectable> reflectableB = objectB;
		B3D_TEST_ASSERT(B3DRTTIInterfaceCast<IUnitTestInterfaceB>(reflectableB.get()) == static_cast<IUnitTestInterfaceB*>(objectB.get()));

		const long useCountBefore = objectB.use_count();
		{
			const TShared<IUnitTestInterfaceB> sharedInterfaceB = B3DRTTIInterfaceCast<IUnitTestInterfaceB>(reflectableB);
			B3D_TEST_ASSERT(sharedInterfaceB.get() == static_cast<IUnitTestInterfaceB*>(objectB.get()));
			B3D_TEST_ASSERT(objectB.use_count() == useCountBefore + 1);
		}
		B3D_TEST_ASSERT(objectB.use_count() == useCountBefore);

		const TShared<IReflectable> reflectableA = B3DMakeShared<UnitTestInterfaceObjectA>();
		B3D_TEST_ASSERT(B3DRTTIInterfaceCast<IUnitTestInterfaceB>(reflectableA) == nullptr);
	}
}

namespace b3d
{
	struct EventQueueTestAllocatorTag
	{
		EventQueueTestAllocatorTag() = default;
	};

	template<>
	class MemoryAllocator<EventQueueTestAllocatorTag>
	{
	public:
		static void* Allocate(size_t bytes)
		{
			LiveAllocations++;
			return B3DAllocate(bytes);
		}

		static void Free(void* pointer)
		{
			if(pointer)
				LiveAllocations--;

			B3DFree(pointer);
		}

		inline static std::atomic<u32> LiveAllocations{0};
	};
}

void UtilityTestSuite::TestThreadPoolJobHandles()
{
	PooledThread retained;
	B3D_TEST_ASSERT(retained.IsComplete())
	retained.BlockUntilComplete();

	{
		TThreadPool<> pool(0);
		ThreadId firstWorker;
		ThreadId secondWorker;

		const PooledThread first = pool.Run("First", [&firstWorker] { firstWorker = B3D_CURRENT_THREAD_ID; });
		retained = first;
		first.BlockUntilComplete();

		// Hold the next job open while a delayed caller checks the previous job on the same worker.
		Mutex mutex;
		ConditionVariable changed;
		bool releaseWorker = false;
		u32 waitingCount = 0;

		const PooledThread second = pool.Run("Second", [&mutex, &changed, &releaseWorker, &secondWorker]
		{
			secondWorker = B3D_CURRENT_THREAD_ID;

			Lock lock(mutex);
			while(!releaseWorker)
				changed.wait(lock);
		});

		B3D_TEST_ASSERT(pool.GetAllocatedCount() == 1 && pool.GetActiveCount() == 1)
		B3D_TEST_ASSERT(retained.IsComplete() && !second.IsComplete())
		retained.BlockUntilComplete();

		const auto fnWait = [second, &mutex, &changed, &waitingCount]
		{
			{
				Lock lock(mutex);
				++waitingCount;
				changed.notify_all();
			}

			second.BlockUntilComplete();
		};

		Thread firstWaiter(fnWait);
		Thread secondWaiter(fnWait);

		{
			Lock lock(mutex);
			while(waitingCount != 2)
				changed.wait(lock);

			releaseWorker = true;
		}

		changed.notify_all();
		firstWaiter.WaitUntilComplete();
		secondWaiter.WaitUntilComplete();

		B3D_TEST_ASSERT(firstWorker == secondWorker)
		B3D_TEST_ASSERT(second.IsComplete() && pool.GetActiveCount() == 0)

		pool.ClearUnused();

		B3D_TEST_ASSERT(pool.GetAllocatedCount() == 0)
		second.BlockUntilComplete();

		retained = pool.Run("Last", [] {});
	}

	B3D_TEST_ASSERT(retained.IsComplete())
	retained.BlockUntilComplete();
}

void UtilityTestSuite::TestThreadPoolConcurrentDispatch()
{
	static constexpr u32 kJobsPerCaller = 128;
	TThreadPool<> pool(2);
	std::atomic<u32> completed{0};

	const auto fnDispatch = [&pool, &completed]
	{
		for(u32 jobIndex = 0; jobIndex < kJobsPerCaller; ++jobIndex)
		{
			const PooledThread job = pool.Run("Concurrent", [&completed] { ++completed; });
			job.BlockUntilComplete();
		}
	};

	Thread firstCaller(fnDispatch);
	Thread secondCaller(fnDispatch);
	firstCaller.WaitUntilComplete();
	secondCaller.WaitUntilComplete();

	B3D_TEST_ASSERT(completed == 2 * kJobsPerCaller)
	B3D_TEST_ASSERT(pool.GetActiveCount() == 0 && pool.GetAllocatedCount() <= 2)
}

void UtilityTestSuite::TestThreadPoolStopAll()
{
	std::atomic<bool> completed{false};
	TThreadPool<> pool(1);

	pool.Run("Parent", [&pool, &completed]
	{
		// Wait until StopAll has removed this worker from the pool and is waiting for it to finish.
		while(pool.GetAllocatedCount() != 0)
			std::this_thread::yield();

		pool.Run("Child", [&pool, &completed]
		{
			while(pool.GetAllocatedCount() != 0)
				std::this_thread::yield();

			pool.Run("Grandchild", [&completed] { completed = true; });
		});
	});

	pool.StopAll();

	B3D_TEST_ASSERT(completed)
	B3D_TEST_ASSERT(pool.GetAllocatedCount() == 0)
}

void UtilityTestSuite::TestThreadEventQueue()
{
	struct Item
	{
		explicit Item(u32 value) : Value(value) { }
		Item(Item&&) = default;

		u32 Value;
	};

	using TestAllocator = MemoryAllocator<EventQueueTestAllocatorTag>;
	static constexpr u32 kItemCount = 513;
	{
		TThreadEventQueue<Item, EventQueueTestAllocatorTag> queue;
		Thread producer([&queue]()
		{
			for(u32 itemIndex = 0; itemIndex < kItemCount; itemIndex++)
				queue.Push(Item(itemIndex));
		});
		producer.WaitUntilComplete();

		// The producer has exited, but the queue owns its published blocks until the consumer drains them.
		B3D_TEST_ASSERT(TestAllocator::LiveAllocations > 1)
		FrameAllocatorScope frameScope;
		FrameVector<Item> items;
		queue.Drain(items);
		queue.Drain(items);
		B3D_TEST_ASSERT(items.size() == kItemCount)
		for(u32 itemIndex = 0; itemIndex < items.size(); itemIndex++)
			B3D_TEST_ASSERT(items[itemIndex].Value == itemIndex)

		// The producer registry retains capacity until the queue itself is destroyed.
		B3D_TEST_ASSERT(TestAllocator::LiveAllocations > 0)
	}

	B3D_TEST_ASSERT(TestAllocator::LiveAllocations == 0)
}

void UtilityTestSuite::TestMPSCQueue()
{
	static constexpr u32 kProducerThreadCount = 12;
	static constexpr u32 kEntriesPerThread = 1000;

	TQueue<u32, QueueThreadingPolicy::MPSC> queue;

	std::atomic<u32> finishedProducerThreads{0};

	TArray<u32> readValues;
	Thread* consumerThread = B3DNew<Thread>([&queue, &readValues, &finishedProducerThreads]
	{
		while(true)
		{
			TOptional<u32> maybeValue = queue.Dequeue();
			if(maybeValue.has_value())
			{
				readValues.Add(maybeValue.value());
				continue;
			}

			// All producers finished: drain any items enqueued between the last
			// failed Dequeue and observing the counter, then exit.
			if(finishedProducerThreads >= kProducerThreadCount)
			{
				while((maybeValue = queue.Dequeue()).has_value())
					readValues.Add(maybeValue.value());
				break;
			}
		}
	});

	Thread* producerThreads[kProducerThreadCount] { nullptr };
	for(u32 threadIndex = 0; threadIndex < kProducerThreadCount; threadIndex++)
	{
		const u32 startIndex = threadIndex * kEntriesPerThread;
		producerThreads[threadIndex] = B3DNew<Thread>([&queue, startIndex, &finishedProducerThreads]
		{
			for(u32 i = 0; i < kEntriesPerThread; i++)
				queue.Enqueue(startIndex + i);

			++finishedProducerThreads;
		});
	}

	consumerThread->WaitUntilComplete();

	std::sort(readValues.begin(), readValues.end());

	for(u32 i = 0; i < (kProducerThreadCount * kEntriesPerThread); ++i)
		B3D_TEST_ASSERT(i == readValues[i])

	for(u32 threadIndex = 0; threadIndex < kProducerThreadCount; threadIndex++)
	{
		B3DDelete(producerThreads[threadIndex]);
		producerThreads[threadIndex] = nullptr;
	}

	B3DDelete(consumerThread);
}

void UtilityTestSuite::TestSPSCQueue()
{
	TQueue<u32, QueueThreadingPolicy::SPSC> queue;

	std::atomic<bool> producerThreadFinished{false};

	TArray<u32> readValues;
	Thread* consumerThread = B3DNew<Thread>([&queue, &readValues, &producerThreadFinished]
	{
		while(true)
		{
			TOptional<u32> maybeValue = queue.Dequeue();
			if(maybeValue.has_value())
			{
				readValues.Add(maybeValue.value());
				continue;
			}

			// Producer finished: drain any items enqueued between the last
			// failed Dequeue and observing the flag, then exit.
			if(producerThreadFinished)
			{
				while((maybeValue = queue.Dequeue()).has_value())
					readValues.Add(maybeValue.value());
				break;
			}
		}
	});

	static constexpr u32 kEntryCount = 10000;
	Thread* producerThread = B3DNew<Thread>([&queue, &producerThreadFinished]
	{
		for(u32 i = 0; i < kEntryCount; i++)
			queue.Enqueue(i);

		producerThreadFinished = true;
	});

	consumerThread->WaitUntilComplete();

	for(u32 i = 0; i < kEntryCount; ++i)
		B3D_TEST_ASSERT(i == readValues[i])

	B3DDelete(producerThread);
	B3DDelete(consumerThread);
}

void UtilityTestSuite::TestCommandLine()
{
	auto fnInitialize = [](Vector<String> arguments)
	{
		Vector<char*> argumentPointers;
		for(String& argument : arguments)
			argumentPointers.push_back(argument.data());

		CommandLine::Initialize((int)argumentPointers.size(), argumentPointers.data());
	};

	// The command line is global, so put back the real one at the end
	Vector<String> originalArguments = { CommandLine::GetExecutablePath().ToString() };
	for(u32 argumentIndex = 0; argumentIndex < CommandLine::GetArgumentCount(); ++argumentIndex)
		originalArguments.push_back(CommandLine::GetArgument(argumentIndex));

	const String commandLine = "-input \"Some Folder/Shaders\" \"--output=Other Folder/Store.b3d\" -count=5 --Name value -force";

	for(bool isString : { false, true })
	{
		if(isString)
			CommandLine::Initialize("\"Program Folder/Program.exe\" " + commandLine);
		else
			fnInitialize({ "Program Folder/Program.exe", "-input", "Some Folder/Shaders", "--output=Other Folder/Store.b3d", "-count=5", "--Name", "value", "-force" });

		B3D_TEST_ASSERT(CommandLine::GetExecutablePath() == Path("Program Folder/Program.exe"))
		B3D_TEST_ASSERT(CommandLine::Get() == commandLine)

		B3D_TEST_ASSERT(CommandLine::GetArgumentCount() == 7)
		B3D_TEST_ASSERT(CommandLine::GetArgument(0) == "-input")
		B3D_TEST_ASSERT(CommandLine::GetArgument(1) == "Some Folder/Shaders")

		B3D_TEST_ASSERT(CommandLine::GetAllParameters().size() == 5)
		B3D_TEST_ASSERT(CommandLine::GetParameterValue("input") == "Some Folder/Shaders")
		B3D_TEST_ASSERT(CommandLine::GetParameterValue("output") == "Other Folder/Store.b3d")
		B3D_TEST_ASSERT(CommandLine::GetParameterValueAsInt("count") == 5)
		B3D_TEST_ASSERT(CommandLine::GetParameterValue("name") == "value")
		B3D_TEST_ASSERT(CommandLine::HasParameter("force"))
		B3D_TEST_ASSERT(CommandLine::GetParameterValue("force").empty())
	}

	fnInitialize({ "Program.exe" });
	B3D_TEST_ASSERT(CommandLine::Get().empty())
	B3D_TEST_ASSERT(CommandLine::GetArgumentCount() == 0)
	B3D_TEST_ASSERT(CommandLine::GetAllParameters().empty())

	fnInitialize(originalArguments);
}

void UtilityTestSuite::TestHashedString()
{
	HashedString a = "Test string";
	HashedString b = "Test string";
	HashedString c = "Different test string";

	B3D_TEST_ASSERT(a == b)
	B3D_TEST_ASSERT(a != c)
	B3D_TEST_ASSERT(strcmp(a.GetCharacters(), "Test string") == 0)
	B3D_TEST_ASSERT(strlen(a.GetCharacters()) == 11)
	B3D_TEST_ASSERT(a.GetLength() == 12)


}

namespace
{
	struct UniqueLifetimeProbe
	{
		static u32 sLiveCount;
		i32 Value;

		explicit UniqueLifetimeProbe(i32 value)
			: Value(value)
		{
			++sLiveCount;
		}

		UniqueLifetimeProbe(const UniqueLifetimeProbe&) = delete;
		UniqueLifetimeProbe& operator=(const UniqueLifetimeProbe&) = delete;

		~UniqueLifetimeProbe()
		{
			--sLiveCount;
		}
	};

	u32 UniqueLifetimeProbe::sLiveCount = 0;

	struct UniqueDerivedProbe : UniqueLifetimeProbe
	{
		using UniqueLifetimeProbe::UniqueLifetimeProbe;
	};

	struct CountingDeleter
	{
		i32* DestructionCount = nullptr;

		void operator()(UniqueLifetimeProbe* pointer) const
		{
			if(DestructionCount != nullptr)
				++*DestructionCount;

			B3DDelete(pointer);
		}
	};
}

void UtilityTestSuite::TestUnique()
{
	UniqueLifetimeProbe::sLiveCount = 0;

	// Empty pointer state
	{
		TUnique2<UniqueLifetimeProbe> empty;
		B3D_TEST_ASSERT(empty.Get() == nullptr)
		B3D_TEST_ASSERT(!empty)
		B3D_TEST_ASSERT(empty == nullptr)
	}

	// Adopt raw pointer + auto-destroy on scope exit
	{
		TUnique2<UniqueLifetimeProbe> owned(B3DNew<UniqueLifetimeProbe>(7));
		B3D_TEST_ASSERT(owned.Get() != nullptr)
		B3D_TEST_ASSERT(static_cast<bool>(owned))
		B3D_TEST_ASSERT(owned->Value == 7)
		B3D_TEST_ASSERT((*owned).Value == 7)
		B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 1)
	}
	B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 0)

	// Factory
	{
		TUnique2<UniqueLifetimeProbe> made = B3DMakeUnique2<UniqueLifetimeProbe>(13);
		B3D_TEST_ASSERT(made->Value == 13)
		B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 1)
	}
	B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 0)

	// Move construct
	{
		TUnique2<UniqueLifetimeProbe> source = B3DMakeUnique2<UniqueLifetimeProbe>(1);
		UniqueLifetimeProbe* expectedPointer = source.Get();
		TUnique2<UniqueLifetimeProbe> moved(std::move(source));
		B3D_TEST_ASSERT(moved.Get() == expectedPointer)
		B3D_TEST_ASSERT(source.Get() == nullptr)
		B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 1)
	}
	B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 0)

	// Move-assign over a non-empty target releases the old object
	{
		TUnique2<UniqueLifetimeProbe> first = B3DMakeUnique2<UniqueLifetimeProbe>(1);
		TUnique2<UniqueLifetimeProbe> second = B3DMakeUnique2<UniqueLifetimeProbe>(2);
		B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 2)

		first = std::move(second);
		B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 1)
		B3D_TEST_ASSERT(first->Value == 2)
	}
	B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 0)

	// Move from a derived TUnique2 into a base TUnique2
	{
		TUnique2<UniqueDerivedProbe> derived = B3DMakeUnique2<UniqueDerivedProbe>(42);
		UniqueLifetimeProbe* expectedPointer = derived.Get();
		TUnique2<UniqueLifetimeProbe> base = std::move(derived);
		B3D_TEST_ASSERT(base.Get() == expectedPointer)
		B3D_TEST_ASSERT(derived.Get() == nullptr)
		B3D_TEST_ASSERT(base->Value == 42)
	}
	B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 0)

	// Reset / Release
	{
		TUnique2<UniqueLifetimeProbe> owned = B3DMakeUnique2<UniqueLifetimeProbe>(99);
		UniqueLifetimeProbe* released = owned.Release();
		B3D_TEST_ASSERT(owned.Get() == nullptr)
		B3D_TEST_ASSERT(released != nullptr)
		B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 1)

		owned.Reset(released);
		B3D_TEST_ASSERT(owned.Get() == released)
		B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 1)

		owned.Reset();
		B3D_TEST_ASSERT(owned.Get() == nullptr)
		B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 0)

		// Reset replacing a non-empty pointer destroys the old object exactly once
		owned.Reset(B3DNew<UniqueLifetimeProbe>(1));
		B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 1)
		owned.Reset(B3DNew<UniqueLifetimeProbe>(2));
		B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 1)
	}
	B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 0)

	// Swap
	{
		TUnique2<UniqueLifetimeProbe> a = B3DMakeUnique2<UniqueLifetimeProbe>(1);
		TUnique2<UniqueLifetimeProbe> b = B3DMakeUnique2<UniqueLifetimeProbe>(2);
		UniqueLifetimeProbe* aPtr = a.Get();
		UniqueLifetimeProbe* bPtr = b.Get();
		a.Swap(b);
		B3D_TEST_ASSERT(a.Get() == bPtr)
		B3D_TEST_ASSERT(b.Get() == aPtr)
		B3D_TEST_ASSERT(a->Value == 2)
		B3D_TEST_ASSERT(b->Value == 1)
	}
	B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 0)

	// Custom stateful deleter destroys via the deleter, exactly once
	{
		i32 destructionCount = 0;
		{
			TUnique2<UniqueLifetimeProbe, DefaultAllocatorTag, CountingDeleter> withDeleter(
				B3DNew<UniqueLifetimeProbe>(5), CountingDeleter{ &destructionCount });
			B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 1)
		}
		B3D_TEST_ASSERT(destructionCount == 1)
		B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 0)
	}

	// Layout: empty deleter case is exactly pointer-sized
	static_assert(sizeof(TUnique2<int>) == sizeof(int*), "TUnique2 with stateless deleter must be pointer-sized via EBO");

	// nullptr assignment / comparisons
	{
		TUnique2<UniqueLifetimeProbe> owned = B3DMakeUnique2<UniqueLifetimeProbe>(1);
		B3D_TEST_ASSERT(owned != nullptr)
		B3D_TEST_ASSERT(nullptr != owned)
		owned = nullptr;
		B3D_TEST_ASSERT(owned == nullptr)
		B3D_TEST_ASSERT(nullptr == owned)
		B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 0)
	}

	// Hash specialization
	{
		TUnique2<UniqueLifetimeProbe> owned = B3DMakeUnique2<UniqueLifetimeProbe>(1);
		std::hash<TUnique2<UniqueLifetimeProbe>> hasher;
		std::size_t hashValue = hasher(owned);
		std::size_t pointerHash = std::hash<UniqueLifetimeProbe*>{}(owned.Get());
		B3D_TEST_ASSERT(hashValue == pointerHash)
	}
	B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 0)

	// Move-construct TShared2 from TUnique2 adopts ownership and runs the unique deleter on shared release
	{
		i32 destructionCount = 0;
		{
			TUnique2<UniqueLifetimeProbe, DefaultAllocatorTag, CountingDeleter> source(
				B3DNew<UniqueLifetimeProbe>(11), CountingDeleter{ &destructionCount });
			TShared2<UniqueLifetimeProbe> shared(std::move(source));
			B3D_TEST_ASSERT(source.Get() == nullptr)
			B3D_TEST_ASSERT(shared.Get() != nullptr)
			B3D_TEST_ASSERT(shared->Value == 11)
			B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 1)
			B3D_TEST_ASSERT(destructionCount == 0)
		}
		B3D_TEST_ASSERT(destructionCount == 1)
		B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 0)
	}

	// MoveToShared() member helper
	{
		TUnique2<UniqueLifetimeProbe> owned = B3DMakeUnique2<UniqueLifetimeProbe>(17);
		UniqueLifetimeProbe* expectedPointer = owned.Get();
		TShared2<UniqueLifetimeProbe> shared = std::move(owned).MoveToShared();
		B3D_TEST_ASSERT(owned.Get() == nullptr)
		B3D_TEST_ASSERT(shared.Get() == expectedPointer)
		B3D_TEST_ASSERT(shared->Value == 17)
	}
	B3D_TEST_ASSERT(UniqueLifetimeProbe::sLiveCount == 0)
}

void UtilityTestSuite::TestPool()
{
	PoolLifetimeProbe::sLiveCount = 0;
	PoolLifetimeProbe::sConstructCount = 0;
	PoolLifetimeProbe::sDestructCount = 0;

	// Small page size so allocating past it forces multiple pages
	static constexpr u32 kCount = 10;
	TPool<PoolLifetimeProbe, 4> pool;

	B3D_TEST_ASSERT(pool.GetAllocatedCount() == 0)

	// Allocate across multiple pages; each element is constructed and gets a unique address
	Vector<PoolLifetimeProbe*> elements;
	for(u32 i = 0; i < kCount; ++i)
		elements.push_back(pool.Allocate((i32)i));

	B3D_TEST_ASSERT(pool.GetAllocatedCount() == kCount)
	B3D_TEST_ASSERT(PoolLifetimeProbe::sLiveCount == (i32)kCount)
	B3D_TEST_ASSERT(PoolLifetimeProbe::sConstructCount == (i32)kCount)

	for(u32 i = 0; i < kCount; ++i)
	{
		B3D_TEST_ASSERT(elements[i]->Value == (i32)i)

		for(u32 j = i + 1; j < kCount; ++j)
			B3D_TEST_ASSERT(elements[i] != elements[j])
	}

	// Release everything; all elements are destructed
	for(u32 i = 0; i < kCount; ++i)
		pool.Release(elements[i]);

	B3D_TEST_ASSERT(pool.GetAllocatedCount() == 0)
	B3D_TEST_ASSERT(PoolLifetimeProbe::sLiveCount == 0)
	B3D_TEST_ASSERT(PoolLifetimeProbe::sDestructCount == (i32)kCount)

	// Re-allocating the same count reuses freed slots rather than growing storage
	const i32 constructsBeforeReuse = PoolLifetimeProbe::sConstructCount;
	Vector<PoolLifetimeProbe*> reused;
	for(u32 i = 0; i < kCount; ++i)
	{
		PoolLifetimeProbe* element = pool.Allocate((i32)(100 + i));

		bool fromOriginalSlots = false;
		for(u32 j = 0; j < kCount; ++j)
			fromOriginalSlots = fromOriginalSlots || (element == elements[j]);

		B3D_TEST_ASSERT(fromOriginalSlots)
		reused.push_back(element);
	}

	B3D_TEST_ASSERT(PoolLifetimeProbe::sConstructCount == constructsBeforeReuse + (i32)kCount)
	B3D_TEST_ASSERT(pool.GetAllocatedCount() == kCount)

	for(u32 i = 0; i < kCount; ++i)
		pool.Release(reused[i]);

	B3D_TEST_ASSERT(pool.GetAllocatedCount() == 0)
	B3D_TEST_ASSERT(PoolLifetimeProbe::sLiveCount == 0)

	// Non-LIFO release order still recycles correctly through the intrusive linked list
	{
		TPool<PoolLifetimeProbe, 4> relinkPool;

		PoolLifetimeProbe* a = relinkPool.Allocate(0);
		PoolLifetimeProbe* b = relinkPool.Allocate(1);
		PoolLifetimeProbe* c = relinkPool.Allocate(2);
		PoolLifetimeProbe* d = relinkPool.Allocate(3);
		PoolLifetimeProbe* e = relinkPool.Allocate(4);
		B3D_TEST_ASSERT(relinkPool.GetAllocatedCount() == 5)

		// Release out of order
		relinkPool.Release(b);
		relinkPool.Release(d);
		relinkPool.Release(a);
		B3D_TEST_ASSERT(relinkPool.GetAllocatedCount() == 2)

		// The three freed slots must all come back out of the free list before any new page is used
		Vector<PoolLifetimeProbe*> recycled;
		for(u32 i = 0; i < 3; ++i)
		{
			PoolLifetimeProbe* element = relinkPool.Allocate((i32)i);
			const bool fromFreeList = element == a || element == b || element == d;
			B3D_TEST_ASSERT(fromFreeList)
			recycled.push_back(element);
		}

		B3D_TEST_ASSERT(relinkPool.GetAllocatedCount() == 5)

		// Release all outstanding elements so the pool can be destroyed cleanly
		relinkPool.Release(c);
		relinkPool.Release(e);
		for(u32 i = 0; i < (u32)recycled.size(); ++i)
			relinkPool.Release(recycled[i]);

		B3D_TEST_ASSERT(relinkPool.GetAllocatedCount() == 0)
	}

	B3D_TEST_ASSERT(PoolLifetimeProbe::sLiveCount == 0)
}

namespace
{
	/**
	 * Instrumented backend for TSegregatedFitAllocator tests. Sources real aligned memory while recording slab
	 * activity through external counters, letting the tests assert grow-on-demand, sized-to-fit growth, and that the
	 * allocator releases every slab on destruction. All observable state is held by pointer so it survives the
	 * backend being moved into the allocator.
	 */
	struct SegFitTestBackend
	{
		u32* AllocCalls = nullptr; /**< Incremented on every Allocate() call, whether it succeeds or is forced to fail. */
		u32* LiveSlabs = nullptr; /**< ++ on a successful Allocate, -- on Free; must return to 0 once the allocator dies. */
		bool* Aligned = nullptr; /**< Cleared if a slab base ever violates the requested alignment. */
		bool* FailAll = nullptr; /**< When set, Allocate returns nullptr - simulates an out-of-memory backend. */

		void* Allocate(u64 sizeBytes, u64 alignment)
		{
			(*AllocCalls)++;
			if(FailAll != nullptr && *FailAll)
				return nullptr;

			void* const pointer = B3DAllocateAligned((size_t)sizeBytes, (size_t)alignment);
			if(pointer == nullptr || ((u64)pointer % alignment) != 0)
				*Aligned = false;

			(*LiveSlabs)++;
			return pointer;
		}

		void Free(void* pointer)
		{
			B3DFreeAligned(pointer);
			(*LiveSlabs)--;
		}
	};
}

void UtilityTestSuite::TestSegregatedFitAllocator()
{
	using Allocator = TSegregatedFitAllocator<SegFitTestBackend, 16, 7>;

	// Basic allocation: every block is slot-aligned, distinct, non-overlapping, writable, and all fit in one slab.
	{
		u32 allocCalls = 0;
		u32 liveSlabs = 0;
		bool aligned = true;
		bool failAll = false;

		{
			Allocator::Configuration configuration{ 16 * 256, 16 };
			Allocator allocator(configuration, SegFitTestBackend{ &allocCalls, &liveSlabs, &aligned, &failAll });

			const u64 sizes[] = { 16, 32, 64, 512, 1600 }; // 1, 2, 4, 32, 100 slots
			Vector<Allocator::Allocation> handles;
			Vector<u64> lows;
			Vector<u64> highs;

			for(u64 size : sizes)
			{
				Allocator::Allocation handle = allocator.Allocate(size);
				B3D_TEST_ASSERT(handle.IsValid())
				B3D_TEST_ASSERT(((u64)handle.Data % 16) == 0)

				// The block must be usable across its whole extent.
				memset(handle.Data, 0xAB, (size_t)size);

				const u64 low = (u64)handle.Data;
				const u64 high = low + size;
				for(u32 i = 0; i < (u32)lows.size(); ++i)
					B3D_TEST_ASSERT(high <= lows[i] || highs[i] <= low)

				lows.push_back(low);
				highs.push_back(high);
				handles.push_back(handle);
			}

			B3D_TEST_ASSERT(allocCalls == 1) // Everything fit within the first (pre-sized) slab.
			B3D_TEST_ASSERT(aligned)

			for(Allocator::Allocation& handle : handles)
				allocator.Free(handle);
		}

		B3D_TEST_ASSERT(liveSlabs == 0) // The allocator destructor released every slab through the backend.
	}

	// Coalescing: fragmenting a slab and freeing the pieces in a scrambled order must recombine them into one full
	// free run, so a whole-slab allocation succeeds afterwards without growing a new slab.
	{
		u32 allocCalls = 0;
		u32 liveSlabs = 0;
		bool aligned = true;
		bool failAll = false;

		Allocator::Configuration configuration{ 16 * 64, 16 };
		Allocator allocator(configuration, SegFitTestBackend{ &allocCalls, &liveSlabs, &aligned, &failAll });

		Allocator::Allocation quarters[4];
		for(u32 i = 0; i < 4; ++i)
		{
			quarters[i] = allocator.Allocate(16 * 16); // 16 slots each; 4 x 16 == the whole 64-slot slab
			B3D_TEST_ASSERT(quarters[i].IsValid())
		}

		B3D_TEST_ASSERT(allocCalls == 1)

		allocator.Free(quarters[1]);
		allocator.Free(quarters[3]);
		allocator.Free(quarters[0]);
		allocator.Free(quarters[2]);

		Allocator::Allocation whole = allocator.Allocate(16 * 64);
		B3D_TEST_ASSERT(whole.IsValid())
		B3D_TEST_ASSERT(allocCalls == 1) // Coalescing reclaimed the slab; no new one was grown.

		allocator.Free(whole);
	}

	// Grow-on-demand: once the current slab is exhausted, a further request grows a second slab.
	{
		u32 allocCalls = 0;
		u32 liveSlabs = 0;
		bool aligned = true;
		bool failAll = false;

		{
			Allocator::Configuration configuration{ 16 * 64, 16 };
			Allocator allocator(configuration, SegFitTestBackend{ &allocCalls, &liveSlabs, &aligned, &failAll });

			Allocator::Allocation full = allocator.Allocate(16 * 64); // Fills slab 0 exactly.
			B3D_TEST_ASSERT(full.IsValid())
			B3D_TEST_ASSERT(allocCalls == 1)

			Allocator::Allocation extra = allocator.Allocate(16); // Nothing fits; must grow slab 1.
			B3D_TEST_ASSERT(extra.IsValid())
			B3D_TEST_ASSERT(allocCalls == 2)
			B3D_TEST_ASSERT(liveSlabs == 2)

			allocator.Free(full);
			allocator.Free(extra);
		}

		B3D_TEST_ASSERT(liveSlabs == 0)
	}

	// Oversized request: a single allocation larger than the configured slab size grows a slab sized to fit it.
	{
		u32 allocCalls = 0;
		u32 liveSlabs = 0;
		bool aligned = true;
		bool failAll = false;

		Allocator::Configuration configuration{ 16 * 64, 16 };
		Allocator allocator(configuration, SegFitTestBackend{ &allocCalls, &liveSlabs, &aligned, &failAll });

		Allocator::Allocation big = allocator.Allocate(16 * 128); // 128 slots > the 64-slot slab.
		B3D_TEST_ASSERT(big.IsValid())
		B3D_TEST_ASSERT(((u64)big.Data % 16) == 0)
		B3D_TEST_ASSERT(aligned)

		allocator.Free(big);
	}

	// Failure and degenerate inputs: a backend that cannot supply memory yields an invalid allocation, a zero-size
	// request is invalid, and freeing an invalid (default) handle is a no-op.
	{
		u32 allocCalls = 0;
		u32 liveSlabs = 0;
		bool aligned = true;
		bool failAll = true;

		{
			Allocator::Configuration configuration{ 16 * 64, 16 };
			Allocator allocator(configuration, SegFitTestBackend{ &allocCalls, &liveSlabs, &aligned, &failAll });

			B3D_TEST_ASSERT(!allocator.Allocate(16).IsValid()) // Backend returns null.
			B3D_TEST_ASSERT(!allocator.Allocate(0).IsValid()) // Zero-size request.

			allocator.Free(Allocator::Allocation()); // Must not touch the backend or crash.
		}

		B3D_TEST_ASSERT(liveSlabs == 0)
	}

	// Templating: a different slot size and size-class count instantiate and service allocations correctly.
	{
		using SmallAllocator = TSegregatedFitAllocator<SegFitTestBackend, 8, 4>;

		u32 allocCalls = 0;
		u32 liveSlabs = 0;
		bool aligned = true;
		bool failAll = false;

		SmallAllocator::Configuration configuration{ 8 * 32, 8 };
		SmallAllocator allocator(configuration, SegFitTestBackend{ &allocCalls, &liveSlabs, &aligned, &failAll });

		SmallAllocator::Allocation one = allocator.Allocate(8); // 1 slot
		SmallAllocator::Allocation three = allocator.Allocate(24); // 3 slots
		B3D_TEST_ASSERT(one.IsValid() && three.IsValid())
		B3D_TEST_ASSERT(((u64)one.Data % 8) == 0)
		B3D_TEST_ASSERT(((u64)three.Data % 8) == 0)
		B3D_TEST_ASSERT((u64)one.Data != (u64)three.Data)
		B3D_TEST_ASSERT(aligned)

		allocator.Free(one);
		allocator.Free(three);
	}

	// The default SystemMemoryBackend instantiates and round-trips a plain system-heap allocation.
	{
		using HeapAllocator = TSegregatedFitAllocator<SystemMemoryBackend>;

		HeapAllocator::Configuration configuration{ 4096, 16 };
		HeapAllocator allocator(configuration);

		HeapAllocator::Allocation handle = allocator.Allocate(64);
		B3D_TEST_ASSERT(handle.IsValid())
		B3D_TEST_ASSERT(((u64)handle.Data % 16) == 0)

		memset(handle.Data, 0, 64);
		allocator.Free(handle);
	}
}

namespace
{
	/**
	 * Instrumented heap backend for TTlsfAllocator tests. Sources real memory while recording heap
	 * activity through external counters, letting the tests assert grow-on-demand, warm-spare retention,
	 * graceful out-of-memory handling and that the allocator releases every heap on destruction.
	 */
	struct TlsfTestBackend
	{
		using HeapHandle = void*;
		struct HeapCreateInformation { };

		u32* CreateCalls = nullptr; /**< Incremented on every CreateHeap() call, whether it succeeds or is forced to fail. */
		u32* LiveHeaps = nullptr; /**< ++ on a successful CreateHeap, -- on DestroyHeap; must return to 0 once the allocator dies. */
		bool* FailAll = nullptr; /**< When set, CreateHeap returns nullptr - simulates an out-of-memory backend. */

		HeapHandle CreateHeap(u64 sizeBytes, const HeapCreateInformation&)
		{
			(*CreateCalls)++;
			if(FailAll != nullptr && *FailAll)
				return nullptr;

			(*LiveHeaps)++;
			return B3DAllocate((size_t)sizeBytes);
		}

		void DestroyHeap(HeapHandle handle)
		{
			B3DFree(handle);
			(*LiveHeaps)--;
		}
	};
}

void UtilityTestSuite::TestTlsfAllocator()
{
	using Allocator = TTlsfAllocator<TlsfTestBackend, ThreadUnsafe>;

	const auto MakeConfiguration = [](u64 initialHeapSize, u64 maxHeapSize)
	{
		Allocator::Configuration configuration;
		configuration.InitialHeapSize = initialHeapSize;
		configuration.MaxHeapSize = maxHeapSize;
		return configuration;
	};

	// Basic allocation: offsets respect alignment, blocks are distinct and non-overlapping, everything fits in one
	// heap, and destroying the allocator returns every heap to the backend.
	{
		u32 createCalls = 0;
		u32 liveHeaps = 0;

		{
			TlsfTestBackend backend{ &createCalls, &liveHeaps, nullptr };
			Allocator allocator(&backend, MakeConfiguration(64 * 1024, 64 * 1024));

			const u64 sizes[] = { 16, 100, 256, 4096, 30000 };
			const u32 alignments[] = { 1, 16, 64, 256, 4096 };
			Vector<Allocator::Allocation> handles;

			for(u32 i = 0; i < 5; i++)
			{
				Allocator::Allocation handle;
				B3D_TEST_ASSERT(allocator.TryAllocate(sizes[i], alignments[i], handle))
				B3D_TEST_ASSERT(handle.IsValid())
				B3D_TEST_ASSERT((handle.Offset % alignments[i]) == 0)
				B3D_TEST_ASSERT(handle.Size >= sizes[i])

				// The block must be usable across its whole extent.
				memset((u8*)handle.Heap + handle.Offset, 0xAB, (size_t)sizes[i]);

				for(const Allocator::Allocation& other : handles)
				{
					if(other.Heap != handle.Heap)
						continue;

					B3D_TEST_ASSERT(handle.Offset + handle.Size <= other.Offset || other.Offset + other.Size <= handle.Offset)
				}

				handles.push_back(handle);
			}

			B3D_TEST_ASSERT(createCalls == 1) // Everything fit within the first heap.
			B3D_TEST_ASSERT(allocator.GetHeapCount() == 1)
			B3D_TEST_ASSERT(allocator.GetUsedBytes() >= 16 + 100 + 256 + 4096 + 30000)

			for(const Allocator::Allocation& handle : handles)
				allocator.Free(handle);

			B3D_TEST_ASSERT(allocator.GetUsedBytes() == 0)
			B3D_TEST_ASSERT(allocator.GetEmptyHeapCount() == 1) // Retained as a warm spare.
		}

		B3D_TEST_ASSERT(liveHeaps == 0) // The allocator destructor released every heap through the backend.
	}

	// Coalescing: fragmenting a heap and freeing the pieces in a scrambled order must recombine them into one full
	// free run, so a whole-heap allocation succeeds afterwards without growing a new heap.
	{
		u32 createCalls = 0;
		u32 liveHeaps = 0;

		TlsfTestBackend backend{ &createCalls, &liveHeaps, nullptr };
		Allocator allocator(&backend, MakeConfiguration(16 * 1024, 16 * 1024));

		Allocator::Allocation quarters[4];
		for(u32 i = 0; i < 4; i++)
			B3D_TEST_ASSERT(allocator.TryAllocate(4 * 1024, 1, quarters[i]))

		B3D_TEST_ASSERT(createCalls == 1)

		allocator.Free(quarters[1]);
		allocator.Free(quarters[3]);
		allocator.Free(quarters[0]);
		allocator.Free(quarters[2]);

		Allocator::Allocation whole;
		B3D_TEST_ASSERT(allocator.TryAllocate(16 * 1024, 1, whole))
		B3D_TEST_ASSERT(createCalls == 1) // Coalescing reclaimed the heap; no new one was grown.

		allocator.Free(whole);
	}

	// Grow-on-demand and empty-heap release: exhausting the first heap grows a second; freeing everything keeps one
	// warm spare (MaxEmptyHeapCount default of 1) and destroys the rest.
	{
		u32 createCalls = 0;
		u32 liveHeaps = 0;

		TlsfTestBackend backend{ &createCalls, &liveHeaps, nullptr };
		Allocator allocator(&backend, MakeConfiguration(8 * 1024, 8 * 1024));

		Allocator::Allocation first;
		Allocator::Allocation second;
		B3D_TEST_ASSERT(allocator.TryAllocate(8 * 1024, 1, first))
		B3D_TEST_ASSERT(allocator.TryAllocate(8 * 1024, 1, second))
		B3D_TEST_ASSERT(createCalls == 2)
		B3D_TEST_ASSERT(first.Heap != second.Heap)
		B3D_TEST_ASSERT(allocator.GetHeapCount() == 2)

		allocator.Free(first);
		allocator.Free(second);

		B3D_TEST_ASSERT(allocator.GetHeapCount() == 1)
		B3D_TEST_ASSERT(allocator.GetEmptyHeapCount() == 1)
		B3D_TEST_ASSERT(liveHeaps == 1)
	}

	// Backend heap-creation failure surfaces as a soft TryAllocate failure, not a crash.
	{
		u32 createCalls = 0;
		u32 liveHeaps = 0;
		bool failAll = true;

		TlsfTestBackend backend{ &createCalls, &liveHeaps, &failAll };
		Allocator allocator(&backend, MakeConfiguration(8 * 1024, 8 * 1024));

		Allocator::Allocation handle;
		B3D_TEST_ASSERT(!allocator.TryAllocate(64, 1, handle))
		B3D_TEST_ASSERT(!handle.IsValid())
		B3D_TEST_ASSERT(allocator.GetHeapCount() == 0)

		// Once the backend recovers the same request succeeds.
		failAll = false;
		B3D_TEST_ASSERT(allocator.TryAllocate(64, 1, handle))
		B3D_TEST_ASSERT(handle.IsValid())
		allocator.Free(handle);
	}
}

void UtilityTestSuite::TestSingleConsumerQueueShutdown()
{
	SchedulerCreateInformation createInformation;
	createInformation.InternalWorkerThreadCount = 2;
	createInformation.AffinityPolicy = B3DMakeShared<AnyOfThreadAffinityPolicy>(ThreadCoreMask::CreateAnyThreadMask());
	Scheduler scheduler(createInformation);

	for(u32 iteration = 0; iteration < 512; iteration++)
	{
		TUnique<SingleConsumerQueue> queue = B3DMakeUnique<SingleConsumerQueue>();
		const Milliseconds yieldInterval = iteration % 2 == 0 ? Milliseconds(0) : Milliseconds(1);
		queue->ScheduleRunUntilShutdown(scheduler, false, yieldInterval);

		u32 commandCount = 0;
		queue->PostCommand([yieldInterval]()
		{
			if(yieldInterval != Milliseconds(0))
				std::this_thread::sleep_for(Milliseconds(2));
		});
		for(u32 commandIndex = 0; commandIndex < 8; commandIndex++)
			queue->PostCommand([&commandCount]() { commandCount++; });

		queue->PostRequestShutdownCommand(true);
		queue.reset();
		B3D_TEST_ASSERT(commandCount == 8);
	}

	for(u32 iteration = 0; iteration < 128; iteration++)
	{
		TUnique<SingleConsumerQueue> queue = B3DMakeUnique<SingleConsumerQueue>();
		Thread consumer([queuePointer = queue.get()]() { queuePointer->RunUntilShutdown(); });
		u32 commandCount = 0;
		queue->PostCommand([&commandCount]() { commandCount++; });
		queue->PostRequestShutdownCommand(true);
		queue.reset();

		consumer.WaitUntilComplete();
		B3D_TEST_ASSERT(commandCount == 1);
	}
}

void UtilityTestSuite::TestSchedulerThreadUnbinding()
{
	static constexpr u32 kTaskCount = 100000;

	std::atomic<u32> completedTaskCount{0};
	std::atomic<bool> isStopRequested{false};

	SchedulerCreateInformation createInformation;
	createInformation.InternalWorkerThreadCount = 2;
	createInformation.AffinityPolicy = B3DMakeShared<AnyOfThreadAffinityPolicy>(ThreadCoreMask::CreateAnyThreadMask());
	Scheduler scheduler(createInformation);

	std::thread externalThreads[2];
	for(std::thread& externalThread : externalThreads)
	{
		externalThread = std::thread([&scheduler, &isStopRequested]()
		{
			while(!isStopRequested)
			{
				scheduler.BindToCurrentThread();
				Scheduler::UnbindFromCurrentThread();
			}
		});
	}

	for(u32 taskIndex = 0; taskIndex < kTaskCount; taskIndex++)
		scheduler.Post(SchedulerTask([&completedTaskCount]() { completedTaskCount++; }));

	// Fail instead of waiting forever if a task gets lost
	const auto timeout = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while(completedTaskCount < kTaskCount && std::chrono::steady_clock::now() < timeout)
		std::this_thread::yield();

	B3D_TEST_ASSERT(completedTaskCount == kTaskCount)

	isStopRequested = true;
	for(std::thread& externalThread : externalThreads)
		externalThread.join();
}

void UtilityTestSuite::TestSchedulerLastThreadUnbinding()
{
	u32 completedTaskCount = 0;
	std::thread thread([&completedTaskCount]()
	{
		Scheduler scheduler{SchedulerCreateInformation()};
		scheduler.BindToCurrentThread();

		scheduler.Post(SchedulerTask([&scheduler, &completedTaskCount]()
		{
			scheduler.Post(SchedulerTask([&completedTaskCount]() { completedTaskCount++; }));
			completedTaskCount++;
		}));

		Scheduler::UnbindFromCurrentThread();
	});

	thread.join();
	B3D_TEST_ASSERT(completedTaskCount == 2)
}

void UtilityTestSuite::TestSchedulerShutdown()
{
	static constexpr u32 kIterationCount = 32;
	static constexpr u32 kChainCount = 8;
	static constexpr u32 kTasksPerChain = 256;

	for(u32 iteration = 0; iteration < kIterationCount; iteration++)
	{
		std::atomic<u32> completedTaskCount{0};
		std::function<void(u32)> fnRunChain;
		{
			SchedulerCreateInformation createInformation;
			createInformation.InternalWorkerThreadCount = 4;
			createInformation.AffinityPolicy = B3DMakeShared<AnyOfThreadAffinityPolicy>(ThreadCoreMask::CreateAnyThreadMask());
			Scheduler scheduler(createInformation);

			fnRunChain = [&scheduler, &completedTaskCount, &fnRunChain](u32 remainingTaskCount)
			{
				completedTaskCount++;
				if(remainingTaskCount > 1)
					scheduler.Post(SchedulerTask([&fnRunChain, remainingTaskCount]() { fnRunChain(remainingTaskCount - 1); }));
			};

			for(u32 chainIndex = 0; chainIndex < kChainCount; chainIndex++)
				scheduler.Post(SchedulerTask([&fnRunChain]() { fnRunChain(kTasksPerChain); }));
		}

		B3D_TEST_ASSERT(completedTaskCount == kChainCount * kTasksPerChain)
	}
}

void UtilityTestSuite::TestRangeAllocator()
{
	// Ranges are allocated first fit, and fail once no free range is large enough
	{
		RangeAllocator allocator(16);
		B3D_TEST_ASSERT(allocator.Allocate(0) == RangeAllocator::kInvalidIndex);
		B3D_TEST_ASSERT(allocator.Allocate(4) == 0);
		B3D_TEST_ASSERT(allocator.Allocate(8) == 4);
		B3D_TEST_ASSERT(allocator.Allocate(5) == RangeAllocator::kInvalidIndex);
		B3D_TEST_ASSERT(allocator.Allocate(4) == 12);
		B3D_TEST_ASSERT(allocator.Allocate(1) == RangeAllocator::kInvalidIndex);
	}

	// Freed ranges are reused, and merge with the free ranges before and after them
	{
		RangeAllocator allocator(12);
		const u32 first = allocator.Allocate(4);
		const u32 second = allocator.Allocate(4);
		const u32 third = allocator.Allocate(4);

		allocator.Free(first, 4);
		allocator.Free(third, 4);
		B3D_TEST_ASSERT(allocator.Allocate(8) == RangeAllocator::kInvalidIndex);

		// Merges with both neighbors, so the whole capacity is free again
		allocator.Free(second, 4);
		B3D_TEST_ASSERT(allocator.Allocate(12) == 0);
		allocator.Free(0, 12);

		// Merges with the range before it only
		B3D_TEST_ASSERT(allocator.Allocate(3) == 0);
		B3D_TEST_ASSERT(allocator.Allocate(3) == 3);
		B3D_TEST_ASSERT(allocator.Allocate(6) == 6);
		allocator.Free(0, 3);
		allocator.Free(3, 3);
		B3D_TEST_ASSERT(allocator.Allocate(6) == 0);

		// Merges with the range after it only
		allocator.Free(6, 6);
		allocator.Free(3, 3);
		B3D_TEST_ASSERT(allocator.Allocate(9) == 3);
	}

	// An allocator without capacity never allocates
	{
		RangeAllocator allocator;
		B3D_TEST_ASSERT(allocator.Allocate(1) == RangeAllocator::kInvalidIndex);
	}
}

void UtilityTestSuite::TestEvent()
{
	TestEventWithPolicy<ThreadSafe>();
	TestEventWithPolicy<ThreadUnsafe>();
}

template<ThreadSafetyPolicy Policy>
void UtilityTestSuite::TestEventWithPolicy()
{
	{
		using TestEventType = Event<void(), Policy>;
		using TestHandleType = THEvent<Policy>;

		// A handle disconnecting after the event was cleared must not unlink connections formed after the clear
		{
			TestEventType event;
			u32 firstCallCount = 0;
			u32 secondCallCount = 0;
			u32 thirdCallCount = 0;

			TestHandleType firstHandle = event.Connect([&firstCallCount]() { firstCallCount++; });
			event.Clear();

			TestHandleType secondHandle = event.Connect([&secondCallCount]() { secondCallCount++; });
			TestHandleType thirdHandle = event.Connect([&thirdCallCount]() { thirdCallCount++; });
			firstHandle.Disconnect();

			event();
			B3D_TEST_ASSERT(firstCallCount == 0)
			B3D_TEST_ASSERT(secondCallCount == 1)
			B3D_TEST_ASSERT(thirdCallCount == 1)
			B3D_TEST_ASSERT(!event.Empty())

			secondHandle.Disconnect();
			event();
			B3D_TEST_ASSERT(secondCallCount == 1)
			B3D_TEST_ASSERT(thirdCallCount == 2)
		}

		// Connections formed while triggering fire from the next trigger on, in the order they were formed
		{
			TestEventType event;
			Vector<u32> callOrder;
			Vector<TestHandleType> handles;

			handles.push_back(event.Connect([&event, &callOrder, &handles]()
			{
				callOrder.push_back(0);

				if(handles.size() == 1)
				{
					handles.push_back(event.Connect([&callOrder]() { callOrder.push_back(1); }));
					handles.push_back(event.Connect([&callOrder]() { callOrder.push_back(2); }));
				}
			}));

			event();
			B3D_TEST_ASSERT(callOrder.size() == 1)

			callOrder.clear();
			event();
			B3D_TEST_ASSERT(callOrder.size() == 3)
			B3D_TEST_ASSERT(callOrder[0] == 0 && callOrder[1] == 1 && callOrder[2] == 2)
		}

		// Disconnecting a connection formed during the same trigger keeps the other new connections
		{
			TestEventType event;
			u32 removedCallCount = 0;
			u32 keptCallCount = 0;
			TestHandleType removedHandle;
			TestHandleType keptHandle;

			TestHandleType triggerHandle = event.Connect([&]()
			{
				if(!keptHandle)
				{
					removedHandle = event.Connect([&removedCallCount]() { removedCallCount++; });
					keptHandle = event.Connect([&keptCallCount]() { keptCallCount++; });
					removedHandle.Disconnect();
				}
			});

			event();
			event();
			B3D_TEST_ASSERT(removedCallCount == 0)
			B3D_TEST_ASSERT(keptCallCount == 1)
		}

		// A callback disconnecting itself and a later connection: its captures stay alive until it returns, and the
		// later connection no longer fires
		{
			TestEventType event;
			TShared<u32> sharedState = B3DMakeShared<u32>(0);
			u32 laterCallCount = 0;
			TestHandleType selfHandle;
			TestHandleType laterHandle;

			selfHandle = event.Connect([&selfHandle, &laterHandle, sharedState]()
			{
				selfHandle.Disconnect();
				laterHandle.Disconnect();
				(*sharedState)++;
			});
			laterHandle = event.Connect([&laterCallCount]() { laterCallCount++; });

			event();
			B3D_TEST_ASSERT(*sharedState == 1)
			B3D_TEST_ASSERT(laterCallCount == 0)
			B3D_TEST_ASSERT(sharedState.use_count() == 1)
			B3D_TEST_ASSERT(event.Empty())
		}

		// Clearing while triggering stops the remaining callbacks, and keeps connections formed after the clear
		{
			TestEventType event;
			u32 laterCallCount = 0;
			u32 newCallCount = 0;
			TestHandleType newHandle;

			TestHandleType clearHandle = event.Connect([&]()
			{
				event.Clear();
				newHandle = event.Connect([&newCallCount]() { newCallCount++; });
			});
			TestHandleType laterHandle = event.Connect([&laterCallCount]() { laterCallCount++; });

			event();
			B3D_TEST_ASSERT(laterCallCount == 0)
			B3D_TEST_ASSERT(newCallCount == 0)

			event();
			B3D_TEST_ASSERT(newCallCount == 1)
			B3D_TEST_ASSERT(laterCallCount == 0)

			// Handles of connections released by the clear disconnect harmlessly
			clearHandle.Disconnect();
			laterHandle.Disconnect();
			event();
			B3D_TEST_ASSERT(newCallCount == 2)
		}

		// Triggering again from a callback: connections formed in the nested trigger join once the outer one ends
		{
			TestEventType event;
			u32 outerCallCount = 0;
			u32 newCallCount = 0;
			TestHandleType newHandle;

			TestHandleType outerHandle = event.Connect([&]()
			{
				outerCallCount++;
				if(outerCallCount == 1)
				{
					event();
					newHandle = event.Connect([&newCallCount]() { newCallCount++; });
				}
			});

			event();
			B3D_TEST_ASSERT(outerCallCount == 2)
			B3D_TEST_ASSERT(newCallCount == 0)

			event();
			B3D_TEST_ASSERT(outerCallCount == 3)
			B3D_TEST_ASSERT(newCallCount == 1)
		}

		// Copied handles each reference the connection. Releasing one copy must not free the connection for re-use by a
		// later connection, which the remaining copy would then disconnect.
		{
			TestEventType event;
			u32 firstCallCount = 0;
			u32 secondCallCount = 0;

			TestHandleType originalHandle = event.Connect([&firstCallCount]() { firstCallCount++; });
			TestHandleType copiedHandle(originalHandle);
			TestHandleType assignedHandle;
			assignedHandle = originalHandle;
			const TestHandleType& assignedHandleAlias = assignedHandle;
			assignedHandle = assignedHandleAlias;

			originalHandle.Disconnect();
			copiedHandle.Disconnect();

			TestHandleType secondHandle = event.Connect([&secondCallCount]() { secondCallCount++; });
			assignedHandle.Disconnect();

			event();
			B3D_TEST_ASSERT(firstCallCount == 0)
			B3D_TEST_ASSERT(secondCallCount == 1)

			// Moving keeps a single reference, and assigning over a handle releases the connection it referenced
			TestHandleType movedHandle(std::move(secondHandle));
			B3D_TEST_ASSERT(!secondHandle)
			movedHandle = event.Connect([]() { });
			event.Clear();
			B3D_TEST_ASSERT(event.Empty())
		}
	}
}
