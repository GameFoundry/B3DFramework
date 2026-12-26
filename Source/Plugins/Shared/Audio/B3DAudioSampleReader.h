//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DOggVorbisDecoder.h"
#include "Audio/B3DAudioClip.h"
#include "Threading/B3DThreading.h"

namespace b3d
{
	/** @addtogroup Audio-Internal
	 *  @{
	 */

	/** Reads PCM samples from a stream holding audio data in any AudioFormat, decoding them if needed. Read() can be called from any thread, while SetStream() requires the lock returned by AcquireLock(). */
	class AudioSampleReader
	{
	public:
		/**
		 * @param	format			Format of the audio data in the stream.
		 * @param	information		Information about the audio data. Bit depth is ignored for compressed formats.
		 */
		AudioSampleReader(AudioFormat format, const AudioDataInfo& information);

		/** Returns information about the samples returned by Read(). Its bit depth can differ from the one of the clip, as compressed formats decode to a fixed bit depth. */
		const AudioDataInfo& GetInformation() const { return mInformation; }

		/**
		 * Reads a range of samples. Samples that cannot be read are returned as silence.
		 *
		 * @param	outSamples	Pre-allocated buffer to store the samples in. Channel data is interleaved.
		 * @param	offset		Sample to start reading at. Must be a multiple of the number of channels.
		 * @param	count		Number of samples to read. Must be a multiple of the number of channels.
		 */
		void Read(u8* outSamples, u32 offset, u32 count);

		/** Blocks reads for as long as the returned lock exists, which allows the stream to be used or replaced. */
		Lock AcquireLock() const { return Lock(mMutex); }

		/**
		 * Changes the stream the audio data is read from. Caller must hold the lock returned by AcquireLock().
		 *
		 * @param	stream	Stream containing the audio data.
		 * @param	offset	Offset at which the audio data in the stream begins, in bytes.
		 * @param	size	Size of the audio data, in bytes.
		 */
		void SetStream(const TShared<DataStream>& stream, u32 offset, u32 size);

	private:
		const AudioFormat mFormat;
		AudioDataInfo mInformation;

		mutable Mutex mMutex;
		TShared<DataStream> mStream;
		u32 mStreamOffset = 0;
		OggVorbisDecoder mVorbisDecoder;
	};

	/** @} */
} // namespace b3d
