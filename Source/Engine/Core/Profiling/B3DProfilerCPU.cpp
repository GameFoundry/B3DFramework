//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Profiling/B3DProfilerCPU.h"

#if B3D_PROFILING_ENABLED
#include "Debug/B3DDebug.h"
#include "Debug/B3DTrace.h"
#include <chrono>

#if B3D_COMPILER_MSVC
#	include <intrin.h>
#endif

#if B3D_ARCHITECTURE == B3D_ARCHITECTURE_ID_X86_64 || B3D_ARCHITECTURE == B3D_ARCHITECTURE_ID_X86_32
#	if B3D_COMPILER_GCC || B3D_COMPILER_CLANG
#		include "B3DCpuid.h"
#	endif

#	if B3D_COMPILER_CLANG
#		if B3D_PLATFORM_WIN32
#			include "intrin.h"
#		else
#			include <x86intrin.h>
#		endif
#	endif
#endif

using namespace b3d;

namespace
{
	struct ActiveSample
	{
		ActiveSample() = default;

		CpuTraceSample Sample;
		u64 Start = 0;
		u64 Frame = 0;
		bool Precise = false;
	};

	thread_local ProfilerVector<ActiveSample> gSamples;
	thread_local bool gThreadActive = false;
	thread_local bool gRecording = false;
	thread_local u64 gFrame = 0;

	u64 ReadCounter()
	{
#if (B3D_COMPILER_GCC || B3D_COMPILER_CLANG) && B3D_ARCHITECTURE == B3D_ARCHITECTURE_ID_ARM64
		// Virtual counter register: constant-frequency, user-space readable (unlike the cycle counter PMCCNTR_EL0,
		// which traps unless the kernel enables user access).
		u64 ticks;
		__asm__ __volatile__("mrs %0, cntvct_el0"
							 : "=r"(ticks));
		return ticks;
#elif B3D_COMPILER_GCC || B3D_COMPILER_CLANG
		unsigned int registers[4];
		__get_cpuid(0, &registers[0], &registers[1], &registers[2], &registers[3]);

#	if B3D_ARCHITECTURE == B3D_ARCHITECTURE_ID_X86_64
		u32 low, high;
		__asm__ __volatile__("rdtsc"
							 : "=a"(low), "=d"(high));
		return (u64(low) | u64(high) << 32);
#	else
		u64 ticks;
		__asm__ volatile(".byte 0x0f, 0x31"
						 : "=A"(ticks));
		return ticks;
#	endif
#elif B3D_COMPILER_MSVC
		int registers[4];
		__cpuid(registers, 0);
		return __rdtsc();
#else
		static_assert(false, "Unsupported compiler");
#endif
	}

	void BeginInterval(const char* name, bool precise)
	{
		if(!gRecording)
			return;

		const u32 depth = (u32)gSamples.size();
		ActiveSample& interval = gSamples.emplace_back();
		interval.Sample.Name = name;
		interval.Sample.Depth = depth;
		interval.Frame = gFrame;
		interval.Precise = precise;
		interval.Sample.Allocations = MemoryCounter::GetAllocationCount();
		interval.Sample.Frees = MemoryCounter::GetFreeCount();
		interval.Start = GetTraceTimestamp();
		if(precise)
			interval.Sample.CounterTicks = ReadCounter();
	}

	void EndInterval(const char* name, bool precise)
	{
		if(!gRecording || gSamples.empty())
			return;

		const u64 ticks = precise ? ReadCounter() : 0;
		const u64 end = GetTraceTimestamp();
		ActiveSample& interval = gSamples.back();
		B3D_ASSERT(interval.Precise == precise && (!name || interval.Sample.Name == name));

		CpuTraceSample& sample = interval.Sample;
		sample.Duration = end - interval.Start;
		sample.Allocations = MemoryCounter::GetAllocationCount() - sample.Allocations;
		sample.Frees = MemoryCounter::GetFreeCount() - sample.Frees;
		sample.CounterTicks = ticks - sample.CounterTicks;
		GetTrace().Record(TraceEvent(interval.Start, GetTraceThreadId(), interval.Frame, std::move(sample)));
		gSamples.pop_back();
	}
}

void ProfilerCPU::BeginThread(const char* name)
{
	BeginThread(name, GetTrace().GetFrame());
}

u64 ProfilerCPU::GetFrame() const
{
	return gThreadActive ? gFrame : GetTrace().GetFrame();
}

void ProfilerCPU::BeginThread(const char* name, u64 frame)
{
	if(gThreadActive)
		return;

	gThreadActive = true;
	gFrame = frame;
	gRecording = GetTrace().IsRecording();
	BeginInterval(name, false);
}

void ProfilerCPU::EndThread()
{
	if(!gThreadActive)
		return;

	B3D_ASSERT(!gRecording || gSamples.size() == 1);
	if(gSamples.size() == 1)
		EndInterval(nullptr, false);

	gSamples.clear();
	gRecording = false;
	gThreadActive = false;
}

bool ProfilerCPU::IsThreadSampled() const
{
	return gThreadActive;
}

void ProfilerCPU::BeginSample(const char* name)
{
	if(!gThreadActive)
		BeginThread("Unknown");

	BeginInterval(name, false);
}

void ProfilerCPU::EndSample(const char* name)
{
	EndInterval(name, false);
}

void ProfilerCPU::BeginSamplePrecise(const char* name)
{
	if(!gThreadActive)
		BeginThread("Unknown");

	BeginInterval(name, true);
}

void ProfilerCPU::EndSamplePrecise(const char* name)
{
	EndInterval(name, true);
}

ProfilerCPU& b3d::GetProfilerCPU()
{
	return ProfilerCPU::Instance();
}
#endif // B3D_PROFILING_ENABLED
