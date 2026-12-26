//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "GpuBackend/Allocators/B3DGpuResource.h"
#include "GpuBackend/B3DGpuResourceManager.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "GpuBackend/B3DGpuVirtualMemory.h"

namespace b3d
{
	GpuRelocationLock::GpuRelocationLock(GpuDevice& device, TShared<render::RenderProxy> owner, std::atomic<u32>& lockCount)
		: mOwner(std::move(owner)), mLockCount(&lockCount)
	{
		B3D_ASSERT(mOwner != nullptr);

		Lock lock = device.AcquireRelocationMutex();
		++lockCount;
	}

	GpuRelocationLock::GpuRelocationLock(GpuRelocationLock&& other) noexcept
		: mOwner(std::move(other.mOwner)), mLockCount(std::exchange(other.mLockCount, nullptr))
	{ }

	GpuRelocationLock& GpuRelocationLock::operator=(GpuRelocationLock&& other) noexcept
	{
		if(this != &other)
		{
			Release();

			mOwner = std::move(other.mOwner);
			mLockCount = std::exchange(other.mLockCount, nullptr);
		}

		return *this;
	}

	GpuRelocationLock::~GpuRelocationLock()
	{
		Release();
	}

	void GpuRelocationLock::Release()
	{
		if(mLockCount)
		{
			--(*mLockCount);
			mLockCount = nullptr;
			mOwner = nullptr;
		}
	}

	IGpuResource::IGpuResource(GpuResourceManager* owner, const StringView& name)
		: mOwner(owner)
	{
		B3D_ASSERT(owner != nullptr && "Manager-owned IGpuResource must be constructed with a non-null GpuResourceManager.");
#if B3D_BUILD_TYPE_DEVELOPMENT
		mDebugName = name;
#else
		(void)name;
#endif
	}

	IGpuResource::~IGpuResource()
	{
		B3D_ASSERT((mOwner == nullptr || mDestroyRequested) && "Manager-owned IGpuResource destructed without Destroy() being called first.");
	}

	void IGpuResource::NotifyBound()
	{
		Lock lock(mMutex);
		B3D_ASSERT((!mDestroyRequested || mPinCount > 0) && "Binding a destroyed resource that no pin keeps alive.");
		mBoundCount++;
	}

	void IGpuResource::NotifyUsed(GpuQueueId queueId, GpuAccessFlags useFlags)
	{
		Lock lock(mMutex);
		B3D_ASSERT(useFlags != GpuAccessFlag::None);
		B3D_ASSERT(queueId.Id < kMaximumGpuQueueCount);
		mUsedCount++;

		if(useFlags.IsSet(GpuAccessFlag::Read))
		{
			B3D_ASSERT(mReadUses[queueId.Id] < 255 && "Resource used in too many command buffers at once.");
			mReadUses[queueId.Id]++;
		}

		if(useFlags.IsSet(GpuAccessFlag::Write))
		{
			B3D_ASSERT(mWriteUses[queueId.Id] < 255 && "Resource used in too many command buffers at once.");
			mWriteUses[queueId.Id]++;
			mWriteVersion++;
		}

		OnNotifyUsed(queueId, useFlags);
	}

	void IGpuResource::NotifySubmitted(GpuQueueId queueId, GpuAccessFlags access, u64 fenceValue)
	{
		if(access.IsSet(GpuAccessFlag::Read))
			mLastReadFenceValues[queueId.Id] = fenceValue;

		if(access.IsSet(GpuAccessFlag::Write))
			mLastWriteFenceValues[queueId.Id] = fenceValue;
	}

	void IGpuResource::NotifyDone(GpuQueueId queueId, GpuAccessFlags useFlags)
	{
		bool destroyImmediately;
		{
			Lock lock(mMutex);
			B3D_ASSERT(mUsedCount > 0);
			B3D_ASSERT(mBoundCount > 0);

			mUsedCount--;
			mBoundCount--;

			if(useFlags.IsSet(GpuAccessFlag::Read))
			{
				B3D_ASSERT(mReadUses[queueId.Id] > 0);
				mReadUses[queueId.Id]--;
			}

			if(useFlags.IsSet(GpuAccessFlag::Write))
			{
				B3D_ASSERT(mWriteUses[queueId.Id] > 0);
				mWriteUses[queueId.Id]--;
			}

			OnNotifyDone(queueId, useFlags);

			destroyImmediately = mBoundCount == 0 && mPinCount == 0 && mDestroyRequested;
		}

		// Safe to check outside of mutex — once queued for destruction, mDestroyRequested cannot be cleared.
		if(destroyImmediately)
			DestroyImmediately();
	}

