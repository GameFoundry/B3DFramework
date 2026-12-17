//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Threading/B3DThreadEventQueue.h"
#include <atomic>

using namespace b3d;

u64 b3d::detail::AllocateThreadEventQueueId()
{
	static std::atomic<u64> nextId{1};
	return nextId.fetch_add(1, std::memory_order_relaxed);
}
