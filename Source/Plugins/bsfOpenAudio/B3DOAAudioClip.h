//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DOAPrerequisites.h"
#include "B3DSampledAudioClip.h"

namespace b3d
{
	/** @addtogroup OpenAudio
	 *  @{
	 */

	/** OpenAudio implementation of an AudioClip. */
	class OAAudioClip : public SampledAudioClip
	{
	public:
		OAAudioClip(const TShared<DataStream>& samples, u32 streamSize, u32 sampleCount, const AudioClipCreateInformation& createInformation);
		virtual ~OAAudioClip();

		/** @name Internal
		 *  @{
		 */

		/** Returns the internal OpenAL buffer. Only valid if the audio clip isn't streamed. */
		u32 GetOpenALBuffer() const { return mBufferId; }

		/** @} */
	protected:
		void InitializeSamples(const TShared<MemoryDataStream>& samples, const AudioDataInfo& information) override;

	private:
		u32 mBufferId = (u32)-1;
	};

	/** @} */
} // namespace b3d