	GpuQueueMask IGpuResource::GetUseInfo(GpuAccessFlags useFlags) const
	{
		GpuQueueMask mask = GpuQueueMask::kNone;
		Lock lock(mMutex);

		for(u32 queueIndex = 0; queueIndex < kMaximumGpuQueueCount; queueIndex++)
		{
			if(useFlags.IsSet(GpuAccessFlag::Read) && mReadUses[queueIndex] > 0)
				mask |= GpuQueueId(queueIndex);

			if(useFlags.IsSet(GpuAccessFlag::Write) && mWriteUses[queueIndex] > 0)
				mask |= GpuQueueId(queueIndex);
		}

		return mask;
	}

	void IGpuResource::NotifyUnbound()
	{
		bool destroyImmediately;
		{
			Lock lock(mMutex);
			B3D_ASSERT(mBoundCount > 0);

			mBoundCount--;

			destroyImmediately = mBoundCount == 0 && mPinCount == 0 && mDestroyRequested;
		}

		if(destroyImmediately)
			DestroyImmediately();
	}

	void IGpuResource::NotifyPinned()
	{
		Lock lock(mMutex);
		B3D_ASSERT(!mDestroyRequested);
		mPinCount++;
	}

	void IGpuResource::NotifyUnpinned()
	{
		bool destroyImmediately;
		{
			Lock lock(mMutex);
			B3D_ASSERT(mPinCount > 0);

			mPinCount--;

			destroyImmediately = mBoundCount == 0 && mPinCount == 0 && mDestroyRequested;
		}

		if(destroyImmediately)
			DestroyImmediately();
	}

	void IGpuResource::NotifyTransfersQueued()
	{
		mQueuedTransfersCount.fetch_add(1, std::memory_order_relaxed);
	}

	void IGpuResource::NotifyTransfersDequeued()
	{
		[[maybe_unused]] const u32 previousCount = mQueuedTransfersCount.fetch_sub(1, std::memory_order_release);
		B3D_ASSERT(previousCount > 0);
	}

	void IGpuResource::NotifyPageMappingQueued(bool isAdd)
	{
		std::atomic<u32>& count = isAdd ? mQueuedPageMappingAddCount : mQueuedPageMappingRemovalCount;
		count.fetch_add(1, std::memory_order_relaxed);
	}

	void IGpuResource::NotifyPageMappingDequeued(bool isAdd)
	{
		std::atomic<u32>& count = isAdd ? mQueuedPageMappingAddCount : mQueuedPageMappingRemovalCount;
		[[maybe_unused]] const u32 previousCount = count.fetch_sub(1, std::memory_order_release);
		B3D_ASSERT(previousCount > 0);
	}

	GpuQueueFenceValues IGpuResource::GetRequiredQueueWaits(GpuAccessFlags access) const
	{
		// A read waits for the writes, a write for the reads too
		GpuQueueFenceValues waits = mLastWriteFenceValues;
		if(access.IsSet(GpuAccessFlag::Write))
		{
			for(u32 queueIndex = 0; queueIndex < kMaximumGpuQueueCount; queueIndex++)
				waits[queueIndex] = std::max(waits[queueIndex], mLastReadFenceValues[queueIndex]);
		}

		return waits;
	}

	void IGpuResource::Destroy()
	{
		B3D_ASSERT(mOwner != nullptr && "Destroy() called on an IGpuResource that has no owning GpuResourceManager.");

		bool destroy;
		{
			Lock lock(mMutex);
			B3D_ASSERT(!mDestroyRequested && "IGpuResource::Destroy() called more than once.");

			mDestroyRequested = true;
			destroy = mBoundCount == 0 && mPinCount == 0;
		}

		if(destroy)
			DestroyImmediately();
	}

	void IGpuResource::DestroyImmediately()
	{
		OnWillDestroy();
		mOwner->Destroy(this);
	}

	IGpuImageResource::IGpuImageResource(GpuResourceManager* owner, const StringView& name, u32 faceCount, u32 mipLevelCount, GpuTextureAspectFlags aspectMask)
		: IGpuResource(owner, name), mFaceCount(faceCount), mMipLevelCount(mipLevelCount), mFullRange(0, mipLevelCount, 0, faceCount, aspectMask)
	{
		CreateSubresources();
	}

