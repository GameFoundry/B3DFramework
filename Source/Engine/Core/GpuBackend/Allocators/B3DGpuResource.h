//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuBarriers.h"
#include "GpuBackend/B3DGpuTextureSubresource.h"

namespace b3d
{
	class GpuResourceManager;
	class GpuVirtualTextureLayout;
	class IGpuResource;
	class IGpuBufferResource;
	class IGpuImageResource;
	struct GpuAllocation;
	struct GpuAllocationMove;
	namespace render { class GpuCommandBuffer; class GpuBuffer; class Texture; }

	/** @addtogroup GpuBackend
	 *  @{
	 */

	/** Memory a texture or a buffer needs, as reported by the GPU device before the resource is created. */
	struct GpuMemoryRequirements
	{
		GpuMemoryType MemoryType; /**< Memory the resource must be placed in. GpuMemoryType::Unsupported() if the device cannot create the resource. */
		u64 Size = 0; /**< Minimum size of the memory range, in bytes. */
		u64 Alignment = 1; /**< Required alignment of the memory range's offset, in bytes. */
	};

	/**
	 * Opaque, backend-owned GPU memory heap.
	 *
	 * The destructor is protected and non-virtual: heaps are never deleted through an @c IGpuHeap* (the
	 * backend always destroys the concrete type), so no vtable is introduced and the struct stays a
	 * trivial tag.
	 */
	struct IGpuHeap
	{
	protected:
		IGpuHeap() = default;
		~IGpuHeap() = default;
	};

	/**
	 * Texture or buffer whose native resource lives in a GPU allocation and may move to other memory, see
	 * GpuMemoryDefragmenter. Empty if the allocation cannot move.
	 */
	class GpuAllocationOwner
	{
	public:
		GpuAllocationOwner() = default;
		explicit GpuAllocationOwner(render::Texture& texture) : mValue((uintptr_t)&texture) {}
		explicit GpuAllocationOwner(render::GpuBuffer& buffer) : mValue((uintptr_t)&buffer | kBufferTag) {}

		/** Returns the owning texture, or null if the owner is a buffer or empty. */
		render::Texture* GetTexture() const { return (mValue & kBufferTag) == 0 ? (render::Texture*)mValue : nullptr; }

		/** Returns the owning buffer, or null if the owner is a texture or empty. */
		render::GpuBuffer* GetBuffer() const { return (mValue & kBufferTag) != 0 ? (render::GpuBuffer*)(mValue & ~kBufferTag) : nullptr; }

		/** Returns true if there is no owner. */
		bool IsEmpty() const { return mValue == 0; }

		/** Returns the owner as an opaque value allocators store. */
		void* ToOpaque() const { return (void*)mValue; }

		/** Creates an owner from a value returned by ToOpaque(). */
		static GpuAllocationOwner FromOpaque(void* value)
		{
			GpuAllocationOwner output;
			output.mValue = (uintptr_t)value;
			return output;
		}

	private:
		/** Set in the low bit of buffer pointers. Textures and buffers are aligned to more than one byte. */
		static constexpr uintptr_t kBufferTag = 1;

		uintptr_t mValue = 0;
	};

	/**
	 * Keeps a buffer or texture alive at its current allocation. Obtain one with render::GpuBuffer::LockRelocation() or
	 * render::Texture::LockRelocation() before retaining a native handle. This resource is prevented from moving
	 * to other memory while the lock is held (e.g. due to defragmentation or explicit discard operation).
	 *
	 * A lock may be acquired, moved and released on any thread. Callers must still synchronize their use of the resource.
	 */
	class GpuRelocationLock
	{
	public:
		GpuRelocationLock() = default;
		B3D_EXPORT GpuRelocationLock(GpuRelocationLock&& other) noexcept;
		B3D_EXPORT GpuRelocationLock& operator=(GpuRelocationLock&& other) noexcept;
		B3D_EXPORT ~GpuRelocationLock();

		GpuRelocationLock(const GpuRelocationLock&) = delete;
		GpuRelocationLock& operator=(const GpuRelocationLock&) = delete;

		/** Releases this lock. Does nothing if it is empty. */
		B3D_EXPORT void Release();

	private:
		friend class render::GpuBuffer;
		friend class render::Texture;

		B3D_EXPORT GpuRelocationLock(GpuDevice& device, TShared<render::RenderProxy> owner, std::atomic<u32>& lockCount);

		TShared<render::RenderProxy> mOwner; /**< Keeps the buffer or texture alive until the lock is released. */
		std::atomic<u32>* mLockCount = nullptr; /**< Relocation lock count in mOwner. */
	};

	/** Limits of the moves one GpuMemoryDefragmenter pass plans. */
	struct GpuDefragmentationBudget
	{
		u64 MaximumByteCount = 0; /**< Maximum number of bytes to move. 0 for no limit. */
		u32 MaximumMoveCount = 0; /**< Maximum number of allocations to move. 0 for no limit. */
	};

