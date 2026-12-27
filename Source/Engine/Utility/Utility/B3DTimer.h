//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DUtilityPrerequisites.h"

namespace b3d
{
	/** @addtogroup Time
	 *  @{
	 */

	/** Timer class used for querying high precision timers. */
	class Timer
	{
	public:
		/** Construct the timer and start timing. */
		B3D_EXPORT Timer();

		/** Reset the timer to zero. */
		B3D_EXPORT void Reset();

		/** Returns time in milliseconds since timer was initialized or last reset. */
		B3D_EXPORT u64 GetMilliseconds() const;

		/** Returns time in microseconds since timer was initialized or last reset. */
		B3D_EXPORT u64 GetMicroseconds() const;

		/**
		 * Returns the time at which the timer was initialized, in milliseconds.
		 *
		 * @return	Time in milliseconds.
		 */
		B3D_EXPORT u64 GetStartMs() const;

	private:
		std::chrono::steady_clock mHRClock;
		std::chrono::time_point<std::chrono::steady_clock> mStartTime;
	};

	/** @} */
} // namespace b3d