	IGpuImageResource::IGpuImageResource(u32 faceCount, u32 mipLevelCount, GpuTextureAspectFlags aspectMask)
		: mFaceCount(faceCount), mMipLevelCount(mipLevelCount), mFullRange(0, mipLevelCount, 0, faceCount, aspectMask)
	{
		CreateSubresources();
	}

	IGpuImageResource::~IGpuImageResource()
	{
		const u32 subresourceCount = GetSubresourceCount() + 1;
		for(u32 subresourceIndex = 0; subresourceIndex < subresourceCount; subresourceIndex++)
			B3D_ASSERT(!mSubresources[subresourceIndex].IsBound()); // Image being freed while its subresources are still bound somewhere

		B3DDeleteMultiple(mSubresources, subresourceCount);
	}

	void IGpuImageResource::CreateSubresources()
	{
		B3D_ASSERT(mFullRange.AspectMask);

		mSubresources = B3DNewMultiple<GpuImageSubresource>(GetSubresourceCount() + 1);
		mHasUniformNativeLayout = mFullRange.HasSingleAspect();
	}

	void IGpuImageResource::InitializeNativeLayout(GpuTextureAspectFlags aspects, u32 nativeLayout)
	{
		for(GpuTextureAspectFlag aspect : kGpuTextureAspects)
		{
			if(!aspects.IsSet(aspect))
				continue;

			for(u32 mipLevel = 0; mipLevel < mMipLevelCount; mipLevel++)
			{
				for(u32 face = 0; face < mFaceCount; face++)
					GetSubresource(face, mipLevel, aspect)->NativeLayout = nativeLayout;
			}
		}

		// Only read while the image is uniform, which requires a single aspect
		GetFullRangeSubresource()->NativeLayout = nativeLayout;
	}

	bool IGpuImageResource::IsFullRange(const GpuTextureSubresourceRange& range) const
	{
		return range.BaseMipLevel == 0 && range.MipLevelCount >= mMipLevelCount &&
			range.BaseArrayLayer == 0 && range.ArrayLayerCount >= mFaceCount &&
			(range.AspectMask & mFullRange.AspectMask) == mFullRange.AspectMask;
	}

	u32 IGpuImageResource::GetNativeLayout(u32 face, u32 mipLevel, GpuTextureAspectFlag aspect) const
	{
		if(mHasUniformNativeLayout)
			return GetFullRangeSubresource()->NativeLayout;

		return GetSubresource(face, mipLevel, aspect)->NativeLayout;
	}

	void IGpuImageResource::SetNativeLayout(const GpuTextureSubresourceRange& range, u32 nativeLayout)
	{
		if(mHasUniformNativeLayout)
		{
			if(IsFullRange(range))
			{
				GetFullRangeSubresource()->NativeLayout = nativeLayout;
				return;
			}

			// TODO When streaming textures, track a single native layout for a contiguous range of resident mips that share it.
			// Copy the full-range layout into every subresource, and switch to per-subresource layouts
			const u32 fullRangeNativeLayout = GetFullRangeSubresource()->NativeLayout;
			const u32 subresourceCount = GetSubresourceCount();
			for(u32 subresourceIndex = 0; subresourceIndex < subresourceCount; subresourceIndex++)
				mSubresources[subresourceIndex].NativeLayout = fullRangeNativeLayout;

			mHasUniformNativeLayout = false;
		}

		for(GpuTextureAspectFlag aspect : { GpuTextureAspectFlag::Color, GpuTextureAspectFlag::Depth, GpuTextureAspectFlag::Stencil })
		{
			if(!range.AspectMask.IsSet(aspect))
				continue;

			for(u32 face = range.BaseArrayLayer; face < range.BaseArrayLayer + range.ArrayLayerCount; face++)
			{
				for(u32 mipLevel = range.BaseMipLevel; mipLevel < range.BaseMipLevel + range.MipLevelCount; mipLevel++)
					GetSubresource(face, mipLevel, aspect)->NativeLayout = nativeLayout;
			}
		}
	}

	GpuTextureSubresourceRange IGpuImageResource::GetRange(const TextureSurface& surface) const
	{
		B3D_ASSERT(surface.Face < mFaceCount && surface.MipLevel < mMipLevelCount);

		return GpuBackendUtility::GetSurfaceRange(mFullRange, surface);
	}

