//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "GpuBackend/Allocators/B3DGpuTransientHeapPool.h"
#include "GpuBackend/B3DGpuSubmissionTimeline.h"
#include "GpuBackend/B3DGpuBarriers.h"
#include "Utility/B3DConfigVariable.h"

namespace b3d
{
	/** @addtogroup GpuBackend
	 *  @{
	 */

	/** If disabled, no two transient resources of one scope share memory. Scopes still share memory with each other. */
	extern B3D_EXPORT TConfigVariable<bool> gGpuTransientAliasing;

	/** If disabled, memory last used in the scope on another queue than the queue of the new resource's first use is not reused. */
	extern B3D_EXPORT TConfigVariable<bool> gGpuTransientAliasAcrossQueues;

	/** Accesses of a resource on one queue that no later barrier on that queue orders. */
	struct GpuTransientLastUse
	{
		GpuTransientLastUse() = default;
		GpuTransientLastUse(u32 submission, const render::GpuAccessScope& access, u32 pass = 0)
			: Submission(submission), Pass(pass), Access(access)
		{ }

		/** Index of the last submission that used the resource on its queue, in the timeline of the scope that releases the resource. */
		u32 Submission = 0;

		/**
		 * Index of the last pass that used the resource on its queue, within Submission, or of any other unit of work the caller records in
		 * order. Must not decrease with later work on the queue. Reported back as GpuTransientTexture::LatestPredecessorPassIndex, and otherwise unused.
		 */
		u32 Pass = 0;

		/** Stages of the last write on the queue, and of every read on the queue since that write, over all subresources. */
		render::GpuAccessScope Access;
	};

	/** Memory use of one scope. */
	struct GpuTransientScopeStatistics
	{
		u64 PeakUsed = 0; /**< Largest total size of live allocations during the scope, in bytes. */

		/** Total size of the allocations made during the scope, in bytes. The difference to PeakUsed is the memory aliasing saved. */
		u64 RequestedBytes = 0;
	};

	/**
	 * Places the memory of transient resources on the heaps of transient heap pools, within a scope. Memory released in the
	 * scope is reused once the GPU work using the earlier resources is ordered before the first use of the new resource.
	 * Returns the earlier accesses that the first use of the new resource must still be ordered after, as a GpuAliasAcquire.
	 *
	 * Each scope describes its GPU work with a GpuSubmissionTimeline, and memory released in the scope is tagged with the
	 * submissions that last used it on each queue. Every heap starts free in every scope, and tags never outlive their scope.
	 * Memory no earlier resource of the scope used may hold resources of earlier scopes, of this allocator or of others, whose
	 * work may still run on the GPU: placements on it set GpuAliasAcquire::HasUnknownSourceAccess, and the first use of the new
	 * resource must then be ordered after all earlier work on its queue.
	 *
	 * The allocator places memory only and creates no resources. Allocations are non-owning.
	 *
	 * @note	Not thread safe. Allocators of different threads may place memory on the same pools at the same time.
	 */
	class GpuAliasingAllocator
	{
	public:
		GpuAliasingAllocator() = default;
		B3D_EXPORT ~GpuAliasingAllocator();

		GpuAliasingAllocator(const GpuAliasingAllocator&) = delete;
		GpuAliasingAllocator& operator=(const GpuAliasingAllocator&) = delete;

		/**
		 * Starts a scope, in which memory is allocated and released. @p timeline describes the GPU work of the scope, and must
		 * remain valid and unchanged until EndScope(). Only one scope may be open at a time.
		 */
		B3D_EXPORT void BeginScope(const GpuSubmissionTimeline& timeline);

		/** Ends the scope started with BeginScope(). Drops every allocation and tag of the scope, and its heap references. */
		B3D_EXPORT void EndScope();