	/**
	 * Backend-agnostic GPU memory allocator interface. The CRTP TGpuAllocator family implements this.
	 */
	class IGpuAllocator
	{
	public:
		virtual ~IGpuAllocator() = default;

		/**
		 * Attempts to allocate @p size bytes with @p alignment. On success populates @p out — including stamping
		 * @p out.Allocator with this allocator — and returns true. The allocation has no owner, see SetAllocationOwner().
		 */
		virtual bool TryAllocate(u64 size, u32 alignment, GpuAllocation& out) = 0;

		/** Retires @p allocation (deferred free per the allocator's policy) and resets it to the empty state. */
		virtual void Free(GpuAllocation& allocation) = 0;

		/** Releases @p allocation immediately, bypassing any deferred-free queue, and resets it to the empty state. */
		virtual void FreeAndReclaim(GpuAllocation& allocation) = 0;

		/**
		 * Releases every retired allocation whose completion marker has signaled (per
		 * IGpuCompletionTracker::IsMarkerComplete), returning that memory to the allocator's pool.
		 * @p forceReclaimAll drains unconditionally and must only be used at teardown after the GPU is
		 * known idle.
		 */
		virtual void ReclaimUnused(bool forceReclaimAll = false) = 0;

		/**
		 * Frees every live allocation in one shot, resetting the allocator to its empty state. Only the
		 * linear/bump allocator supports this — it recycles memory by the page, so retiring its open
		 * pages frees everything at once. Every other strategy frees per allocation, so the default
		 * implementation is an error.
		 */
		virtual void FreeAll()
		{
			B3D_ENSURE_LOG(false, "FreeAll is only supported by the linear/bump allocator.");
		}

		/**
		 * True when the allocator tracks allocation owners and plans moves of their allocations, see
		 * PlanDefragmentation(). Default is false; strategies that support defragmentation override this.
		 */
		virtual bool SupportsDefragmentation() const { return false; }

		/**
		 * Sets the owner of @p allocation, a live allocation produced by this allocator. Only allocations with an owner
		 * are considered by PlanDefragmentation(). Pass an empty owner before the owner stops referencing the allocation.
		 * Only valid if SupportsDefragmentation() is true.
		 */
		virtual void SetAllocationOwner(const GpuAllocation& allocation, GpuAllocationOwner owner)
		{
			(void)allocation;
			(void)owner;
			B3D_ENSURE_LOG(false, "The allocator does not support defragmentation.");
		}

		/**
		 * Plans moves of owned allocations into lower memory, so that heaps empty out and free memory coalesces. Reserves
		 * the destination of every move, an owned allocation with no owner. The caller performs each move and commits it
		 * by moving the owner to the destination with SetAllocationOwner(), or cancels it by freeing the destination.
		 *
		 * @param	budget			Limits of the planned moves. Allocations larger than what remains of the byte limit are skipped.
		 * @param	fnIsMovable		Returns true if the allocation of an owner may move. Called with the allocator locked, so it
		 *							must not call into the allocator.
		 * @param	outMoves		Array the planned moves are appended to.
		 */
		virtual void PlanDefragmentation(const GpuDefragmentationBudget& budget, const Function<bool(GpuAllocationOwner)>& fnIsMovable, TArray<GpuAllocationMove>& outMoves)
		{
			(void)budget;
			(void)fnIsMovable;
			(void)outMoves;
		}

#if B3D_DEBUG
		/**
		 * Number of live allocations produced by this allocator that have not yet been freed. Debug-only
		 * diagnostic, used to catch allocations that outlive their allocator (e.g. a scratch buffer
		 * outliving its GpuWorkContext).
		 */
		virtual u64 GetOutstandingAllocationCount() const { return 0; }
#endif

	protected:
		IGpuAllocator() = default;
	};

	/**
	 * GPU memory allocation as returned by a GPU memory allocator. Used for freeing the allocation, as well
	 * as referencing the underlying memory. Each consumer owns their allocation and is the sole writer; the
	 * allocator only writes to the consumer's allocation during the initial TryAllocate.
	 *
	 * An allocation is in one of four states, determined by which of Heap and Allocator are set:
	 *  - Empty (neither): refers to nothing.
	 *  - Pending (Allocator only): requests memory from Allocator. See CreatePending().
	 *  - Non-owning (Heap only): refers to memory owned elsewhere, which must never be freed through the allocation.
	 *  - Owned (both): a live allocation owned through Allocator, and freed through it.
	 *
	 * Must stay standard-layout and trivially-copyable.
	 */
	struct GpuAllocation
	{
		IGpuHeap* Heap = nullptr;
		u64 Offset = 0;
		u64 Size = 0;

