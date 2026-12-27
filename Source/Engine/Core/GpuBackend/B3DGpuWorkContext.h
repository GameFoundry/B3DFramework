//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "B3DGpuQueue.h"

namespace b3d
{
	class GpuDevice;
	class GpuParameterSetPool;
	class IGpuAllocator;
	class IGpuCompletionTracker;
	class GpuFenceCompletionTracker;
	class GpuTransientResourceAllocator;
	struct GpuBufferCreateInformation;

	namespace render
	{
		class GpuBuffer;
		class GpuCommandBuffer;
	}

	/** @addtogroup GpuBackend
	 *  @{
	 */

	/**
	 * Base interface for objects owned by a GpuWorkContext and scoped to its lifetime. Registered via
	 * GpuWorkContext::AddLocal()/GetOrCreateLocal() and destroyed with the context, on the context's owning
	 * thread - after the context's GPU work has drained, but before the context's pools are torn down, so
	 * locals may release pool-allocated resources (e.g. parameter sets) from their destructors.
	 */
	class IGpuWorkContextLocal
	{
	public:
		virtual ~IGpuWorkContextLocal() = default;
	};

	/**
	 * Owns various GPU state for work on a single thread/fiber, and is used for submitting GPU work from that
	 * thread/fiber. Backed by a GpuDevice; one device can have multiple contexts active at a time.
	 * 
	 * Provides parameter set and command buffer pools, transfer command buffers, scratch memory allocations 
	 * and a completion tracker. 
	 * 
	 * It's expected that the renderer will have one of these, and any worker operation will create its own context.
	 *
	 * @note	Not thread safe. A single thread/fiber must own and drive a given context.
	 */
	class GpuWorkContext
	{
		struct PrivatelyConstruct {};

	public:
		/**
		 * Constructs a context. The PrivatelyConstruct tag keeps direct construction to the Create()
		 * factories, which are the canonical way to build a context. See Create().
		 *
		 * @param	device	Device this context performs work against. Must outlive the context.
		 */
		B3D_EXPORT GpuWorkContext(PrivatelyConstruct, GpuDevice& device);

		/**
		 * Constructs a context that borrows an externally-owned completion tracker. The PrivatelyConstruct
		 * tag keeps direct construction to the Create() factories. See Create().
		 *
		 * @param	device	Device this context performs work against. Must outlive the context.
		 * @param	tracker	Externally-owned tracker the context borrows (not owned). Must outlive the context.
		 */
		B3D_EXPORT GpuWorkContext(PrivatelyConstruct, GpuDevice& device, IGpuCompletionTracker& tracker);

		/**
		 * For contexts owning their own fence tracker this settles all outstanding GPU work first, via
		 * WaitAndReclaim(). Contexts borrowing an external tracker must only be destroyed once their GPU
		 * work is known complete (e.g. after a device idle at shutdown). Must run on the owning thread.
		 */
		B3D_EXPORT ~GpuWorkContext();

		GpuWorkContext(const GpuWorkContext&) = delete;
		GpuWorkContext& operator=(const GpuWorkContext&) = delete;
		GpuWorkContext(GpuWorkContext&&) = delete;
		GpuWorkContext& operator=(GpuWorkContext&&) = delete;

		/**
		 * Creates a context that owns its own timeline-fence completion tracker. The canonical way
		 * to construct a context for a one-off operation driven by a single thread/fiber.
		 *
		 * @param	device	Device the context performs work against. Must outlive the returned context.
		 */
		B3D_EXPORT static TShared<GpuWorkContext> Create(GpuDevice& device);

		/**
		 * Creates a context that borrows an externally-owned completion tracker instead of owning a
		 * fence. For long-lived, frame-driven contexts whose GPU progress is tracked externally - i.e.
		 * the renderer's render-thread context borrowing the device's frame completion tracker. One-off
		 * worker operations should use Create(GpuDevice&) instead.
		 *
		 * @param	device	Device the context performs work against. Must outlive the returned context.
		 * @param	tracker	Externally-owned tracker the context borrows (not owned). Must outlive the returned context.
		 */
		B3D_EXPORT static TShared<GpuWorkContext> Create(GpuDevice& device, IGpuCompletionTracker& tracker);

		/** Device this context performs its GPU work against. */
		GpuDevice& GetDevice() const { return mDevice; }

		/** Completion tracker this context schedules object reclamation against. */
		IGpuCompletionTracker& GetCompletionTracker() const { return *mTracker; }

		/**
		 * Returns this context's scratch (linear/bump) allocator for memory type @p memoryType, lazily
		 * manufacturing it via GpuMemoryManager::CreateScratchAllocator on first use. The allocator draws pages
		 * from the device's shared per-type page pool and retires them against this context's completion
		 * tracker.
		 */
		B3D_EXPORT IGpuAllocator& GetOrCreateScratchAllocator(GpuMemoryType memoryType);

		/**
		 * Creates a buffer whose backing memory comes from this context's scratch (linear/bump) allocator
		 * for the buffer's memory type. Allocation and free are extremely cheap — memory is not freed
		 * per-buffer but reclaimed in bulk by AdvanceFrame() once the GPU work that used it completes — so
		 * the buffer must only be used for short-lived, single-use work (compute scratch, staging) bounded
		 * by the frame/operation that created it, and must not be retained past that point.
		 *
		 * On backends without context scratch allocation this falls back to a regular persistent buffer.
		 *
		 * @param	createInformation	Object describing the buffer to create.
		 */
		B3D_EXPORT TShared<render::GpuBuffer> CreateScratchGpuBuffer(const GpuBufferCreateInformation& createInformation);

