//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "GpuBackend/B3DGpuQueries.h"
#include "Utility/B3DBitwise.h"
#include <cmath>

using namespace b3d::render;

#if B3D_PROFILING_ENABLED
namespace b3d
{
	bool GpuClockCalibration::UpdateRate(const GpuClockCalibration& previous)
	{
		if(ValidBits == 0 || ValidBits > 64 || ValidBits != previous.ValidBits || CpuTimeNs < previous.CpuTimeNs)
			return false;

		// Nominal frequencies can drift by milliseconds per second against the CPU clock. Space the readings
		// far enough apart to reduce sampling noise and reject discontinuities or missed counter wraps.
		const u64 elapsed = CpuTimeNs - previous.CpuTimeNs;
		const u64 ticks = (GpuTicks - previous.GpuTicks) & (~0ull >> (64 - ValidBits));
		if(elapsed < kMinRateSampleIntervalNs || !ticks || !std::isfinite(NanosecondsPerTick))
			return false;

		constexpr double kMaxRelativeRateError = 0.01;
		const double measured = (double)elapsed / (double)ticks;
		if(std::abs(measured - NanosecondsPerTick) > kMaxRelativeRateError * NanosecondsPerTick)
			return false;

		NanosecondsPerTick = measured;
		return true;
	}

	TOptional<u64> GpuClockCalibration::ToCpuTime(u64 ticks) const
	{
		if(ValidBits == 0 || ValidBits > 64 || NanosecondsPerTick <= 0 || !std::isfinite(NanosecondsPerTick))
			return std::nullopt;

		// Subtract in integer ticks before scaling. Queries usually predate their calibration and may straddle a wrap.
		const u64 mask = ~0ull >> (64 - ValidBits);
		const u64 forward = (ticks - GpuTicks) & mask;
		const u64 backward = (GpuTicks - ticks) & mask;
		if(forward == backward && forward != 0)
			return std::nullopt;

		const double elapsed = (double)std::min(forward, backward) * NanosecondsPerTick + 0.5;
		if(elapsed >= (double)~0ull)
			return std::nullopt;

		const u64 delta = (u64)elapsed;
		if(backward < forward)
		{
			if(delta > CpuTimeNs)
				return std::nullopt;

			return CpuTimeNs - delta;
		}

		if(delta > ~0ull - CpuTimeNs)
			return std::nullopt;

		return CpuTimeNs + delta;
	}
}
#endif

GpuQueryPool::GpuQueryPool(const GpuQueryPoolCreateInformation& createInformation)
	: mQueryType(createInformation.Type), mPoolSize(createInformation.PoolSize)
{
	B3D_ENSURE(mQueryType != GpuQueryType::PipelineStatistics || Bitwise::CountSetBits(createInformation.PipelineStatisticsQueryBits) > 0);
}

