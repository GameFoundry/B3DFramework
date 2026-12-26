//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DSampledAudioClip.h"
#include "FileSystem/B3DDataStream.h"

using namespace b3d;

SampledAudioClip::SampledAudioClip(const TShared<DataStream>& samples, u32 streamSize, u32 sampleCount, const AudioClipCreateInformation& createInformation)
	: AudioClip(samples, streamSize, sampleCount, createInformation)
{ }

void SampledAudioClip::Initialize()
{
	AudioDataInfo information;
	information.BitDepth = mInformation.BitDepth;
	information.ChannelCount = mInformation.ChannelCount;
	information.SampleCount = mSampleCount;
	information.SampleRate = mInformation.Frequency;

	if(mStreamData != nullptr)
	{
		if(mKeepSourceData)
			mSourceData = ReadStreamData();

		const bool isDecodedWhilePlaying = mInformation.ReadMode == AudioReadMode::LoadCompressed && mInformation.Format != AudioFormat::PCM;
		const TShared<AudioSampleReader> sampleReader = B3DMakeShared<AudioSampleReader>(mInformation.Format, information);
		const bool isStreamed = (isDecodedWhilePlaying || mInformation.ReadMode == AudioReadMode::Stream) && ShouldStream(sampleReader->GetInformation());
		if(isStreamed && isDecodedWhilePlaying && (mStreamData->IsFile() || mSourceData != nullptr))
		{
			mStreamData = mSourceData != nullptr ? mSourceData : ReadStreamData();
			mStreamOffset = 0;
		}

		{
			const Lock lock = sampleReader->AcquireLock();
			sampleReader->SetStream(mStreamData, mStreamOffset, mStreamSize);
		}

		if(isStreamed)
			mSampleReader = sampleReader;
		else
		{
			const TShared<MemoryDataStream> samples = B3DMakeShared<MemoryDataStream>((size_t)mSampleCount * (sampleReader->GetInformation().BitDepth / 8));
			sampleReader->Read(samples->Data(), 0, mSampleCount);

			InitializeSamples(samples, sampleReader->GetInformation());

			mStreamData = nullptr;
			mStreamOffset = 0;
			mStreamSize = 0;
		}
	}

	AudioClip::Initialize();
}

TShared<MemoryDataStream> SampledAudioClip::ReadStreamData() const
{
	const TShared<MemoryDataStream> data = B3DMakeShared<MemoryDataStream>(mStreamSize);

	mStreamData->Seek(mStreamOffset);
	const size_t readByteCount = mStreamData->Read(data->Data(), mStreamSize);
	if(readByteCount < mStreamSize)
	{
		B3D_LOG(Error, LogAudio, "Failed to read the data of audio clip '{0}'.", GetName());
		memset(data->Data() + readByteCount, 0, mStreamSize - readByteCount);
	}

	return data;
}

template <class Callback>
void SampledAudioClip::UpdateStream(const Callback& fnUpdateStream)
{
	if(mSampleReader != nullptr)
	{
		const Lock lock = mSampleReader->AcquireLock();

		const TShared<DataStream> previousStream = mStreamData;
		fnUpdateStream();

		if(mStreamData != previousStream)
			mSampleReader->SetStream(mStreamData, mStreamOffset, mStreamSize);
	}
	else
		fnUpdateStream();
}

void SampledAudioClip::OnPackageFileWillChange(const Path& filePath)
{
	UpdateStream([this, &filePath] { AudioClip::OnPackageFileWillChange(filePath); });
}

void SampledAudioClip::OnPackageFileDidChange(const Path& filePath, const TOptional<i64>& dataOffsetChange)
{
	UpdateStream([this, &filePath, &dataOffsetChange] { AudioClip::OnPackageFileDidChange(filePath, dataOffsetChange); });
}

TShared<DataStream> SampledAudioClip::GetSourceStream(u32& outSize)
{
	if(mSourceData != nullptr)
	{
		// The source data may be in use by playback, so its read position cannot be shared
		outSize = (u32)mSourceData->Size();
		return mSourceData->Clone();
	}
	else if(mSampleReader != nullptr)
	{
		const Lock lock = mSampleReader->AcquireLock();
		return OpenStoredData(outSize);
	}
	else
		return OpenStoredData(outSize);
}
