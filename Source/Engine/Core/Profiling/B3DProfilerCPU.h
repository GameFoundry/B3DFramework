//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Utility/B3DModule.h"

namespace b3d
{
	/** @addtogroup Profiling
	 *  @{
	 */

#if B3D_PROFILING_ENABLED
	/** Records nested CPU intervals on the current thread. Each begin must have a matching end on that thread. */
	class ProfilerCPU : public Module<ProfilerCPU>
	{
	public:
		ProfilerCPU() = default;

		/** Begins a named root interval, typically one frame or worker task. */
		B3D_EXPORT void BeginThread(const char* name);

		/** Begins a root interval for work dispatched from @p frame, even if a newer frame has started. */
		B3D_EXPORT void BeginThread(const char* name, u64 frame);

		/** Returns the frame of the open root interval, or the current application frame outside an interval. */
		B3D_EXPORT u64 GetFrame() const;

		/** Ends the current root interval. */
		B3D_EXPORT void EndThread();

		/** Returns whether a root interval is open on this thread. */
		B3D_EXPORT bool IsThreadSampled() const;

		/** Begins an interval with a copy of @p name. */
		B3D_EXPORT void BeginSample(const char* name);

		/** Ends the innermost interval. Its name must match @p name. */
		B3D_EXPORT void EndSample(const char* name);

		/** Begins an interval that also measures hardware counter ticks. */
		B3D_EXPORT void BeginSamplePrecise(const char* name);

		/** Ends the innermost precise interval. Its name must match @p name. */
		B3D_EXPORT void EndSamplePrecise(const char* name);
	};

	/** Provides global access to ProfilerCPU instance. */
	B3D_EXPORT ProfilerCPU& GetProfilerCPU();
#endif

	/**
	 * Measures a CPU profiler sample from its construction to its destruction, if the calling thread is being sampled (see
	 * ProfilerCPU::IsThreadSampled()). The name must remain valid until the scope ends. In Shipping builds the scope
	 * does nothing.
	 */
	struct CpuProfilingScope
	{
#if B3D_PROFILING_ENABLED
		explicit CpuProfilingScope(const char* name)
			: mName(GetProfilerCPU().IsThreadSampled() ? name : nullptr)
		{
			if(mName != nullptr)
				GetProfilerCPU().BeginSample(mName);
		}

		~CpuProfilingScope()
		{
			if(mName != nullptr)
				GetProfilerCPU().EndSample(mName);
		}
#else
		explicit CpuProfilingScope(const char*)
		{}
#endif

		CpuProfilingScope(const CpuProfilingScope&) = delete;
		CpuProfilingScope& operator=(const CpuProfilingScope&) = delete;

	private:
#if B3D_PROFILING_ENABLED
		const char* mName;
#endif
	};

	/** Shortcut for profiling a single function call. */
#if B3D_PROFILING_ENABLED
#	define PROFILE_CALL(call, name)              \
	{                                         \
		b3d::GetProfilerCPU().BeginSample(name); \
		call;                                 \
		b3d::GetProfilerCPU().EndSample(name);   \
	}
#else
#	define PROFILE_CALL(call, name) { call; }
#endif

	/** @} */
} // namespace b3d
