//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DOAAudioClip.h"
#include "FileSystem/B3DDataStream.h"
#include "B3DOAAudio.h"
#include "AL/al.h"

using namespace b3d;

OAAudioClip::OAAudioClip(const TShared<DataStream>& samples, u32 streamSize, u32 sampleCount, const AudioClipCreateInformation& createInformation)
	: SampledAudioClip(samples, streamSize, sampleCount, createInformation)
{}

OAAudioClip::~OAAudioClip()
{
	if(mBufferId != (u32)-1)
		alDeleteBuffers(1, &mBufferId);
}

void OAAudioClip::InitializeSamples(const TShared<MemoryDataStream>& samples, const AudioDataInfo& information)
{
	alGenBuffers(1, &mBufferId);
	GetOAAudio().WriteToOpenALBuffer(mBufferId, samples->Data(), information);
}
