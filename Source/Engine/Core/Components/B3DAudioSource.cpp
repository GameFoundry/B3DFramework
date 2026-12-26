//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Components/B3DAudioSource.h"

#include "Audio/B3DAudio.h"
#include "Scene/B3DSceneObject.h"
#include "Utility/B3DTime.h"
#include "RTTI/B3DAudioSourceRTTI.h"

using namespace b3d;

AudioSource::AudioSource(const HSceneObject& parent)
	: Component(parent)
{
	SetName("AudioSource");

	mNotifyFlags = TCF_Transform;
}

AudioSource::AudioSource()
	: AudioSource(nullptr)
{ }

void AudioSource::SetClip(const HAudioClip& clip)
{
	if(mAudioClip == clip)
		return;

	mAudioClip = clip;
	mPlaysWhenLoaded = false;
	MarkListenerResourcesDirty();

	if(mImplementation != nullptr)
		ApplyClip();
}

void AudioSource::SetVolume(float volume)
{
	volume = Math::Clamp01(volume);

	if(mVolume == volume)
		return;

	mVolume = volume;

	if(mImplementation != nullptr)
		mImplementation->SetVolume(volume);
}

void AudioSource::SetPitch(float pitch)
{
	if(mPitch == pitch)
		return;

	mPitch = pitch;

	if(mImplementation != nullptr)
		mImplementation->SetPitch(pitch);
}

void AudioSource::SetIsLooping(bool loop)
{
	if(mLoop == loop)
		return;

	mLoop = loop;

	if(mImplementation != nullptr)
		mImplementation->SetIsLooping(loop);
}

void AudioSource::SetPriority(u32 priority)
{
	if(mPriority == priority)
		return;

	mPriority = priority;

	if(mImplementation != nullptr)
		mImplementation->SetPriority(priority);
}

void AudioSource::SetMinDistance(float distance)
{
	if(mMinDistance == distance)
		return;

	mMinDistance = distance;

	if(mImplementation != nullptr)
		mImplementation->SetMinDistance(distance);
}

void AudioSource::SetAttenuation(float attenuation)
{
	if(mAttenuation == attenuation)
		return;

	mAttenuation = attenuation;

	if(mImplementation != nullptr)
		mImplementation->SetAttenuation(attenuation);
}

void AudioSource::Play()
{
	if(mImplementation == nullptr)
		return;

	if(mIsClipApplied)
		mImplementation->Play();
	else
		mPlaysWhenLoaded = true;
}

void AudioSource::Pause()
{
	mPlaysWhenLoaded = false;

	if(mImplementation != nullptr)
		mImplementation->Pause();
}

void AudioSource::Stop()
{
	mPlaysWhenLoaded = false;

	if(mImplementation != nullptr)
		mImplementation->Stop();
}

void AudioSource::SetTime(float time)
{
	if(mImplementation != nullptr)
		mImplementation->SetTime(time);
}

float AudioSource::GetTime() const
{
	if(mImplementation != nullptr)
		return mImplementation->GetTime();

	return 0.0f;
}

AudioSourceState AudioSource::GetState() const
{
	if(mImplementation != nullptr)
		return mImplementation->GetState();

	return AudioSourceState::Stopped;
}

void AudioSource::OnDestroyed()
{
	DestroyInternal();
}

void AudioSource::OnDisabled()
{
	DestroyInternal();
}

void AudioSource::OnEnabled()
{
	RestoreInternal();

	if(mPlayOnStart)
		Play();
}

void AudioSource::OnTransformChanged(TransformChangedFlags flags)
{
	if(!GetEnabled())
		return;

	if((flags & (TCF_Parent | TCF_Transform)) != 0)
		UpdateTransform();
}

void AudioSource::Update()
{
	const Vector3 worldPosition = SO()->GetTransform().GetPosition();
	const float frameDelta = ::GetTime().GetFrameDelta();
	const Vector3 velocity = frameDelta > 0.0f ? (worldPosition - mLastPosition) / frameDelta : Vector3::kZero;
	mLastPosition = worldPosition;

	if(velocity == mVelocity)
		return;

	mVelocity = velocity;

	if(mImplementation != nullptr)
		mImplementation->SetVelocity(velocity);
}

void AudioSource::RestoreInternal()
{
	if(mImplementation == nullptr)
		mImplementation = Audio::Instance().CreateSource();

	// Note: Merge into one call to avoid many virtual function calls
	ApplyClip();
	mImplementation->SetVolume(mVolume);
	mImplementation->SetPitch(mPitch);
	mImplementation->SetIsLooping(mLoop);
	mImplementation->SetPriority(mPriority);
	mImplementation->SetMinDistance(mMinDistance);
	mImplementation->SetAttenuation(mAttenuation);

	// The object may have been moved while the source was disabled, which must not count as velocity
	mLastPosition = SO()->GetTransform().GetPosition();
	mVelocity = Vector3::kZero;
	mImplementation->SetVelocity(mVelocity);

	UpdateTransform();
}

void AudioSource::DestroyInternal()
{
	// This should release the last reference and destroy the internal listener
	mImplementation = nullptr;
	mIsClipApplied = false;
	mPlaysWhenLoaded = false;
}

void AudioSource::ApplyClip()
{
	// Checked before the clip is set, as it may finish loading at any time. In that case NotifyResourceLoaded() sets it again.
	const bool isClipReady = mAudioClip == nullptr || mAudioClip.IsLoaded();

	mImplementation->SetClip(mAudioClip);
	mIsClipApplied = isClipReady;
}

void AudioSource::UpdateTransform()
{
	mImplementation->SetTransform(SO()->GetTransform());
}

void AudioSource::GetListenerResources(Vector<HResource>& resources)
{
	if(mAudioClip != nullptr)
		resources.push_back(mAudioClip);
}

void AudioSource::NotifyResourceLoaded(const HResource& resource)
{
	if(mImplementation == nullptr || mIsClipApplied)
		return;

	ApplyClip();

	if(mPlaysWhenLoaded)
		Play();

	mPlaysWhenLoaded = false;
}

void AudioSource::NotifyResourceChanged(const HResource& resource)
{
	if(mImplementation == nullptr)
		return;

	const AudioSourceState state = GetState();
	const float time = GetTime();

	ApplyClip();
	SetTime(time);

	if(state != AudioSourceState::Stopped)
		Play();

	if(state == AudioSourceState::Paused)
		Pause();
}

RTTIType* AudioSource::GetRttiStatic()
{
	return AudioSourceRTTI::Instance();
}

RTTIType* AudioSource::GetRtti() const
{
	return AudioSource::GetRttiStatic();
}
