//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DAudioSampleReader.h"

namespace b3d
{
	/** @addtogroup Audio-Internal
	 *  @{
	 */

	/**
	 * Audio clip for backends that play PCM samples. Depending on its read mode and format, the clip either provides all its
	 * samples to the backend when it initializes, or the backend streams them through a sample reader.
	 */
	class SampledAudioClip : public AudioClip
	{
	public:
		/** Returns the reader playback should stream the samples from, or null if the clip isn't streamed or has no data. */
		const TShared<AudioSampleReader>& GetSampleReader() const { return mSampleReader; }

	protected:
		SampledAudioClip(const TShared<DataStream>& samples, u32 streamSize, u32 sampleCount, const AudioClipCreateInformation& createInformation);

		void Initialize() override;
		void OnPackageFileWillChange(const Path& filePath) override;
		void OnPackageFileDidChange(const Path& filePath, const TOptional<i64>& dataOffsetChange) override;
		TShared<DataStream> GetSourceStream(u32& outSize) override;

		/**
		 * Returns true if a clip whose read mode and format allow streaming should be streamed. Otherwise all its samples are provided to InitializeSamples().
		 *
		 * @param	information		Information about the samples.
		 */
		virtual bool ShouldStream(const AudioDataInfo& information) const { return true; }

		/**
		 * Called during initialization of clips that aren't streamed.
		 *
		 * @param	samples			PCM samples of the entire clip, with channel data interleaved. Must not be modified.
		 * @param	information		Information about the samples.
		 */
		virtual void InitializeSamples(const TShared<MemoryDataStream>& samples, const AudioDataInfo& information) = 0;

	private:
		/** Reads the audio data the clip was created with into memory. */
		TShared<MemoryDataStream> ReadStreamData() const;

		/** Calls @p fnUpdateStream, which may replace the stream the clip reads its audio data from, while nothing is streamed from it. */
		template <class Callback>
		void UpdateStream(const Callback& fnUpdateStream);

		TShared<AudioSampleReader> mSampleReader;

		// Exists to save original audio data in case it's needed later (usually for saving with the editor, or manual data
		// manipulation). In normal usage (in-game) this will be null so no memory is wasted.
		TShared<MemoryDataStream> mSourceData;
	};

	/** @} */
} // namespace b3d
