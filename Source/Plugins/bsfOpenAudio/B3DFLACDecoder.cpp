//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DFLACDecoder.h"
#include "FileSystem/B3DDataStream.h"

using namespace b3d;

FLAC__StreamDecoderReadStatus StreamRead(const FLAC__StreamDecoder*, FLAC__byte buffer[], size_t* bytes, void* clientData)
{
	FLACDecoderData* data = (FLACDecoderData*)(clientData);

	// Data of other resources may follow the FLAC data
	const size_t dataEnd = (size_t)data->StreamOffset + data->StreamSize;
	const size_t remainingSize = dataEnd - std::min(data->Stream->Tell(), dataEnd);

	i64 count = (i64)data->Stream->Read(buffer, std::min(*bytes, remainingSize));
	if(count > 0)
	{
		*bytes = (size_t)count;
		return FLAC__STREAM_DECODER_READ_STATUS_CONTINUE;
	}

	if(count == 0)
		return FLAC__STREAM_DECODER_READ_STATUS_END_OF_STREAM;

	return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
}

FLAC__StreamDecoderSeekStatus StreamSeek(const FLAC__StreamDecoder*, FLAC__uint64 absoluteByteOffset, void* clientData)
{
	FLACDecoderData* data = (FLACDecoderData*)(clientData);

	data->Stream->Seek(data->StreamOffset + (u32)absoluteByteOffset);
	i64 position = (i64)(data->Stream->Tell() - data->StreamOffset);
	if(position >= 0)
		return FLAC__STREAM_DECODER_SEEK_STATUS_OK;
	else
		return FLAC__STREAM_DECODER_SEEK_STATUS_ERROR;
}

FLAC__StreamDecoderTellStatus StreamTell(const FLAC__StreamDecoder*, FLAC__uint64* absoluteByteOffset, void* clientData)
{
	FLACDecoderData* data = (FLACDecoderData*)(clientData);

	i64 position = (i64)(data->Stream->Tell() - data->StreamOffset);
	if(position >= 0)
	{
		*absoluteByteOffset = position;
		return FLAC__STREAM_DECODER_TELL_STATUS_OK;
	}
	else
	{
		return FLAC__STREAM_DECODER_TELL_STATUS_ERROR;
	}
}

FLAC__StreamDecoderLengthStatus StreamLength(const FLAC__StreamDecoder*, FLAC__uint64* streamLength, void* clientData)
{
	FLACDecoderData* data = (FLACDecoderData*)(clientData);

	*streamLength = data->StreamSize;
	return FLAC__STREAM_DECODER_LENGTH_STATUS_OK;
}

FLAC__bool StreamEof(const FLAC__StreamDecoder*, void* clientData)
{
	FLACDecoderData* data = (FLACDecoderData*)(clientData);

	return data->Stream->Tell() >= (size_t)data->StreamOffset + data->StreamSize;
}

FLAC__StreamDecoderWriteStatus StreamWrite(const FLAC__StreamDecoder*, const FLAC__Frame* frame, const FLAC__int32* const buffer[], void* clientData)
{
	FLACDecoderData* data = (FLACDecoderData*)(clientData);

	if(!data->Output) // Seek
		return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;

	u32 bytesPerSample = data->Info.BitDepth / 8;

	// If we received more data than we need, store it in the overflow buffer
	u32 frameSamples = frame->header.blocksize * frame->header.channels;
	if(data->SamplesToRead < frameSamples)
	{
		u32 numExtraSamples = frameSamples - data->SamplesToRead;
		u32 extraBytes = numExtraSamples * bytesPerSample;
		data->Overflow.reserve(extraBytes);
	}

	B3D_ASSERT(bytesPerSample <= 4);
	for(u32 i = 0; i < frame->header.blocksize; i++)
	{
		for(u32 j = 0; j < frame->header.channels; j++)
		{
			if(data->SamplesToRead > 0)
			{
				memcpy(data->Output, &buffer[j][i], bytesPerSample);

				data->Output += bytesPerSample;
				data->SamplesToRead--;
			}
			else
			{
				u8 sample[4];
				memcpy(sample, &buffer[j][i], bytesPerSample);

				for(u32 k = 0; k < bytesPerSample; k++)
					data->Overflow.push_back(sample[k]);
			}
		}
	}

	return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
}

