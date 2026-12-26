//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DAudioDecoder.h"
#include "vorbis/vorbisfile.h"

namespace b3d
{
	/** @addtogroup Audio-Internal
	 *  @{
	 */

	/** Range of a stream that an Ogg Vorbis decoder reads from. */
	struct OggDecoderData
	{
		OggDecoderData() = default;
		OggDecoderData(const TShared<DataStream>& stream, u32 offset, u32 size);

		TShared<DataStream> Stream;
		u32 Offset = 0; /**< Offset at which the Ogg data starts, in bytes. */
		u32 Size = 0; /**< Size of the Ogg data, in bytes. */
	};

	/** Used for reading Ogg Vorbis audio data. Samples are always decoded to 16 bits. */
	class OggVorbisDecoder : public AudioDecoder
	{
	public:
		OggVorbisDecoder();
		~OggVorbisDecoder();

		bool Open(const TShared<DataStream>& stream, AudioDataInfo& outInformation, u32 offset = 0, u32 size = 0) override;
		u32 Read(u8* outSamples, u32 sampleCount) override;
		void Seek(u32 offset) override;
		bool IsValid(const TShared<DataStream>& stream, u32 offset = 0) override;

	private:
		/** Closes the currently open file, if any. */
		void Close();

		OggDecoderData mDecoderData;
		OggVorbis_File mOggVorbisFile;
		u32 mChannelCount = 0;
	};

	/** @} */
} // namespace b3d