		/**
		 * Places @p size bytes of memory with @p alignment in @p pool, for a resource whose first use is in submission
		 * @p firstSubmission of the scope's timeline. Must be called within a scope.
		 *
		 * @param	pool							Pool to place the memory in.
		 * @param	size							Size of the memory, in bytes.
		 * @param	alignment						Required alignment of the memory's offset. Need not be a power of two.
		 * @param	firstSubmission					Index of the submission in the scope's timeline that uses the resource first.
		 * @param	outAllocation					Non-owning allocation referencing the memory. Identifies the memory to Release() and
		 *											TryAllocateAt().
		 * @param	outAcquire						Accesses on the queue of @p firstSubmission that the first use of the resource must be
		 *											ordered after. Also lists the earlier resources on the memory,
		 *											valid until the next call to TryAllocate() or TryAllocateAt().
		 * @param	outLatestPredecessorPassIndex	If not null, receives the latest pass among the last accesses of the earlier
		 *											resources on the memory (the Source of @p outAcquire), as their
		 *											GpuTransientLastUse::Pass reported when they were released. Empty if that Source has
		 *											no accesses.
		 * @return									False if a heap that fits the memory could not be created.
		 */
		B3D_EXPORT bool TryAllocate(IGpuTransientHeapPool& pool, u64 size, u64 alignment, u32 firstSubmission, GpuAllocation& outAllocation, render::GpuAliasAcquire& outAcquire, TOptional<u32>* outLatestPredecessorPassIndex = nullptr);

		/**
		 * Places memory at exactly the location of @p location, an allocation that TryAllocate() or TryAllocateAt() returned in
		 * this or an earlier scope, and whose heap is still referenced. Fails if that memory is not free in the scope, or if
		 * the first use is not ordered after its earlier uses. Parameters otherwise match TryAllocate().
		 */
		B3D_EXPORT bool TryAllocateAt(IGpuTransientHeapPool& pool, const GpuAllocation& location, u32 firstSubmission, GpuAllocation& outAllocation, render::GpuAliasAcquire& outAcquire, TOptional<u32>* outLatestPredecessorPassIndex = nullptr);

		/**
		 * Releases the memory of @p allocation, so later allocations of the scope may reuse it once they are ordered after
		 * @p lastUses. Must be called within the scope that allocated the memory.
		 *
		 * @param	allocation	Allocation returned by TryAllocate() or TryAllocateAt().
		 * @param	lastUses	Last accesses of the resource placed on the memory, at most one per queue, in the scope's timeline.
		 *						Empty if the resource was never accessed, in which case the memory keeps the accesses of the
		 *						resources released on it before.
		 * @param	owner		Resource placed on the memory. Reported to later allocations of the memory.
		 */
		B3D_EXPORT void Release(const GpuAllocation& allocation, TArrayView<const GpuTransientLastUse> lastUses, IGpuResource* owner);

		/** Returns the memory use of the open scope, or of the last scope if none is open. */
		B3D_EXPORT GpuTransientScopeStatistics GetStatistics() const;

	private:
		static constexpr u32 kNoTag = ~0u;
		static constexpr u32 kInvalidIndex = ~0u;

		/** Last use of released memory on one queue. */
		struct TagUse
		{
			TagUse(GpuQueueId queue, u32 lastSubmission, u32 lastPass, const render::GpuAccessScope& access)
				: Queue(queue), LastSubmission(lastSubmission), LastPass(lastPass), Access(access)
			{ }

			GpuQueueId Queue;
			u32 LastSubmission; /**< Index of the submission in the scope's timeline. */
			u32 LastPass; /**< See GpuTransientLastUse::Pass. */
			render::GpuAccessScope Access;
		};

		/** Last uses of the resource released on a range of memory in the scope. */
		struct Tag
		{
			u32 FirstUse = 0; /**< Index of the tag's first use in mTagUses. */
			u32 UseCount = 0; /**< At most one use per queue. */

			IGpuResource* Owner = nullptr; /**< Resource released on the memory. */
		};

		/** Range of heap memory, tagged with its last uses. */
		struct Segment
		{
			Segment(u64 offset, u64 size, u32 tag)
				: Offset(offset), Size(size), Tag(tag)
			{ }