	u32 IGpuImageResource::GetSubresourceIndex(u32 face, u32 mipLevel, GpuTextureAspectFlag aspect) const
	{
		B3D_ASSERT(face < mFaceCount && mipLevel < mMipLevelCount);
		B3D_ASSERT(mFullRange.AspectMask.IsSet(aspect));

		u32 aspectIndex = 0;
		for(GpuTextureAspectFlag availableAspect : kGpuTextureAspects)
		{
			if(availableAspect == aspect)
				break;

			if(mFullRange.AspectMask.IsSet(availableAspect))
				aspectIndex++;
		}

		return aspectIndex * mFaceCount * mMipLevelCount + mipLevel * mFaceCount + face;
	}

	GpuImageSubresource* IGpuImageResource::GetSubresource(u32 face, u32 mipLevel, GpuTextureAspectFlag aspect) const
	{
		return &mSubresources[GetSubresourceIndex(face, mipLevel, aspect)];
	}

	GpuQueueMask IGpuImageResource::GetSubresourceUseInfo(u32 face, u32 mipLevel, GpuAccessFlags useFlags) const
	{
		GpuQueueMask useMask = GpuQueueMask::kNone;
		for(GpuTextureAspectFlag aspect : kGpuTextureAspects)
		{
			if(!mFullRange.AspectMask.IsSet(aspect))
				continue;

			useMask |= GetSubresource(face, mipLevel, aspect)->GetUseInfo(useFlags);
		}

		return useMask | GetFullRangeSubresource()->GetUseInfo(useFlags);
	}

	render::GpuImageLayout IGpuImageResource::ConsumeRestingTransition()
	{
		return std::exchange(mRestingTransitionLayout, render::GpuImageLayout::Undefined);
	}

	void IGpuImageResource::SetVirtualLayout(const GpuVirtualTextureLayout& layout)
	{
		B3D_ASSERT(mVirtualLayout == nullptr && layout.IsValid());
		mVirtualLayout = B3DMakeUnique<GpuVirtualTextureLayout>(layout);
	}

	u32 IGpuImageResource::GetSubresourceBoundCount(u32 face, u32 mipLevel) const
	{
		u32 boundCount = 0;
		for(GpuTextureAspectFlag aspect : kGpuTextureAspects)
		{
			if(mFullRange.AspectMask.IsSet(aspect))
				boundCount += GetSubresource(face, mipLevel, aspect)->GetBoundCount();
		}

		return boundCount + GetFullRangeSubresource()->GetBoundCount();
	}

	u32 IGpuImageResource::GetSubresourceUseCount(u32 face, u32 mipLevel) const
	{
		u32 useCount = 0;
		for(GpuTextureAspectFlag aspect : kGpuTextureAspects)
		{
			if(mFullRange.AspectMask.IsSet(aspect))
				useCount += GetSubresource(face, mipLevel, aspect)->GetUseCount();
		}

		return useCount + GetFullRangeSubresource()->GetUseCount();
	}

	bool IGpuImageResource::HasSubresourceBeenWritten(u32 face, u32 mipLevel) const
	{
		for(GpuTextureAspectFlag aspect : kGpuTextureAspects)
		{
			if(mFullRange.AspectMask.IsSet(aspect) && GetSubresource(face, mipLevel, aspect)->HasBeenWritten())
				return true;
		}

		return GetFullRangeSubresource()->HasBeenWritten();
	}

	void IGpuImageResource::NotifyWrittenOutsideCommandBuffers()
	{
		IGpuResource::NotifyWrittenOutsideCommandBuffers();
		GetFullRangeSubresource()->NotifyWrittenOutsideCommandBuffers();
	}

	void IGpuImageResource::NotifySubresourceWrittenOutsideCommandBuffers(u32 face, u32 mipLevel)
	{
		IGpuResource::NotifyWrittenOutsideCommandBuffers();

		for(GpuTextureAspectFlag aspect : kGpuTextureAspects)
		{
			if(mFullRange.AspectMask.IsSet(aspect))
				GetSubresource(face, mipLevel, aspect)->NotifyWrittenOutsideCommandBuffers();
		}
	}

#if B3D_BUILD_TYPE_DEVELOPMENT
	void IGpuBufferResource::InitializeSuballocationTracking(u32 suballocationCount, u32 suballocationSize)
	{
		Lock lock(mMutex);

		mSuballocationSize = suballocationSize;

		// Only track if there are multiple suballocations (single suballocation falls back to whole-buffer tracking)
		if(suballocationCount > 1)
		{
			mSuballocationStates.Clear();
			for(u32 subIndex = 0; subIndex < suballocationCount; ++subIndex)
				mSuballocationStates.Add(SuballocationTrackingState{});
		}
	}

