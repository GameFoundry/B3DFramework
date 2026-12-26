//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"

namespace b3d
{
	/** @addtogroup Audio-Internal
	 *  @{
	 */

	/** Interface used for implementations that parse audio formats into a set of PCM samples. */
	class AudioDecoder
	{
	public:
		virtual ~AudioDecoder() = default;

		/**
		 * Attempts to open audio data from the provided stream. Must be called before any reads or seeks.
		 *
		 * @param	stream			Data stream audio data is stored in.
		 * @param	outInformation	Information describing the audio in the stream.
		 * @param	offset			Offset at which audio data in the stream begins, in bytes.
		 * @param	size			Size of the audio data in bytes, or zero if it extends to the end of the stream.
		 * @return					True if the data is valid, false otherwise.
		 */
		virtual bool Open(const TShared<DataStream>& stream, AudioDataInfo& outInformation, u32 offset = 0, u32 size = 0) = 0;

		/**
		 * Moves the read pointer to the specified offset. Any further Read() calls will read from this location. User must
		 * ensure not to seek past the end of the data.
		 *
		 * @param	offset	Offset to move the pointer to, in number of samples (including all channels).
		 */
		virtual void Seek(u32 offset) = 0;

		/**
		 * Reads a set of samples from the audio data. All values are returned as signed values.
		 *
		 * @param	outSamples		Pre-allocated buffer to store the samples in.
		 * @param	sampleCount		Number of samples to read (including all channels).
		 * @return					Number of samples that were actually read. Less than requested if the end of the data was
		 *							reached, or the data is corrupt.
		 */
		virtual u32 Read(u8* outSamples, u32 sampleCount) = 0;

		/**
		 * Checks if the provided stream contains valid audio data for the current format. You should check this before
		 * calling Open().
		 *
		 * @param	stream	Stream to check.
		 * @param	offset	Offset at which audio data in the stream begins, in bytes.
		 * @return			True if the data is valid, false otherwise.
		 */
		virtual bool IsValid(const TShared<DataStream>& stream, u32 offset = 0) = 0;
	};

	/** @} */
} // namespace b3d