			u64 GetEnd() const { return Offset + Size; }

			u64 Offset;
			u64 Size;
			u32 Tag; /**< Index into mTags, or kNoTag if the memory has no earlier uses in the scope. */
		};

		/** Heap the scope placed memory on, and its free memory in the scope. */
		struct Heap
		{
			Heap(IGpuTransientHeapPool* pool, u32 slot, const GpuTransientHeap& heap)
				: Pool(pool), Slot(slot), Handle(heap.Heap), Size(heap.Size)
			{ }

			IGpuTransientHeapPool* Pool;
			u32 Slot; /**< Slot of the heap in its pool. */
			IGpuHeap* Handle; /**< Heap the scope holds a reference to. */
			u64 Size;
			TArray<Segment> FreeSegments; /**< Ordered by offset. Adjacent segments always have different tags. */
		};

		/** Live allocation, and the tagged segments it was placed over. */
		struct Allocation
		{
			u32 HeapIndex = kInvalidIndex; /**< Index into mHeaps, or kInvalidIndex if the allocation slot is unused. */
			u64 Offset = 0;
			u64 Size = 0;
			u32 FirstInheritedSegment = 0; /**< Index of the allocation's first inherited segment in mInheritedSegments. */
			u32 InheritedSegmentCount = 0;
		};

		/** Returns the index of the scope's heap in @p slot of @p pool, or kInvalidIndex if the scope has not placed memory on it. */
		u32 FindHeap(const IGpuTransientHeapPool& pool, u32 slot) const;

		/** Adds @p heap, acquired from @p slot of @p pool, to the scope with all of its memory free. Returns its index in mHeaps. */
		u32 AddHeap(IGpuTransientHeapPool& pool, u32 slot, const GpuTransientHeap& heap);

		/**
		 * Returns true if memory tagged with @p tag may be reused by a resource whose first use is in @p firstSubmission: its
		 * last uses on every queue are ordered before the first use.
		 */
		bool IsEligible(u32 tag, u32 firstSubmission) const;

		/**
		 * Allocates @p size bytes at @p offset of the heap at @p heapIndex, over its free segments @p firstSegmentIndex to
		 * @p lastSegmentIndex. Returns the allocation and the acquire of its first use in @p firstSubmission, along with the latest pass
		 * among the acquire's accesses if @p outLatestPredecessorPassIndex is not null.
		 */
		void Place(u32 heapIndex, u32 firstSegmentIndex, u32 lastSegmentIndex, u64 offset, u64 size, u32 firstSubmission, GpuAllocation& outAllocation, render::GpuAliasAcquire& outAcquire, TOptional<u32>* outLatestPredecessorPassIndex);

		/** Returns the live allocation that @p allocation refers to. */
		Allocation& GetAllocation(const GpuAllocation& allocation);

		/** Adds @p segment to the free memory of @p heap, merging it with adjacent segments with the same tag. */
		static void InsertFreeSegment(Heap& heap, const Segment& segment);

		const GpuSubmissionTimeline* mTimeline = nullptr; /**< Timeline of the open scope, or null outside of a scope. */
		bool mIsAliasingEnabled = true;
		bool mIsAliasingAcrossQueuesEnabled = true;

		TArray<Heap> mHeaps;
		TArray<Tag> mTags;
		TArray<TagUse> mTagUses; /**< Uses of every tag of the scope, in tag order. Tags never change once created. */
		TArray<Allocation> mAllocations;

		/**
		 * Inherited segments of every allocation placed in the scope, in placement order. Segments of released allocations stay
		 * until the scope ends.
		 */
		TArray<Segment> mInheritedSegments;
		TArray<u32> mFreeAllocationIndices;

		u64 mUsedBytes = 0;
		u64 mPeakUsedBytes = 0;
		u64 mRequestedBytes = 0;

		TInlineArray<IGpuResource*, 4> mPredecessors; /**< Earlier resources on the memory of the last allocation. */
	};

	/** @} */
} // namespace b3d
