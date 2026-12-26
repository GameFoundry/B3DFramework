//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DOggVorbisDecoder.h"
#include "FileSystem/B3DDataStream.h"
#include <vorbis/codec.h>

using namespace b3d;

namespace
{
	size_t OggRead(void* buffer, size_t elementSize, size_t elementCount, void* userData)
	{
		const OggDecoderData& decoderData = *static_cast<OggDecoderData*>(userData);

		// Data of other resources may follow the Ogg data
		const size_t dataEnd = (size_t)decoderData.Offset + decoderData.Size;
		const size_t position = decoderData.Stream->Tell();
		if(position >= dataEnd)
			return 0;

		return decoderData.Stream->Read(buffer, std::min(elementSize * elementCount, dataEnd - position));
	}

	int OggSeek(void* userData, ogg_int64_t offset, int origin)
	{
		const OggDecoderData& decoderData = *static_cast<OggDecoderData*>(userData);
		switch(origin)
		{
		case SEEK_SET:
			offset += decoderData.Offset;
			break;
		case SEEK_CUR:
			offset += (ogg_int64_t)decoderData.Stream->Tell();
			break;
		case SEEK_END:
			offset += (ogg_int64_t)decoderData.Offset + decoderData.Size;
			break;
		default:
			return -1;
		}

		decoderData.Stream->Seek((size_t)offset);
		return 0;
	}

	long OggTell(void* userData)
	{
		const OggDecoderData& decoderData = *static_cast<OggDecoderData*>(userData);
		return (long)(decoderData.Stream->Tell() - decoderData.Offset);
	}

	const ov_callbacks kOggCallbacks = { &OggRead, &OggSeek, nullptr, &OggTell };
}

OggDecoderData::OggDecoderData(const TShared<DataStream>& stream, u32 offset, u32 size)
	: Stream(stream), Offset(offset), Size(size != 0 ? size : (u32)(stream->Size() - offset))
{ }

OggVorbisDecoder::OggVorbisDecoder()
{
	mOggVorbisFile.datasource = nullptr;
}

OggVorbisDecoder::~OggVorbisDecoder()
{
	Close();
}

bool OggVorbisDecoder::IsValid(const TShared<DataStream>& stream, u32 offset)
{
	stream->Seek(offset);

	OggDecoderData decoderData(stream, offset, 0);
	OggVorbis_File file;
	if(ov_test_callbacks(&decoderData, &file, nullptr, 0, kOggCallbacks) != 0)
		return false;

	ov_clear(&file);
	return true;
}

bool OggVorbisDecoder::Open(const TShared<DataStream>& stream, AudioDataInfo& outInformation, u32 offset, u32 size)
{
	Close();

	if(stream == nullptr)
		return false;

	stream->Seek(offset);
	mDecoderData = OggDecoderData(stream, offset, size);

	if(ov_open_callbacks(&mDecoderData, &mOggVorbisFile, nullptr, 0, kOggCallbacks) < 0)
	{
		mOggVorbisFile.datasource = nullptr;

		B3D_LOG(Error, LogAudio, "Failed to open Ogg Vorbis file.");
		return false;
	}

	const vorbis_info* const vorbisInformation = ov_info(&mOggVorbisFile, -1);
	mChannelCount = (u32)vorbisInformation->channels;

	outInformation.ChannelCount = mChannelCount;
	outInformation.SampleRate = (u32)vorbisInformation->rate;
	outInformation.SampleCount = (u32)ov_pcm_total(&mOggVorbisFile, -1) * mChannelCount;
	outInformation.BitDepth = 16;

	return true;
}

void OggVorbisDecoder::Close()
{
	if(mOggVorbisFile.datasource != nullptr)
		ov_clear(&mOggVorbisFile);

	mOggVorbisFile.datasource = nullptr;
}

void OggVorbisDecoder::Seek(u32 offset)
{
	if(mOggVorbisFile.datasource == nullptr)
		return;

	// Seeking is expensive even if it doesn't move the position, and data is mostly read in order
	const ogg_int64_t frame = offset / mChannelCount;
	if(ov_pcm_tell(&mOggVorbisFile) != frame)
		ov_pcm_seek(&mOggVorbisFile, frame);
}

u32 OggVorbisDecoder::Read(u8* outSamples, u32 sampleCount)
{
	if(mOggVorbisFile.datasource == nullptr)
		return 0;

	u32 readSampleCount = 0;
	while(readSampleCount < sampleCount)
	{
		const int remainingByteCount = (int)((sampleCount - readSampleCount) * sizeof(i16));
		const long readByteCount = ov_read(&mOggVorbisFile, (char*)outSamples + readSampleCount * sizeof(i16), remainingByteCount, 0, 2, 1, nullptr);

		if(readByteCount == OV_HOLE) // Corrupt data was skipped, following reads continue after it
			continue;

		if(readByteCount <= 0)
			break;

		readSampleCount += (u32)readByteCount / sizeof(i16);
	}

	return readSampleCount;
}
