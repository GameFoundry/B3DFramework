//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DAudioTestSuite.h"
#include "Audio/B3DAudio.h"
#include "Audio/B3DAudioClip.h"
#include "Audio/B3DAudioUtility.h"
#include "Components/B3DAudioSource.h"
#include "FileSystem/B3DDataStream.h"
#include "Math/B3DMath.h"
#include "Math/B3DVector3.h"
#include "Scene/B3DSceneObject.h"
#include "Threading/B3DThreading.h"

using namespace b3d;

namespace
{
	constexpr u32 kSampleRate = 48000;

	/** Longest time to wait for playback to reach an expected point, in seconds. Only reached if the test fails. */
	constexpr float kTimeout = 5.0f;

	/** Returns true if there is a device to play audio on. */
	bool HasAudioDevice()
	{
		return !GetAudio().GetAllDevices().empty();
	}

	/** Creates a mono clip playing a quiet tone. */
	HAudioClip CreateClip(float length, AudioReadMode readMode = AudioReadMode::LoadDecompressed)
	{
		const u32 sampleCount = (u32)(length * kSampleRate);
		const u32 size = sampleCount * sizeof(i16);

		const TShared<MemoryDataStream> stream = B3DMakeShared<MemoryDataStream>(size);
		i16* const samples = (i16*)stream->Data();
		for(u32 sampleIndex = 0; sampleIndex < sampleCount; sampleIndex++)
			samples[sampleIndex] = (i16)(300.0f * std::sin(sampleIndex * Math::kTwoPi * 440.0f / kSampleRate));

		AudioClipCreateInformation createInformation;
		createInformation.ReadMode = readMode;
		createInformation.Frequency = kSampleRate;
		createInformation.ChannelCount = 1;
		createInformation.Is3D = false;

		return AudioClip::Create(stream, size, sampleCount, createInformation);
	}

	/** Audio source that exists as long as this object. */
	class TestSource
	{
	public:
		TestSource(const HAudioClip& clip)
			: mSceneObject(SceneObject::Create("AudioTestSource")), mSource(mSceneObject->AddComponent<AudioSource>())
		{
			mSource->SetClip(clip);
		}

		~TestSource() { mSceneObject->Destroy(true); }

		AudioSource* operator->() const { return mSource.Get(); }

	private:
		HSceneObject mSceneObject;
		HAudioSource mSource;
	};

	/** Updates audio until @p fnCondition returns true. Returns false if that doesn't happen in time. */
	template <class Condition>
	bool WaitUntil(const Condition& fnCondition)
	{
		const auto startTime = std::chrono::steady_clock::now();
		while(!fnCondition())
		{
			if(std::chrono::steady_clock::now() - startTime > std::chrono::duration<float>(kTimeout))
				return false;

			GetAudio().Update();
			B3D_THREAD_SLEEP(1);
		}

		return true;
	}

	/** Updates audio for a period of time, in seconds. */
	void WaitFor(float time)
	{
		const auto startTime = std::chrono::steady_clock::now();
		WaitUntil([startTime, time] { return std::chrono::steady_clock::now() - startTime > std::chrono::duration<float>(time); });
	}
} // namespace

AudioTestSuite::AudioTestSuite()
	: TestSuite("AudioTestSuite")
{
	B3D_ADD_TEST(AudioTestSuite::TestDistanceVolume)
	B3D_ADD_TEST(AudioTestSuite::TestDopplerPitch)
	B3D_ADD_TEST(AudioTestSuite::TestPlayback)
	B3D_ADD_TEST(AudioTestSuite::TestPause)
	B3D_ADD_TEST(AudioTestSuite::TestGlobalPause)
	B3D_ADD_TEST(AudioTestSuite::TestChangesDuringGlobalPause)
	B3D_ADD_TEST(AudioTestSuite::TestSetTime)
	B3D_ADD_TEST(AudioTestSuite::TestRestart)
	B3D_ADD_TEST(AudioTestSuite::TestLooping)
	B3D_ADD_TEST(AudioTestSuite::TestStreaming)
}

void AudioTestSuite::TestDistanceVolume()
{
	B3D_TEST_ASSERT(AudioUtility::CalculateDistanceVolume(0.0f, 2.0f, 1.0f) == 1.0f)
	B3D_TEST_ASSERT(AudioUtility::CalculateDistanceVolume(2.0f, 2.0f, 1.0f) == 1.0f)
	B3D_TEST_ASSERT(Math::ApproxEquals(AudioUtility::CalculateDistanceVolume(4.0f, 2.0f, 1.0f), 0.5f))
	B3D_TEST_ASSERT(Math::ApproxEquals(AudioUtility::CalculateDistanceVolume(4.0f, 2.0f, 3.0f), 0.25f))
	B3D_TEST_ASSERT(AudioUtility::CalculateDistanceVolume(100.0f, 2.0f, 0.0f) == 1.0f)
	B3D_TEST_ASSERT(AudioUtility::CalculateDistanceVolume(100.0f, 0.0f, 1.0f) == 1.0f)
}