		/** Allocator that produced this allocation; used to free or relocate it. Stamped at TryAllocate. */
		IGpuAllocator* Allocator = nullptr;

		// Strategy-private bookkeeping. Interpretation is private to the owning allocator.
		u32 AllocatorData0 = 0;
		u32 AllocatorData1 = 0;

		/** Creates a pending allocation, which requests its memory from @p allocator. */
		static GpuAllocation CreatePending(IGpuAllocator& allocator)
		{
			GpuAllocation output;
			output.Allocator = &allocator;

			return output;
		}

		/** Returns true if the allocation refers to memory, owned or not. */
		bool HasMemory() const { return Heap != nullptr; }

		/** Returns true if the allocation requests memory from its allocator, but has none yet. */
		bool IsPending() const { return Heap == nullptr && Allocator != nullptr; }

		/** Returns true if the allocation refers to a live allocation owned through its allocator. */
		bool IsOwned() const { return Heap != nullptr && Allocator != nullptr; }

		/** Resets the allocation to the empty state. */
		void Reset()
		{
			Heap = nullptr;
			Offset = 0;
			Size = 0;
			Allocator = nullptr;
			AllocatorData0 = 0;
			AllocatorData1 = 0;
		}
	};

	/** Move of an allocation planned by IGpuAllocator::PlanDefragmentation(). */
	struct GpuAllocationMove
	{
		GpuAllocationOwner Owner; /**< Texture or buffer whose native resource lives in Source. */
		GpuAllocation Source; /**< Allocation the owner's native resource lives in. */
		GpuAllocation Destination; /**< Reserved allocation to move to. Owned, with no owner until the move is committed. */
	};

	/** @} */

	/** @addtogroup GpuBackend-Internal
	 *  @{
	 */

	/**
	 * Common base for backend GPU resources (VulkanResource, D3D12Resource, MetalResource, NullResource).
	 * Provides the cross-backend portion of the lifetime state machine — aggregate bound/in-use counters,
	 * and deferred destruction.
	 *
	 * @par Lifecycle
	 *
	 * Backends call the Notify* methods on their resources at the appropriate command-buffer lifecycle points:
	 *   - NotifyBound  — resource recorded into a command buffer (not yet queued for submission)
	 *   - NotifyUsed   — command buffer queued for submission to a GPU queue
	 *   - NotifyDone   — GPU finished executing the command buffer
	 *   - NotifyUnbound — command buffer destroyed/reset before it was queued for submission
	 *
	 * The framework does not drive these calls itself; per-command-buffer tracking is each backend's
	 * concern. Independently of command buffers, NotifyPinned / NotifyUnpinned keep the resource alive while
	 * something else references it, such as a bindless heap descriptor. The framework only guarantees that,
	 * once Destroy() has been called and both the bound and the pin counts drop to zero, OnWillDestroy() fires
	 * exactly once and the manager frees the resource.
	 *
	 * @par Threading
	 *
	 * Notify* may be called from queue-submission threads. Deferred-destroy fires on the thread that
	 * decrements the last of the bound and pin counts to zero. Callers do not need to take external locks.
	 *
	 * @par Construction
	 *
	 * Resources must be created via GpuResourceManager::Create<T> so that allocation and free are
	 * symmetric.
	 */
	class IGpuResource
	{
	public:
		/**
		 * Constructs a manager-owned resource.
		 *
		 * @param	owner	Manager responsible for freeing this resource. Must be non-null.
		 * @param	name	Optional debug name.
		 */
		B3D_EXPORT IGpuResource(GpuResourceManager* owner, const StringView& name);

		B3D_EXPORT virtual ~IGpuResource();

		/** Returns the resource as a buffer, or null if it isn't one. */
		virtual IGpuBufferResource* AsBuffer() { return nullptr; }

		/** Returns the resource as an image, or null if it isn't one. */
		virtual IGpuImageResource* AsImage() { return nullptr; }

	protected:
		/**
		 * Constructs an unmanaged resource (no owner). Reserved for subclasses that take responsibility
		 * for their own lifetime — primarily test mocks. Production resources must use the manager-owned
		 * constructor above so that allocation and free remain symmetric.
		 */
		IGpuResource() = default;

	public:

		/** Returns the debug name. Empty if none was set. */
		const String& GetDebugName() const { return mDebugName; }

		/** Sets a debug name. Stored only in development builds. */
		void SetDebugName(const StringView& name)
		{
#if B3D_BUILD_TYPE_DEVELOPMENT
			mDebugName = name;
#endif
		}

		/**
		 * Notifies the resource that it is currently bound to a command buffer. Buffer hasn't yet been queued for submission so
		 * the resource isn't being used on the GPU yet. Must eventually be followed by a NotifyUsed() or NotifyUnbound().
		 */
		B3D_EXPORT void NotifyBound();

