//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DUtilityPrerequisites.h"

#if B3D_PROFILING_ENABLED
using namespace b3d;

u64 B3D_THREADLOCAL MemoryCounter::Allocs = 0;
u64 B3D_THREADLOCAL MemoryCounter::Frees = 0;

namespace
{
	// Distribute writes over cache lines. A free can run on a different thread from its allocation.
	struct alignas(64) MemoryBalance
	{
		MemoryBalance() = default;
		std::atomic<i64> Bytes{0};
	};

	constexpr u32 kBalanceCount = 256;
	MemoryBalance gBalances[kBalanceCount];

	MemoryBalance& GetThreadMemoryBalance()
	{
		static std::atomic<u32> nextBalance{0};
		static thread_local const u32 balanceIndex = nextBalance.fetch_add(1, std::memory_order_relaxed) % kBalanceCount;
		return gBalances[balanceIndex];
	}
}

void MemoryCounter::IncrementAllocatedByteCount(size_t byteCount)
{
	GetThreadMemoryBalance().Bytes.fetch_add((i64)byteCount, std::memory_order_relaxed);
}

void MemoryCounter::DecrementAllocatedByteCount(size_t byteCount)
{
	GetThreadMemoryBalance().Bytes.fetch_sub((i64)byteCount, std::memory_order_relaxed);
}

uint64_t MemoryCounter::GetAllocatedBytes()
{
	i64 total = 0;
	for(const MemoryBalance& balance : gBalances)
		total += balance.Bytes.load(std::memory_order_relaxed);

	return total > 0 ? (u64)total : 0;
}
#endif // B3D_PROFILING_ENABLED