void AudioTestSuite::TestDopplerPitch()
{
	const Vector3 source(0.0f, 0.0f, -10.0f);
	const Vector3 listener = Vector3::kZero;
	const Vector3 towardsListener(0.0f, 0.0f, 34.33f);

	B3D_TEST_ASSERT(AudioUtility::CalculateDopplerPitch(source, Vector3::kZero, listener, Vector3::kZero) == 1.0f)
	B3D_TEST_ASSERT(Math::ApproxEquals(AudioUtility::CalculateDopplerPitch(source, towardsListener, listener, Vector3::kZero), 1.0f / 0.9f, 1e-4f))
	B3D_TEST_ASSERT(Math::ApproxEquals(AudioUtility::CalculateDopplerPitch(source, -towardsListener, listener, Vector3::kZero), 1.0f / 1.1f, 1e-4f))
	B3D_TEST_ASSERT(Math::ApproxEquals(AudioUtility::CalculateDopplerPitch(source, Vector3::kZero, listener, -towardsListener), 1.1f, 1e-4f))

	// Moving together, sideways, faster than sound, and from the same position
	B3D_TEST_ASSERT(Math::ApproxEquals(AudioUtility::CalculateDopplerPitch(source, towardsListener, listener, towardsListener), 1.0f, 1e-4f))
	B3D_TEST_ASSERT(Math::ApproxEquals(AudioUtility::CalculateDopplerPitch(source, Vector3(50.0f, 0.0f, 0.0f), listener, Vector3::kZero), 1.0f, 1e-4f))
	B3D_TEST_ASSERT(std::isfinite(AudioUtility::CalculateDopplerPitch(source, towardsListener * 10.0f, listener, Vector3::kZero)))
	B3D_TEST_ASSERT(AudioUtility::CalculateDopplerPitch(listener, towardsListener, listener, Vector3::kZero) == 1.0f)
}

void AudioTestSuite::TestPlayback()
{
	if(!HasAudioDevice())
		return;

	const TestSource source(CreateClip(0.3f));
	B3D_TEST_ASSERT(source->GetState() == AudioSourceState::Stopped)

	source->Play();
	B3D_TEST_ASSERT(source->GetState() == AudioSourceState::Playing)
	B3D_TEST_ASSERT(WaitUntil([&source] { return source->GetTime() > 0.1f; }))
	B3D_TEST_ASSERT(source->GetState() == AudioSourceState::Playing)
	B3D_TEST_ASSERT(WaitUntil([&source] { return source->GetState() == AudioSourceState::Stopped; }))
	B3D_TEST_ASSERT(source->GetTime() == 0.0f)

	// Must be able to play again
	source->Play();
	B3D_TEST_ASSERT(WaitUntil([&source] { return source->GetTime() > 0.1f; }))

	source->Stop();
	B3D_TEST_ASSERT(source->GetState() == AudioSourceState::Stopped)
	B3D_TEST_ASSERT(source->GetTime() == 0.0f)
}

void AudioTestSuite::TestPause()
{
	if(!HasAudioDevice())
		return;

	const TestSource source(CreateClip(1.0f));
	source->Play();
	B3D_TEST_ASSERT(WaitUntil([&source] { return source->GetTime() > 0.2f; }))

	source->Pause();
	WaitFor(0.05f);
	B3D_TEST_ASSERT(source->GetState() == AudioSourceState::Paused)

	const float pausedTime = source->GetTime();
	WaitFor(0.1f);
	B3D_TEST_ASSERT(pausedTime >= 0.2f && source->GetTime() == pausedTime)

	source->Play();
	WaitFor(0.05f);
	B3D_TEST_ASSERT(source->GetState() == AudioSourceState::Playing)
	B3D_TEST_ASSERT(source->GetTime() >= pausedTime)
	B3D_TEST_ASSERT(WaitUntil([&source] { return source->GetState() == AudioSourceState::Stopped; }))
}

void AudioTestSuite::TestGlobalPause()
{
	if(!HasAudioDevice())
		return;

	const TestSource source(CreateClip(1.0f));
	const TestSource pausedSource(CreateClip(1.0f));
	source->Play();
	pausedSource->Play();
	B3D_TEST_ASSERT(WaitUntil([&source, &pausedSource] { return source->GetTime() > 0.1f && pausedSource->GetTime() > 0.1f; }))

	pausedSource->Pause();
	GetAudio().SetPaused(true);
	WaitFor(0.05f);

	const TestSource lateSource(CreateClip(1.0f));
	lateSource->Play();

	const float pausedTime = source->GetTime();
	WaitFor(0.1f);
	B3D_TEST_ASSERT(source->GetTime() == pausedTime)
	B3D_TEST_ASSERT(source->GetState() == AudioSourceState::Playing)
	B3D_TEST_ASSERT(pausedSource->GetState() == AudioSourceState::Paused)
	B3D_TEST_ASSERT(lateSource->GetState() == AudioSourceState::Playing && lateSource->GetTime() == 0.0f)

	GetAudio().SetPaused(false);
	B3D_TEST_ASSERT(WaitUntil([&source, &lateSource, pausedTime] { return source->GetTime() > pausedTime && lateSource->GetTime() > 0.0f; }))
	B3D_TEST_ASSERT(pausedSource->GetState() == AudioSourceState::Paused)
}