		/**
		 * Notifies the resource that it is currently being used on a command buffer queued for submission. Must follow a
		 * NotifyBound(). Must eventually be followed by a NotifyDone().
		 *
		 * @param	queueId		ID of the queue the resource is being used in.
		 * @param	useFlags	Flags that determine in what way is the resource being used.
		 */
		B3D_EXPORT void NotifyUsed(GpuQueueId queueId, GpuAccessFlags useFlags);

		/**
		 * Notifies the resource that a submission on @p queueId that signals @p fenceValue accesses it as @p access. Must follow a
		 * NotifyUsed(). Submit thread only.
		 */
		B3D_EXPORT void NotifySubmitted(GpuQueueId queueId, GpuAccessFlags access, u64 fenceValue);

		/**
		 * Notifies the resource that it is no longer being used on the GPU. Must follow a NotifyUsed().
		 *
		 * @param	queueId		ID of the queue the resource was being used in.
		 * @param	useFlags	Use flags that specify how was the resource being used.
		 */
		B3D_EXPORT void NotifyDone(GpuQueueId queueId, GpuAccessFlags useFlags);

		/**
		 * Notifies the resource that it is no longer queued on the command buffer without ever being queued for submission to the GPU.
		 * Must follow a NotifyBound() if NotifyUsed() wasn't called.
		 */
		B3D_EXPORT void NotifyUnbound();

		/**
		 * Keeps the resource alive while something other than a command buffer references it, such as a bindless heap
		 * descriptor, or a transfer queue. A pin doesn't count as a binding. Must eventually be followed by a NotifyUnpinned().
		 */
		B3D_EXPORT void NotifyPinned();

		/** Releases a pin taken by NotifyPinned(). Destroys the resource if it was the last reference to a destroyed resource. */
		B3D_EXPORT void NotifyUnpinned();

		/**
		 * Notifies the resource that transfers to it were queued on GpuTransferQueue. HasQueuedTransfers() returns true until each call is
		 * followed by a NotifyTransfersDequeued().
		 */
		B3D_EXPORT void NotifyTransfersQueued();

		/**
		 * Notifies the resource that transfers announced by NotifyTransfersQueued() left the queue, either recorded into a command buffer or
		 * dropped. A thread that then sees HasQueuedTransfers() return false also sees what the caller did before this call, such as marking
		 * the resource used.
		 */
		B3D_EXPORT void NotifyTransfersDequeued();

		/**
		 * Notifies the resource that something other than a command buffer will write it: the CPU through a mapping, or GPU work submitted
		 * without a command buffer. Must be called before the write. Changes GetWriteVersion().
		 *
		 * @note Thread safe.
		 */
		virtual void NotifyWrittenOutsideCommandBuffers() { mWriteVersion++; }

		/**
		 * Notifies the resource, a virtual buffer or texture, that the page mapping batch signalling @p fenceValue changes the memory mapped
		 * to its pages. Submit thread only.
		 */
		void NotifyPageMappingsExecuted(u64 fenceValue) { mPageMappingFenceValue = std::max(mPageMappingFenceValue, fenceValue); }

		/**
		 * Notifies the resource, a virtual buffer or texture, that a mapping of its pages was queued on GpuPageMappingQueue.
		 * HasQueuedPageMappingAdds() (when @p isAdd is true) or HasQueuedPageMappingRemovals() (when false) returns true until it is followed
		 * by a matching NotifyPageMappingDequeued().
		 */
		B3D_EXPORT void NotifyPageMappingQueued(bool isAdd);

		/**
		 * Notifies the resource that a mapping announced by NotifyPageMappingQueued(@p isAdd) left the queue, either executed or dropped. A
		 * thread that then sees the count drop also sees the memory the mapping mapped.
		 */
		B3D_EXPORT void NotifyPageMappingDequeued(bool isAdd);

		/**
		 * Checks if the resource is currently in use by the GPU.
		 *
		 * @note Resource usage is only checked at certain points of the program. This means the resource could be
		 *       done on the device but this method may still report true.
		 */
		bool IsUsed() const
		{
			Lock lock(mMutex);
			return mUsedCount > 0;
		}

		/**
		 * Checks if the resource is currently bound to any command buffer.
		 *
		 * @note Resource usage is only checked at certain points of the program. This means the resource could be
		 *       done on the device but this method may still report true.
		 */
		bool IsBound() const
		{
			Lock lock(mMutex);
			return mBoundCount > 0;
		}

		/**
		 * Returns true if a command buffer references this resource without a corresponding queued GPU use.
		 * Includes references kept only for lifetime tracking until the command buffer releases them.
		 */
		bool HasUnsubmittedReferences() const
		{
			Lock lock(mMutex);
			return mBoundCount > mUsedCount;
		}

