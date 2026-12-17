//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DUtilityPrerequisites.h"
#include <chrono>

namespace b3d
{
	/** Monotonic time in nanoseconds. Only differences within one process are meaningful. */
	inline u64 GetTraceTimestamp()
	{
		return (u64)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
	}

	/** Stable identifier within a process, including for threads created outside the engine. */
	B3D_EXPORT u64 GetTraceThreadId();
} // namespace b3d