void AudioTestSuite::TestChangesDuringGlobalPause()
{
	if(!HasAudioDevice())
		return;

	const TestSource restartedSource(CreateClip(1.0f));
	const TestSource movedSource(CreateClip(1.0f));
	restartedSource->Play();
	movedSource->Play();
	B3D_TEST_ASSERT(WaitUntil([&restartedSource, &movedSource] { return restartedSource->GetTime() > 0.3f && movedSource->GetTime() > 0.3f; }))

	movedSource->Pause();
	GetAudio().SetPaused(true);
	restartedSource->Play();
	movedSource->SetTime(0.6f);
	WaitFor(0.05f);
	B3D_TEST_ASSERT(restartedSource->GetState() == AudioSourceState::Playing)
	B3D_TEST_ASSERT(movedSource->GetState() == AudioSourceState::Paused)

	GetAudio().SetPaused(false);
	B3D_TEST_ASSERT(restartedSource->GetState() == AudioSourceState::Playing && restartedSource->GetTime() < 0.2f)
	WaitFor(0.05f);
	B3D_TEST_ASSERT(movedSource->GetState() == AudioSourceState::Paused && Math::ApproxEquals(movedSource->GetTime(), 0.6f, 0.05f))
}

void AudioTestSuite::TestSetTime()
{
	if(!HasAudioDevice())
		return;

	const TestSource source(CreateClip(1.0f));
	source->SetTime(0.5f);
	source->Play();
	WaitFor(0.05f);
	B3D_TEST_ASSERT(source->GetTime() >= 0.5f)

	source->SetTime(0.1f);
	B3D_TEST_ASSERT(source->GetState() == AudioSourceState::Playing)
	B3D_TEST_ASSERT(source->GetTime() >= 0.1f && source->GetTime() < 0.45f)
	B3D_TEST_ASSERT(WaitUntil([&source] { return source->GetTime() > 0.2f; }))
}

void AudioTestSuite::TestRestart()
{
	if(!HasAudioDevice())
		return;

	for(const AudioReadMode readMode : { AudioReadMode::LoadDecompressed, AudioReadMode::Stream })
	{
		const TestSource source(CreateClip(2.0f, readMode));
		source->SetTime(1.0f);
		source->Play();
		B3D_TEST_ASSERT(WaitUntil([&source] { return source->GetTime() > 1.1f; }))

		source->Play();
		B3D_TEST_ASSERT(source->GetState() == AudioSourceState::Playing)
		B3D_TEST_ASSERT(source->GetTime() < 0.5f)
	}
}

void AudioTestSuite::TestLooping()
{
	if(!HasAudioDevice())
		return;

	const TestSource source(CreateClip(0.1f));
	source->SetIsLooping(true);
	source->Play();
	WaitFor(0.35f);
	B3D_TEST_ASSERT(source->GetState() == AudioSourceState::Playing)

	source->SetIsLooping(false);
	B3D_TEST_ASSERT(WaitUntil([&source] { return source->GetState() == AudioSourceState::Stopped; }))
}

void AudioTestSuite::TestStreaming()
{
	if(!HasAudioDevice())
		return;

	const TestSource source(CreateClip(2.2f, AudioReadMode::Stream));
	source->SetTime(1.5f);
	source->Play();
	B3D_TEST_ASSERT(WaitUntil([&source] { return source->GetTime() > 1.6f; }))
	B3D_TEST_ASSERT(WaitUntil([&source] { return source->GetState() == AudioSourceState::Stopped; }))

	// Must be able to play again
	source->Play();
	B3D_TEST_ASSERT(WaitUntil([&source] { return source->GetTime() > 0.2f; }))
	source->Stop();

	source->SetIsLooping(true);
	source->SetTime(2.0f);
	source->Play();
	B3D_TEST_ASSERT(WaitUntil([&source] { return source->GetTime() > 0.3f && source->GetTime() < 1.0f; }))
	B3D_TEST_ASSERT(source->GetState() == AudioSourceState::Playing)

	source->Stop();
	B3D_TEST_ASSERT(source->GetState() == AudioSourceState::Stopped)

	// Switch between streamed clips and ones that aren't, while playing
	for(const AudioReadMode readMode : { AudioReadMode::LoadDecompressed, AudioReadMode::Stream, AudioReadMode::LoadDecompressed })
	{
		source->Play();
		source->SetClip(CreateClip(1.5f, readMode));
		B3D_TEST_ASSERT(source->GetState() == AudioSourceState::Stopped)

		source->Play();
		B3D_TEST_ASSERT(WaitUntil([&source] { return source->GetTime() > 0.1f; }))
	}
}
