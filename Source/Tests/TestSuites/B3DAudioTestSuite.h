//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "Testing/B3DTestSuite.h"

namespace b3d
{
	/** Tests for the playback of audio sources and for audio utilities. Playback tests pass trivially if there is no audio device. */
	class AudioTestSuite : public TestSuite
	{
	public:
		AudioTestSuite();

	private:
		/** Checks the volume of sources at different distances from the listener. */
		void TestDistanceVolume();

		/** Checks the pitch of sources and listeners moving relative to each other. */
		void TestDopplerPitch();

		/** Plays a clip until its end. */
		void TestPlayback();

		/** Pauses and resumes a source, which must continue from where it was. */
		void TestPause();

		/** Pauses all audio, which must stop sources from progressing without changing their state. */
		void TestGlobalPause();

		/** Restarts a playing source and moves a paused one while all audio is paused, which must apply once the pause ends. */
		void TestChangesDuringGlobalPause();

		/** Changes the playback time of sources that are stopped, and playing. */
		void TestSetTime();

		/** Plays a playing source, which must restart it. */
		void TestRestart();

		/** Plays a looping clip, which must only stop once looping is disabled. */
		void TestLooping();

		/** Plays clips that are streamed, with and without looping. */
		void TestStreaming();
	};
} // namespace b3d