		/**
		 * Returns a number that changes whenever a command buffer that writes the resource is queued for submission, or
		 * NotifyWrittenOutsideCommandBuffers() is called. Zero if neither has happened yet. Thread safe.
		 */
		u32 GetWriteVersion() const { return mWriteVersion.load(); }

		/**
		 * Returns true if the resource may have contents: a command buffer that writes it was queued for submission, or it was written by other
		 * means (see NotifyWrittenOutsideCommandBuffers()).
		 *
		 * @note Thread safe.
		 */
		bool HasBeenWritten() const { return GetWriteVersion() != 0; }

		/** Checks if the resource has been queued for destruction (i.e. Destroy() was called). */
		bool IsDestroyRequested() const
		{
			Lock lock(mMutex);
			return mDestroyRequested;
		}

		/**
		 * Number of command buffers referencing this resource, from recording until they finish executing or are discarded. Those not yet
		 * queued for submission number GetBoundCount() - GetUseCount().
		 */
		virtual u32 GetBoundCount() const
		{
			Lock lock(mMutex);
			return mBoundCount;
		}

		/** Number of command buffers referencing this resource that are queued for submission or executing on the GPU. */
		virtual u32 GetUseCount() const
		{
			Lock lock(mMutex);
			return mUsedCount;
		}

		/** Number of pins currently keeping this resource alive, see NotifyPinned(). */
		u32 GetPinCount() const
		{
			Lock lock(mMutex);
			return mPinCount;
		}

		/** Returns queues on which the resource currently has in-flight accesses matching @p useFlags. */
		B3D_EXPORT GpuQueueMask GetUseInfo(GpuAccessFlags useFlags) const;

		/** Returns true while transfers to the resource are queued on GpuTransferQueue, see NotifyTransfersQueued(). Thread safe. */
		bool HasQueuedTransfers() const { return mQueuedTransfersCount.load(std::memory_order_acquire) > 0; }

		/**
		 * Returns true while mappings that give pages of the resource memory are queued, see NotifyPageMappingQueued(). The page table
		 * reports those pages as committed, but the CPU can't access them through mapped memory yet. Thread safe.
		 */
		bool HasQueuedPageMappingAdds() const { return mQueuedPageMappingAddCount.load(std::memory_order_acquire) > 0; }

		/** Returns true while mappings that unmap pages of the resource are queued, see NotifyPageMappingQueued(). Thread safe. */
		bool HasQueuedPageMappingRemovals() const { return mQueuedPageMappingRemovalCount.load(std::memory_order_acquire) > 0; }

		/**
		 * Returns the queue waits that a submission accessing the resource as @p access needs: for each queue, the fence value of the
		 * latest submission that wrote the resource, and for a write also of the latest that read it. 0 for queues with no such submission.
		 * See GetRequiredPageMappingWait() for the other wait a submission may need. Submit thread only.
		 */
		B3D_EXPORT GpuQueueFenceValues GetRequiredQueueWaits(GpuAccessFlags access) const;

		/**
		 * Returns the value of the page mapping fence that a submission accessing the resource waits for, so that it sees the latest memory
		 * mapped to the pages of the resource, if it is a virtual buffer or texture (see GpuSubmitThread::QueuePageMappings()). 0 if none.
		 * See GetRequiredQueueWaits() for the waits on other queues' work. Submit thread only.
		 */
		u64 GetRequiredPageMappingWait() const { return mPageMappingFenceValue; }

		/**
		 * Queues the resource for destruction. If the resource is currently bound to a command buffer or pinned, the actual
		 * free is deferred until the bound and pin counts drop to zero; otherwise the manager frees it immediately. Only valid for
		 * resources constructed with a non-null manager.
		 *
		 * Marked virtual so specialty subclasses can wedge in pre-deferral work (e.g. unregistering from a cache,
		 * draining a message queue). Overrides must call the base implementation as their last step — once the base
		 * returns, this may already have been freed by the deferred-destroy path.
		 */
		B3D_EXPORT virtual void Destroy();

	protected:
		/**
		 * Hook invoked under the resource mutex from inside NotifyUsed, after the aggregate use counter has
		 * been incremented. Backends override this to perform their own per-queue / per-access accounting.
		 * Default implementation is empty.
		 */
		virtual void OnNotifyUsed(GpuQueueId queueId, GpuAccessFlags useFlags)
		{
			(void)queueId;
			(void)useFlags;
		}

		/**
		 * Hook invoked under the resource mutex from inside NotifyDone, after the aggregate counters have been
		 * decremented and before the deferred-destroy condition is evaluated. Backends override this for their own
		 * per-queue / per-access accounting. Default implementation is empty.
		 */
		virtual void OnNotifyDone(GpuQueueId queueId, GpuAccessFlags useFlags)
		{
			(void)queueId;
			(void)useFlags;
		}