		/**
		 * Returns this context's pool for allocating GPU parameter sets. Parameter sets allocated from it must not
		 * outlive the context.
		 */
		GpuParameterSetPool& GetParameterSetPool() { return *mParameterSetPool; }

		/**
		 * Returns the allocator for transient resources of the GPU work this context records, creating it on first use. The
		 * allocator and the resources it caches are destroyed with the context, once its GPU work drains. Must be called from
		 * the owning thread.
		 */
		B3D_EXPORT GpuTransientResourceAllocator& GetTransientResourceAllocator();

		/**
		 * Returns the context-local object registered under @p key, or null if none is. Context-local objects
		 * let systems cache per-context state (e.g. renderer material instances) with the context's lifetime.
		 * Must be called from the owning thread.
		 */
		B3D_EXPORT IGpuWorkContextLocal* GetLocal(const void* key) const;

		/**
		 * Registers @p object as a context-local object under @p key, transferring its ownership to the
		 * context. No object must already be registered under the key. The object is destroyed with the
		 * context, on the owning thread, after the context's GPU work drains but before its pools are torn
		 * down. Must be called from the owning thread.
		 */
		B3D_EXPORT IGpuWorkContextLocal& AddLocal(const void* key, TUnique<IGpuWorkContextLocal> object);

		/**
		 * Returns the context-local object registered under @p key, creating it on first use via @p factory
		 * (a callable returning TUnique<IGpuWorkContextLocal>). The object is cast to @p T, so a key must
		 * consistently map to a single type. See AddLocal().
		 */
		template <class T, class FactoryType>
		T& GetOrCreateLocal(const void* key, FactoryType&& factory)
		{
			if (IGpuWorkContextLocal* const existing = GetLocal(key))
				return static_cast<T&>(*existing);

			return static_cast<T&>(AddLocal(key, factory()));
		}

		/**
		 * Submits a command buffer through this context, to the queue resolved from its queue type and
		 * @p queueIndex.
		 *
		 * @param	information	Command buffer + sync mask + signal fences to submit.
		 * @param	queueIndex	Index of the queue (of the command buffer's type) to submit on.
		 */
		B3D_EXPORT void SubmitCommandBuffer(const GpuSubmissionInformation& information, u32 queueIndex = 0);

		/**
		 * Convenience overload of SubmitCommandBuffer that submits @p commandBuffer with the provided sync
		 * mask. See SubmitCommandBuffer(const GpuSubmissionInformation&, u32).
		 */
		B3D_EXPORT void SubmitCommandBuffer(const TShared<render::GpuCommandBuffer>& commandBuffer, GpuQueueMask syncMask = GpuQueueMask::kAll, u32 queueIndex = 0);

		/**
		 * Advances to the next frame at the frame boundary: reclaims scratch memory the GPU has finished with -
		 * retiring each scratch allocator's open page and draining everything whose completion marker has signaled
		 * (non-blocking; drains only what is already complete) - and releases the transient resources that
		 * went unused for gGpuTransientIdleFrames frames. Call once per frame after the prior frame's
		 * work is known safe to reuse, and before the frame index advances so retired pages are stamped with
		 * the correct frame.
		 */
		B3D_EXPORT void AdvanceFrame();

		/**
		 * Blocking teardown of all outstanding GPU work owned by this context: blocks (yieldably) until the
		 * GPU drains this context's outstanding submissions on every queue, ensures the completion callbacks of the finished work have run (releasing any
		 * scratch buffers they hold), then retires and force-drains all scratch memory back to the
		 * device's shared page pool. Called automatically by the destructor for contexts that own their
		 * fence tracker. Must run on the owning thread.
		 */
		B3D_EXPORT void WaitAndReclaim();

	private:
		/**
		 * Same as GetOrCreateScratchAllocator, but returns null when the backend does not support
		 * context scratch allocation, instead of asserting.
		 */
		IGpuAllocator* TryGetOrCreateScratchAllocator(GpuMemoryType memoryType);

#if B3D_DEBUG
		/**
		 * Asserts no scratch allocation produced by this context is still alive — catching scratch
		 * buffers that outlived their context. Only meaningful once the completion callbacks of the
		 * context's finished GPU work have run (they hold the last references to scratch buffers), so
		 * call after the WaitAndReclaim() wait, or at destruction.
		 */
		void AssertNoOutstandingScratchAllocations() const;
#endif

		GpuDevice& mDevice; /**< Non-owning back-ref to the device. */
		IGpuCompletionTracker* mTracker; /**< Owned or borrowed. */
		TUnique<GpuFenceCompletionTracker> mOwnedTracker; /**< Non-null only owning a tracker. */

		/**
		 * Per-memory-type scratch (linear) allocators this context owns and drives. Lazily populated by
		 * GetOrCreateScratchAllocator; each draws from the device's shared page pool for its type. Owned
		 * through IGpuAllocator (whose destructor is virtual), and destroyed with the context.
		 */
		UnorderedMap<GpuMemoryType, TUnique<IGpuAllocator>> mScratchAllocators;

		/** Pool for GPU parameter sets allocated through this context. */
		TUnique<GpuParameterSetPool> mParameterSetPool;

		/**
		 * Context-local objects, keyed by their registering system. Declared after mParameterSetPool (and
		 * explicitly cleared first in the destructor) so locals are destroyed before the pools they may hold
		 * resources from.
		 */
		Map<const void*, TUnique<IGpuWorkContextLocal>> mLocalObjects;

		/** Allocator for transient resources, created on first use. Destroyed together with the context-local objects. */
		TUnique<GpuTransientResourceAllocator> mTransientResourceAllocator;
	};

	/** @} */

} // namespace b3d