void StreamMetadata(const FLAC__StreamDecoder*, const FLAC__StreamMetadata* meta, void* clientData)
{
	FLACDecoderData* data = (FLACDecoderData*)(clientData);

	if(meta->type == FLAC__METADATA_TYPE_STREAMINFO)
	{
		data->Info.SampleCount = (u32)meta->data.stream_info.total_samples * meta->data.stream_info.channels;
		data->Info.SampleRate = meta->data.stream_info.sample_rate;
		data->Info.ChannelCount = meta->data.stream_info.channels;
		data->Info.BitDepth = meta->data.stream_info.bits_per_sample;
	}
}

void StreamError(const FLAC__StreamDecoder*, FLAC__StreamDecoderErrorStatus, void* clientData)
{
	FLACDecoderData* data = (FLACDecoderData*)(clientData);
	data->Error = true;
}

FLACDecoder::~FLACDecoder()
{
	Close();
}

bool FLACDecoder::IsValid(const TShared<DataStream>& stream, u32 offset)
{
	stream->Seek(offset);

	FLAC__StreamDecoder* decoder = FLAC__stream_decoder_new();
	if(!decoder)
		return false;

	FLACDecoderData data;
	data.Stream = stream;
	data.StreamOffset = offset;
	data.StreamSize = (u32)(stream->Size() - offset);
	FLAC__stream_decoder_init_stream(decoder, &StreamRead, &StreamSeek, &StreamTell, &StreamLength, &StreamEof, &StreamWrite, nullptr, &StreamError, &data);

	bool valid = FLAC__stream_decoder_process_until_end_of_metadata(decoder) != 0;

	FLAC__stream_decoder_finish(decoder);
	FLAC__stream_decoder_delete(decoder);

	return valid && !data.Error;
}

bool FLACDecoder::Open(const TShared<DataStream>& stream, AudioDataInfo& outInformation, u32 offset, u32 size)
{
	if(stream == nullptr)
		return false;

	stream->Seek(offset);

	mDecoder = FLAC__stream_decoder_new();
	if(mDecoder == nullptr)
	{
		B3D_LOG(Error, LogAudio, "Failed to open a FLAC file.");
		return false;
	}

	mData.Stream = stream;
	mData.StreamOffset = offset;
	mData.StreamSize = size != 0 ? size : (u32)(stream->Size() - offset);
	FLAC__stream_decoder_init_stream(mDecoder, &StreamRead, &StreamSeek, &StreamTell, &StreamLength, &StreamEof, &StreamWrite, &StreamMetadata, &StreamError, &mData);

	if(!FLAC__stream_decoder_process_until_end_of_metadata(mDecoder))
	{
		Close();
		B3D_LOG(Error, LogAudio, "Failed to open a FLAC file.");
		return false;
	}

	outInformation = mData.Info;

	return true;
}

void FLACDecoder::Seek(u32 offset)
{
	mData.Output = nullptr;
	mData.SamplesToRead = 0;
	mData.Overflow.clear();

	FLAC__stream_decoder_seek_absolute(mDecoder, offset);
}

u32 FLACDecoder::Read(u8* outSamples, u32 sampleCount)
{
	u32 overflowSize = (u32)mData.Overflow.size();
	u32 overflowNumSamples = 0;

	u32 bytesPerSample = mData.Info.BitDepth / 8;
	if(overflowSize > 0)
	{
		u32 sampleSize = sampleCount * bytesPerSample;
		if(overflowSize > sampleSize)
		{
			std::copy(mData.Overflow.begin(), mData.Overflow.begin() + sampleSize, outSamples);
			mData.Overflow.erase(mData.Overflow.begin(), mData.Overflow.begin() + sampleSize);

			return sampleCount;
		}
		else
			std::copy(mData.Overflow.begin(), mData.Overflow.end(), outSamples);

		overflowNumSamples = overflowSize / bytesPerSample;
	}

	mData.Output = outSamples + overflowSize;
	mData.SamplesToRead = sampleCount - overflowNumSamples;
	mData.Overflow.clear();

	while(mData.SamplesToRead > 0)
	{
		if(!FLAC__stream_decoder_process_single(mDecoder))
			break;

		if(FLAC__stream_decoder_get_state(mDecoder) == FLAC__STREAM_DECODER_END_OF_STREAM)
			break;
	}

	return sampleCount - mData.SamplesToRead;
}

void FLACDecoder::Close()
{
	if(mDecoder != nullptr)
	{
		FLAC__stream_decoder_finish(mDecoder);
		FLAC__stream_decoder_delete(mDecoder);
		mDecoder = nullptr;
	}
}