		/**
		 * Pre-delete cleanup hook. Fires exactly once, on the thread that decrements the last of the bound and pin
		 * counts to zero after Destroy() has been called. The implementation should release any native handles
		 * (ComPtr / id<MTL...> / VkXxx) but must not delete this — the manager handles the B3DDelete that
		 * follows immediately after this call. Default implementation is empty.
		 */
		virtual void OnWillDestroy() {}

		String mDebugName;
		GpuResourceManager* mOwner = nullptr;

		/**
		 * Lock guarding the lifetime state. Held during all Notify* calls (and around the OnNotifyUsed /
		 * OnNotifyDone hooks), so backend overrides and backend queries can use this same mutex to protect
		 * their own state without re-entering it.
		 */
		mutable Mutex mMutex;

		/** Aggregate in-flight submission count. Updated only by IGpuResource under mMutex. */
		u32 mUsedCount = 0;

		/** Aggregate command-buffer binding count. Updated only by IGpuResource under mMutex. */
		u32 mBoundCount = 0;
		std::atomic<u32> mWriteVersion = 0; /**< See GetWriteVersion(). */

		/** Number of pins, see NotifyPinned(). Updated only by IGpuResource under mMutex. */
		u32 mPinCount = 0;

		/** Per-queue in-flight read counts. Guarded by mMutex. */
		u8 mReadUses[kMaximumGpuQueueCount] = {};

		/** Per-queue in-flight write counts. Guarded by mMutex. */
		u8 mWriteUses[kMaximumGpuQueueCount] = {};

	private:
		/** Deletes the resource. Caller must ensure resource is not being used on the GPU or bound to a command buffer. */
		void DestroyImmediately();

		bool mDestroyRequested = false;

		/** Number of NotifyTransfersQueued() calls not matched by a NotifyTransfersDequeued() yet. See HasQueuedTransfers(). */
		std::atomic<u32> mQueuedTransfersCount = 0;

		/** Mappings that map memory to pages, announced by NotifyPageMappingQueued() and not dequeued yet. See HasQueuedPageMappingAdds(). */
		std::atomic<u32> mQueuedPageMappingAddCount = 0;

		/** Same as mQueuedPageMappingAddCount, for mappings that unmap pages. See HasQueuedPageMappingRemovals(). */
		std::atomic<u32> mQueuedPageMappingRemovalCount = 0;

		/** Fence value of the latest submission on each queue that read the resource, see NotifySubmitted(). Submit thread only. */
		GpuQueueFenceValues mLastReadFenceValues = {};

		/** Same as mLastReadFenceValues, for submissions that wrote the resource. Submit thread only. */
		GpuQueueFenceValues mLastWriteFenceValues = {};

		/** See GetRequiredPageMappingWait(). Submit thread only. */
		u64 mPageMappingFenceValue = 0;
	};

#if B3D_BUILD_TYPE_DEVELOPMENT
	/** Tracks the bound/use state of a single suballocation within a buffer. */
	struct SuballocationTrackingState
	{
		u32 BoundCount = 0;  /**< Number of command buffers this suballocation is bound to. */
		u32 UseCount = 0;    /**< Number of submitted command buffers using this suballocation. */
	};
#endif

	/** Base for GPU buffer resources. */
	class IGpuBufferResource : public IGpuResource
	{
	public:
		IGpuBufferResource(GpuResourceManager* owner, const StringView& name)
			: IGpuResource(owner, name)
		{}

		IGpuBufferResource* AsBuffer() override { return this; }

#if B3D_BUILD_TYPE_DEVELOPMENT
		/**
		 * Initializes suballocation tracking for the specified count. Called during buffer creation. Only needs
		 * to be called for buffers with more than one suballocation.
		 *
		 * @param suballocationCount	Number of suballocations in the buffer.
		 * @param suballocationSize		Size of each suballocation in bytes.
		 */
		B3D_EXPORT void InitializeSuballocationTracking(u32 suballocationCount, u32 suballocationSize);

		/** Notifies that a suballocation is bound to a command buffer. */
		B3D_EXPORT void NotifySuballocationBound(u32 suballocationIndex);

		/** Notifies that a suballocation is used (command buffer submitted). */
		B3D_EXPORT void NotifySuballocationUsed(u32 suballocationIndex);

		/** Notifies that a suballocation is done being used (command buffer completed). */
		B3D_EXPORT void NotifySuballocationDone(u32 suballocationIndex);

		/** Notifies that a suballocation is unbound (command buffer destroyed without submit). */
		B3D_EXPORT void NotifySuballocationUnbound(u32 suballocationIndex);

		/** Checks if a suballocation is currently bound to any command buffer. */
		B3D_EXPORT bool IsSuballocationBound(u32 suballocationIndex) const;

		/** Checks if a suballocation is currently in use on the GPU. */
		B3D_EXPORT bool IsSuballocationInUse(u32 suballocationIndex) const;