	void IGpuBufferResource::NotifySuballocationBound(u32 suballocationIndex)
	{
		Lock lock(mMutex);
		if(mSuballocationStates.Empty())
			return; // Single suballocation, use existing whole-buffer tracking

		B3D_ASSERT(suballocationIndex < mSuballocationStates.Size());
		mSuballocationStates[suballocationIndex].BoundCount++;
	}

	void IGpuBufferResource::NotifySuballocationUsed(u32 suballocationIndex)
	{
		Lock lock(mMutex);
		if(mSuballocationStates.Empty())
			return;

		B3D_ASSERT(suballocationIndex < mSuballocationStates.Size());
		mSuballocationStates[suballocationIndex].UseCount++;
	}

	void IGpuBufferResource::NotifySuballocationDone(u32 suballocationIndex)
	{
		Lock lock(mMutex);
		if(mSuballocationStates.Empty())
			return;

		B3D_ASSERT(suballocationIndex < mSuballocationStates.Size());
		B3D_ASSERT(mSuballocationStates[suballocationIndex].UseCount > 0);
		B3D_ASSERT(mSuballocationStates[suballocationIndex].BoundCount > 0);
		mSuballocationStates[suballocationIndex].UseCount--;
		mSuballocationStates[suballocationIndex].BoundCount--;
	}

	void IGpuBufferResource::NotifySuballocationUnbound(u32 suballocationIndex)
	{
		Lock lock(mMutex);
		if(mSuballocationStates.Empty())
			return;

		B3D_ASSERT(suballocationIndex < mSuballocationStates.Size());
		B3D_ASSERT(mSuballocationStates[suballocationIndex].BoundCount > 0);
		mSuballocationStates[suballocationIndex].BoundCount--;
	}

	bool IGpuBufferResource::IsSuballocationBound(u32 suballocationIndex) const
	{
		Lock lock(mMutex);
		if(mSuballocationStates.Empty())
			return mBoundCount > 0; // Fall back to whole-buffer tracking

		B3D_ASSERT(suballocationIndex < mSuballocationStates.Size());
		return mSuballocationStates[suballocationIndex].BoundCount > 0;
	}

	bool IGpuBufferResource::IsSuballocationInUse(u32 suballocationIndex) const
	{
		Lock lock(mMutex);
		if(mSuballocationStates.Empty())
			return mUsedCount > 0; // Fall back to whole-buffer tracking

		B3D_ASSERT(suballocationIndex < mSuballocationStates.Size());
		return mSuballocationStates[suballocationIndex].UseCount > 0;
	}

	u32 IGpuBufferResource::GetSuballocationIndexForOffset(u32 offset) const
	{
		if(mSuballocationSize == 0)
			return 0;

		return offset / mSuballocationSize;
	}

	bool IGpuBufferResource::IsRangeBound(u32 offset, u32 size) const
	{
		Lock lock(mMutex);
		if(mSuballocationStates.Empty())
			return mBoundCount > 0; // Fall back to whole-buffer tracking

		const u32 firstSuballoc = GetSuballocationIndexForOffset(offset);
		const u32 lastSuballoc = GetSuballocationIndexForOffset(offset + size - 1);

		for(u32 subIndex = firstSuballoc; subIndex <= lastSuballoc && subIndex < mSuballocationStates.Size(); ++subIndex)
		{
			if(mSuballocationStates[subIndex].BoundCount > 0)
				return true;
		}
		return false;
	}

	bool IGpuBufferResource::IsRangeInUse(u32 offset, u32 size) const
	{
		Lock lock(mMutex);
		if(mSuballocationStates.Empty())
			return mUsedCount > 0; // Fall back to whole-buffer tracking

		const u32 firstSuballoc = GetSuballocationIndexForOffset(offset);
		const u32 lastSuballoc = GetSuballocationIndexForOffset(offset + size - 1);

		for(u32 subIndex = firstSuballoc; subIndex <= lastSuballoc && subIndex < mSuballocationStates.Size(); ++subIndex)
		{
			if(mSuballocationStates[subIndex].UseCount > 0)
				return true;
		}
		return false;
	}
#endif // B3D_BUILD_TYPE_DEVELOPMENT
} // namespace b3d
