//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "Testing/B3DTestSuite.h"

namespace b3d
{
	class UtilityTestSuite : public TestSuite
	{
	public:
		UtilityTestSuite();

	private:
		void TestFixedFrameTime();
		void TestAutomaticStackAllocator();
		void TestAlignedFrameAllocations();
		void TestFiberFrameAllocator();
		void TestEnsure();
		void TestBitfield();
		void TestOctree();
		void TestBoundingVolumeHierarchy();
		void TestInlineArray();
		void TestArray();
		void TestArrayEraseLifetimes();
		void TestComplex();
		void TestMinHeap();
		void TestQuadtree();
		void TestVarInt();
		void TestBitStream();
		/** Verifies bitstreams align to large alignments, and the buffered writer pads with zeros, both relative to the start of the data stream. */
		void TestBitStreamAlignment();
		/** Verifies every n-bit value converts to a normalized float and back unchanged, and that floats just below 1 convert to the largest value. */
		void TestNormalizedIntegerConversion();
		/** Verifies floor and ceil to an integer for whole and fractional numbers of different sizes. */
		void TestFloorAndCeilToInt();
		/** Verifies that only values that aren't a number are reported as such, including for negative and infinite values. */
		void TestIsNaN();
		void TestRTTIIterator();
		void TestRTTIInterfaces();
		void TestThreadEventQueue();
		void TestThreadPoolJobHandles();
		void TestThreadPoolConcurrentDispatch();
		void TestThreadPoolStopAll();
		void TestMPSCQueue();
		void TestSPSCQueue();
		void TestSingleConsumerQueueShutdown();
		/** Verifies every task posted to a scheduler runs while external threads keep binding to it and unbinding from it. */
		void TestSchedulerThreadUnbinding();
		/** Verifies a thread runs the tasks queued on it before it unbinds, including those that they post, if it's the only thread of its scheduler. */
		void TestSchedulerLastThreadUnbinding();
		/** Verifies destroying a scheduler waits for the tasks that its running tasks post. */
		void TestSchedulerShutdown();
		/** Verifies command lines are parsed the same from separate arguments and from a string, including arguments that contain spaces. */
		void TestCommandLine();
		void TestHashedString();
		void TestUnique();
		void TestPool();
		void TestSegregatedFitAllocator();
		void TestTlsfAllocator();
		void TestRangeAllocator();
		void TestEvent();

		/** Runs the event tests on events with the provided thread safety policy. */
		template<ThreadSafetyPolicy Policy>
		void TestEventWithPolicy();
	};
} // namespace b3d