		/** Checks if any suballocation overlapping the given byte range is bound. */
		B3D_EXPORT bool IsRangeBound(u32 offset, u32 size) const;

		/** Checks if any suballocation overlapping the given byte range is in use. */
		B3D_EXPORT bool IsRangeInUse(u32 offset, u32 size) const;

		/** Returns the suballocation index for the given byte offset. */
		B3D_EXPORT u32 GetSuballocationIndexForOffset(u32 offset) const;
#endif

	protected:
		IGpuBufferResource() = default;

#if B3D_BUILD_TYPE_DEVELOPMENT
		TInlineArray<SuballocationTrackingState, 2> mSuballocationStates;
		u32 mSuballocationSize = 0;  // Size of each suballocation (for range-to-index conversion)
#endif
	};

	/**
	 * Use counters and native layout of one face × mip × aspect of an image, or of the image's full range. Owned by the image, which
	 * creates and destroys it; not owned by a GpuResourceManager.
	 */
	class GpuImageSubresource final : public IGpuResource
	{
	public:
		GpuImageSubresource() = default;

		/**
		 * Backend-native layout (VkImageLayout, D3D12_BARRIER_LAYOUT) published by the last submitted command buffer that changed it (explicit
		 * barriers, resting transitions, presentation). Submit thread only.
		 */
		u32 NativeLayout = 0;
	};

	/**
	 * Base for GPU image resources. Stores the full-image subresource range and owns one GpuImageSubresource per
	 * face × mip × aspect, plus one full-range subresource.
	 *
	 * Native layouts are either uniform or split. While uniform, the full-range subresource holds the native layout of every subresource.
	 * While split, each subresource holds its own. Only single-aspect images can be uniform, and an image stays split once split.
	 */
	class IGpuImageResource : public IGpuResource
	{
	public:
		/** Constructs a manager-owned image resource of the specified shape, and its subresources. */
		B3D_EXPORT IGpuImageResource(GpuResourceManager* owner, const StringView& name, u32 faceCount, u32 mipLevelCount, GpuTextureAspectFlags aspectMask);

		B3D_EXPORT ~IGpuImageResource() override;

		IGpuImageResource* AsImage() override { return this; }

		/** Retrieves a subresource range covering all the sub-resources of the image. */
		const GpuTextureSubresourceRange& GetRange() const { return mFullRange; }

		/**
		 * Retrieves a subresource range covering the faces and mip levels described by @p surface, over every aspect of
		 * the image. A zero face or mip count covers everything from the first face or mip onward, and explicit counts
		 * are clamped to the subresources that remain.
		 */
		B3D_EXPORT GpuTextureSubresourceRange GetRange(const TextureSurface& surface) const;

		/** Returns true if @p range covers every subresource of the image. */
		B3D_EXPORT bool IsFullRange(const GpuTextureSubresourceRange& range) const;

		/** Retrieves the subresource holding use counters of partial accesses to one face, mip level and aspect. */
		B3D_EXPORT GpuImageSubresource* GetSubresource(u32 face, u32 mipLevel, GpuTextureAspectFlag aspect) const;

		/** Retrieves the subresource holding use counters of accesses that cover the image's full range. */
		GpuImageSubresource* GetFullRangeSubresource() const { return &mSubresources[GetSubresourceCount()]; }

		/** Returns the native layout of one face, mip level and aspect. Submit thread only. */
		B3D_EXPORT u32 GetNativeLayout(u32 face, u32 mipLevel, GpuTextureAspectFlag aspect) const;

		/** Visits disjoint ranges covering @p aspect, each with a single native layout. @p visit may change the layout of its range. Submit thread only. */
		template<class Visitor>
		void VisitNativeLayouts(GpuTextureAspectFlag aspect, Visitor&& visit) const
		{
			// Only part of a newly uploaded image may have been written. Keep the common case of a full chain in one barrier.
			const u32 firstLayout = GetNativeLayout(0, 0, aspect);
			bool uniform = true;

			if(!mHasUniformNativeLayout)
			{
				for(u32 face = 0; face < mFaceCount && uniform; ++face)
					for(u32 mip = 0; mip < mMipLevelCount && uniform; ++mip)
						uniform = GetNativeLayout(face, mip, aspect) == firstLayout;
			}

			if(uniform)
				visit(GpuTextureSubresourceRange(0, mMipLevelCount, 0, mFaceCount, aspect), firstLayout);
			else
			{
				for(u32 face = 0; face < mFaceCount; ++face)
				{
					u32 firstMip = 0;

					while(firstMip < mMipLevelCount)
					{
						const u32 layout = GetNativeLayout(face, firstMip, aspect);
						u32 endMip = firstMip + 1;

						while(endMip < mMipLevelCount && GetNativeLayout(face, endMip, aspect) == layout)
							++endMip;

						visit(GpuTextureSubresourceRange(firstMip, endMip - firstMip, face, 1, aspect), layout);
						firstMip = endMip;
					}
				}
			}
		}

