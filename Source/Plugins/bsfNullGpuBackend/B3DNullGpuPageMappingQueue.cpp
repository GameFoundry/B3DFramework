//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DNullGpuPageMappingQueue.h"

namespace b3d
{
	namespace render
	{
		NullGpuPageMappingQueue::NullGpuPageMappingQueue(GpuDevice& device, const IGpuCompletionTracker& frameCompletionTracker)
			: GpuPageMappingQueue(device, frameCompletionTracker)
		{ }
	} // namespace render
} // namespace b3d
