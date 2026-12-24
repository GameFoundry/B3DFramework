//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "Testing/B3DTestSuite.h"

namespace b3d
{
	/** Tests for the bindless resource and sampler heaps. */
	class GpuBindlessTestSuite : public TestSuite
	{
	public:
		GpuBindlessTestSuite();

	private:
		/**
		 * Verifies slot allocation on a native heap stub: the invalid slot, capacity errors, reuse of released slots only once their frame
		 * completes, pins that outlive their release, statistics and, in development builds, the errors of mismatched releases.
		 */
		void TestHeapAllocation();

		/**
		 * Verifies resource heap growth and slot updates on a native heap stub: growth once free slots drop below the headroom, slots above
		 * the old capacity only allocated once the backend no longer uses the smaller heap, the maximum capacity, and pending updates that
		 * are applied once, dropped on release, and unpin their previous targets.
		 */
		void TestHeapChanges();

		/**
		 * Verifies the native heap pool on its own: switches retire the previous native heap and dirty the updated and later written slots
		 * in it, retiring native heaps are pooled once unbound and reused with new versions, and growth destroys smaller native heaps.
		 */
		void TestHeapPool();

		/**
		 * Verifies the bindless indices of textures, buffers and samplers: default and additional views, the global samplers, the release of
		 * slots on destruction and the rejection of resources that can't be bindless.
		 */
		void TestResourceIndices();

		/**
		 * Dispatches a compute program that reads a structured and a typed buffer and a texture through ResourceDescriptorHeap, sampled
		 * with a cached and a global sampler through SamplerDescriptorHeap, and verifies the values it writes. Also verifies that an updated
		 * slot reads its new view once the update is applied, that every slot keeps its view when the resource heap grows, and that only
		 * command buffers that read the heap log an error when submitted after it switched. Runs on devices that support bindless resources.
		 */
		void TestHeapAccess();

		/**
		 * Uploads to bindless resources through GpuTransferQueue, and verifies that compute programs that read them through the heap on the
		 * graphics and the compute queue see the uploads queued before them and none queued after them, while command buffers that don't
		 * read the heap leave the uploads queued. Also verifies that only writes which overwrite earlier contents without NoOverwrite log a
		 * warning. Runs on devices that support bindless resources.
		 */
		void TestUploadOrdering();

		/**
		 * Moves bindless buffers and a bindless texture in GPU memory with GpuMemoryDefragmenter, and verifies that they keep their indices
		 * and contents, read both through the heaps and directly. Also verifies that buffers the CPU writes often and render targets stay in
		 * place. Runs on devices that support bindless resources.
		 */
		void TestRelocation();
	};
} // namespace b3d