		/**
		 * Sets the native layout of every subresource in @p range. Switches the image to per-subresource layouts if @p range does not cover
		 * the whole image. Submit thread only.
		 */
		B3D_EXPORT void SetNativeLayout(const GpuTextureSubresourceRange& range, u32 nativeLayout);

		/** Returns queues using any aspect of the specified face and mip level. */
		B3D_EXPORT GpuQueueMask GetSubresourceUseInfo(u32 face, u32 mipLevel, GpuAccessFlags useFlags) const;

		/** Returns the total bound count across every aspect of the specified face and mip level. */
		B3D_EXPORT u32 GetSubresourceBoundCount(u32 face, u32 mipLevel) const;

		/** Returns the total in-flight use count across every aspect of the specified face and mip level. */
		B3D_EXPORT u32 GetSubresourceUseCount(u32 face, u32 mipLevel) const;

		/** Same as HasBeenWritten(), for any aspect of the specified face and mip level. Thread safe. */
		B3D_EXPORT bool HasSubresourceBeenWritten(u32 face, u32 mipLevel) const;

		B3D_EXPORT void NotifyWrittenOutsideCommandBuffers() override;

		/** Same as NotifyWrittenOutsideCommandBuffers(), for every aspect of the specified face and mip level. */
		B3D_EXPORT void NotifySubresourceWrittenOutsideCommandBuffers(u32 face, u32 mipLevel);

		/**
		 * Makes the next submission that uses the image bring every subresource of it from its native layout to @p layout, the backend's
		 * resting layout of the image. Thread safe on submit thread, or during initial creation of the resource.
		 */
		void RequestRestingTransition(render::GpuImageLayout layout) { mRestingTransitionLayout = layout; }

		/**
		 * Returns the layout requested by RequestRestingTransition() and forgets it, or GpuImageLayout::Undefined if there is none. Called
		 * by the next submission that uses the image. Submit thread only.
		 */
		B3D_EXPORT render::GpuImageLayout ConsumeRestingTransition();

		/** Returns true if the image is a virtual texture resource with a page layout, see GetVirtualLayout(). */
		bool IsVirtual() const { return mVirtualLayout != nullptr; }

		/** Returns how the pages of a virtual texture map to this image, or null if the image isn't virtual. */
		const GpuVirtualTextureLayout* GetVirtualLayout() const { return mVirtualLayout.get(); }

	protected:
		/** Sets the page layout of the image of a virtual texture, see GetVirtualLayout(). Backends call it once, from the constructor of the image. */
		B3D_EXPORT void SetVirtualLayout(const GpuVirtualTextureLayout& layout);

		/** Constructs an unmanaged image resource (no owner). Reserved for test mocks, see IGpuResource(). */
		B3D_EXPORT IGpuImageResource(u32 faceCount, u32 mipLevelCount, GpuTextureAspectFlags aspectMask);

		/** Sets the native layout of every subresource of @p aspects, and of the full-range subresource. Backends call this during construction. */
		B3D_EXPORT void InitializeNativeLayout(GpuTextureAspectFlags aspects, u32 nativeLayout);

		/** Returns the storage index of one face, mip level and aspect. */
		B3D_EXPORT u32 GetSubresourceIndex(u32 face, u32 mipLevel, GpuTextureAspectFlag aspect) const;

		/** Returns the number of face × mip × aspect subresources owned by the image, excluding the full-range subresource. */
		u32 GetSubresourceCount() const { return mFaceCount * mMipLevelCount * mFullRange.GetAspectCount(); }

		u32 mFaceCount = 0;
		u32 mMipLevelCount = 0;
		GpuTextureSubresourceRange mFullRange;

		render::GpuImageLayout mRestingTransitionLayout{}; /**< See RequestRestingTransition(). GpuImageLayout::Undefined if none is requested. */

	private:
		/** Creates the subresources and selects the initial native layout mode. */
		void CreateSubresources();

		/** Face × mip × aspect subresources, followed by the full-range subresource. */
		GpuImageSubresource* mSubresources = nullptr;
		TUnique<GpuVirtualTextureLayout> mVirtualLayout; /**< Page layout of a virtual texture image, null for regular images. */
		bool mHasUniformNativeLayout = false;
	};

	/** Base GPU swap chain resources. */
	class IGpuSwapChainResource : public IGpuResource
	{
	public:
		IGpuSwapChainResource(GpuResourceManager* owner, const StringView& name)
			: IGpuResource(owner, name)
		{}

	protected:
		IGpuSwapChainResource() = default;
	};

	/** @} */
} // namespace b3d
