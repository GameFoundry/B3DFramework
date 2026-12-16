//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Utility/B3DTime.h"
#include "Utility/B3DTimer.h"
#include "Math/B3DMath.h"
#include "String/B3DString.h"

using namespace b3d;

namespace
{
	u64 GetFrameTime(u64 realTime, u64 fixedDelta, u64 lastFrameTime, bool firstFrame)
	{
		if(fixedDelta == 0)
			return realTime;

		return firstFrame ? 0 : lastFrameTime + fixedDelta;
	}
}

const double Time::kMicrosecToSec = 1.0 / 1000000.0;

Time::Time()
{
	mTimer = B3DNew<Timer>();
	mAppStartTime = mTimer->GetStartMs();
	mLastFrameTime = mTimer->GetMicroseconds();
	mAppStartUpDate = std::time(nullptr);
}

Time::~Time()
{
	B3DDelete(mTimer);
}

void Time::Update()
{
	const u64 realTime = mTimer->GetMicroseconds();
	const u64 currentFrameTime = GetFrameTime(realTime, mFixedDeltaTimeMicrosec, mLastFrameTime, mFirstFrame);
	mFrameDelta = mFirstFrame ? 0.0f : (float)((currentFrameTime - mLastFrameTime) * kMicrosecToSec);
	mFirstFrame = false;

	mTimeSinceStartMs = realTime / 1000;
	mTimeSinceStart = mTimeSinceStartMs / 1000.0f;
	mLastFrameTime = currentFrameTime;

	mCurrentFrame.fetch_add(1, std::memory_order_relaxed);
}

void Time::SetFixedDeltaTime(float deltaSeconds)
{
	const u64 fixedDelta = deltaSeconds > 0.0f ? (u64)(deltaSeconds / kMicrosecToSec) : 0;
	if(mFixedDeltaTimeMicrosec > 0 && fixedDelta == 0)
		mLastFrameTime = mTimer->GetMicroseconds();

	mFixedDeltaTimeMicrosec = fixedDelta;
}

u64 Time::GetTimePrecise() const
{
	return mTimer->GetMicroseconds();
}

String Time::GetCurrentDateTimeString(bool isUTC)
{
	std::time_t t = std::time(nullptr);
	return TimeToString(t, isUTC, false, TimeToStringConversionType::Full);
}

String Time::GetCurrentTimeString(bool isUTC)
{
	std::time_t t = std::time(nullptr);
	return TimeToString(t, isUTC, false, TimeToStringConversionType::Time);
}

String Time::GetAppStartUpDateString(bool isUTC)
{
	return TimeToString(mAppStartUpDate, isUTC, false, TimeToStringConversionType::Full);
}

SceneTime::SceneTime()
{
	mTimer = B3DNew<Timer>();
	mLastFrameTime = mTimer->GetMicroseconds();
}

SceneTime::~SceneTime()
{
	B3DDelete(mTimer);
}

void SceneTime::Update()
{
	const u64 currentFrameTime = GetFrameTime(mTimer->GetMicroseconds(), mFixedDeltaTimeMicrosec, mLastFrameTime, mFirstFrame);
	mFrameDelta = mFirstFrame ? 0.0f : (float)((currentFrameTime - mLastFrameTime) * Time::kMicrosecToSec);
	mFirstFrame = false;

	if(!mIsTimePaused)
		mTimeInSeconds += mFrameDelta * mTimeScale;

	mLastFrameTime = currentFrameTime;
}

void SceneTime::SetScale(float scale)
{
	mTimeScale = Math::Max(0.0f, scale);
}

void SceneTime::SetFixedDeltaTimeUs(u64 delta)
{
	if(mFixedDeltaTimeMicrosec > 0 && delta == 0)
	{
		mLastFrameTime = mTimer->GetMicroseconds();
		mFirstFixedFrame = true;
	}
	else if(mFixedDeltaTimeMicrosec == 0 && delta > 0)
	{
		mLastFixedUpdateTime = mFirstFrame ? 0 : mLastFrameTime;
		mFirstFixedFrame = false;
	}

	mFixedDeltaTimeMicrosec = delta;
}

u32 SceneTime::GetFixedUpdateStep(u64& outStep)
{
	const bool useFrameTime = mFixedDeltaTimeMicrosec > 0;
	const u64 currentTime = useFrameTime ? mLastFrameTime : GetTime().GetTimePrecise();

	// Skip fixed update first frame (time delta is zero, and no input received yet)
	if(mFirstFixedFrame)
	{
		mLastFixedUpdateTime = currentTime;
		mFirstFixedFrame = false;
	}

	const u64 nextFrameTime = mLastFixedUpdateTime + mFixedStep;
	if(nextFrameTime <= currentTime)
	{
		const i64 simulationAmount = (i64)(currentTime - mLastFixedUpdateTime);

		// In fixed frame mode carry partial steps forward so simulation never advances past the frame time.
		auto fnCountSteps = [simulationAmount, useFrameTime](i64 step)
		{
			return (u32)(useFrameTime ? simulationAmount / step : Math::DivideAndRoundUp(simulationAmount, step));
		};

		auto stepMicroseconds = (i64)mFixedStep;
		u32 iterationCount = fnCountSteps(stepMicroseconds);

		// Prevent physics from completely hogging the CPU. If the framerate is low, the physics will want to run many
		// iterations per frame, slowing down the game even further. Therefore we limit the number of physics updates
		// to a certain number (at the cost of simulation stability).

		// However we don't use a fixed number per frame because performance spikes can cause some frames to take a very
		// long time. These spikes can happen even in an otherwise well-performing application and will can wreak havoc
		// on the physics simulation.

		// Therefore we keep a "pool" which determines the number of physics frame iterations allowed to run. This pool
		// gets exhausted with every iteration, and replenished with every new frame. The pool can hold a large number
		// of frames which can then get used up during performance spikes, ensuring simulation stability. If the
		// performance is consistently low (not just a spike), then the pool will get exhausted and physics updates
		// will slow down to free up the CPU (at the cost of stability, but this time we have no other option).

		if(iterationCount > mRemainingFixedUpdateCount)
		{
			stepMicroseconds = Math::DivideAndRoundUp(simulationAmount, (i64)mRemainingFixedUpdateCount);
			iterationCount = fnCountSteps(stepMicroseconds);
		}

		B3D_ASSERT(iterationCount <= mRemainingFixedUpdateCount);

		mRemainingFixedUpdateCount -= iterationCount;
		mRemainingFixedUpdateCount = std::min(kMaximumAccumulatedFixedUpdates, mRemainingFixedUpdateCount + kNewFixedUpdatesPerFrame);

		outStep = stepMicroseconds;
		return iterationCount;
	}

	outStep = 0;
	return 0;
}

void SceneTime::AdvanceFixedUpdate(u64 step)
{
	mLastFixedUpdateTime += step;
}

namespace b3d
{
Time& GetTime()
{
	return Time::Instance();
}
} // namespace b3d
