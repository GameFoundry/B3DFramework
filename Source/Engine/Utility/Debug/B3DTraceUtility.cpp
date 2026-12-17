//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Debug/B3DTraceUtility.h"
#include <atomic>

using namespace b3d;

u64 b3d::GetTraceThreadId()
{
	static std::atomic<u64> nextId{1};
	static thread_local const u64 threadId = nextId.fetch_add(1, std::memory_order_relaxed);
	return threadId;
}
