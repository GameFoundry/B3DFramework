//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DAudioSampleReader.h"
#include "FileSystem/B3DDataStream.h"

using namespace b3d;

AudioSampleReader::AudioSampleReader(AudioFormat format, const AudioDataInfo& information)
	: mFormat(format), mInformation(information)
{
	if(mFormat == AudioFormat::VORBIS)
		mInformation.BitDepth = 16;
}

void AudioSampleReader::SetStream(const TShared<DataStream>& stream, u32 offset, u32 size)
{
	mStream = stream;
	mStreamOffset = offset;

	if(mFormat != AudioFormat::VORBIS)
		return;

	AudioDataInfo decodedInformation;
	if(!mVorbisDecoder.Open(stream, decodedInformation, offset, size))
		B3D_LOG(Error, LogAudio, "Failed to decode an audio clip. It will be silent.");
}

void AudioSampleReader::Read(u8* outSamples, u32 offset, u32 count)
{
	const u32 bytesPerSample = mInformation.BitDepth / 8;
	const size_t requestedByteCount = (size_t)count * bytesPerSample;
	size_t readByteCount = 0;

	{
		Lock lock(mMutex);

		if(mFormat == AudioFormat::VORBIS)
		{
			mVorbisDecoder.Seek(offset);
			readByteCount = (size_t)mVorbisDecoder.Read(outSamples, count) * bytesPerSample;
		}
		else if(mStream != nullptr)
		{
			mStream->Seek(mStreamOffset + (size_t)offset * bytesPerSample);
			readByteCount = mStream->Read(outSamples, requestedByteCount);
		}
	}

	if(readByteCount < requestedByteCount)
		memset(outSamples + readByteCount, 0, requestedByteCount - readByteCount);
}
