//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "GpuBackend/B3DGpuVirtualMemory.h"
#include "Threading/B3DThreading.h"

namespace b3d
{
	class GpuPageMappingQueue;
	class IGpuCompletionTracker;
	class IGpuPagePool;

	/** @addtogroup GpuBackend
	 *  @{
	 */

	/**
	 * Tracks which pages of a virtual buffer or texture are mapped to heap memory, and which decommitted pages are waiting for the GPU to
	 * finish their frame before their memory is unmapped and returned to the page pool.
	 *
	 * Commit and decommit pages through the device's GpuPageMappingQueue, passing this table as a parameter.
	 *
	 * @note	Thread safe.
	 */
	class GpuPageTable
	{
	public:
		/**
		 * Creates the table of @p resource, a virtual buffer or texture with @p pageCount pages. @p queue commits and decommits its pages,
		 * and commits take memory from @p pagePool.
		 */
		B3D_EXPORT GpuPageTable(GpuPageMappingQueue& queue, IGpuResource& resource, u32 pageCount, IGpuPagePool& pagePool, GpuPageTableFlags flags);

		/**
		 * Unregisters the table from its queue, and returns committed memory to the page pool once the GPU finishes the work submitted so
		 * far. Must be destroyed before its resource.
		 */
		B3D_EXPORT ~GpuPageTable();

		GpuPageTable(const GpuPageTable&) = delete;
		GpuPageTable& operator=(const GpuPageTable&) = delete;

		/** Returns true if every page of @p range has memory. */
		B3D_EXPORT bool IsCommitted(const GpuPageRange& range) const;

		/** Returns the number of pages of the resource. */
		u32 GetPageCount() const { return mPageCount; }

		/** Returns the number of pages that have memory. */
		B3D_EXPORT u32 GetCommittedPageCount() const;

	private:
		friend class GpuPageMappingQueue;

		/** Consecutive pages of a heap, or no memory. */
		struct RunMemory
		{
			RunMemory() = default;
			RunMemory(IGpuHeap* heap, u32 firstHeapPageIndex, bool isOwned)
				: Heap(heap), FirstHeapPageIndex(firstHeapPageIndex), IsOwned(isOwned)
			{ }

			/** Returns the memory starting @p pageCount pages later. */
			RunMemory Offset(u32 pageCount) const { return Heap != nullptr ? RunMemory(Heap, FirstHeapPageIndex + pageCount, IsOwned) : RunMemory(); }

			IGpuHeap* Heap = nullptr; /**< Null for no memory. */
			u32 FirstHeapPageIndex = 0;
			bool IsOwned = false; /**< True if the table committed the memory from the page pool. */
		};

		/** Consecutive pages that have memory, or a pending removal. */
		struct Run
		{
			Run() = default;

			GpuPageRange Pages;
			RunMemory Memory; /**< Memory the GPU maps to the pages. None while HasPendingRemoval. */

			/**
			 * True if the pages were unmapped while the GPU still maps OldMemory to them. The removal is queued once frame RemovalFrame
			 * completes, and owned OldMemory then goes back to the page pool.
			 */
			bool HasPendingRemoval = false;
			RunMemory OldMemory;
			u64 RemovalFrame = 0;
		};

		/**
		 * Gives memory from mPagePool to uncommitted pages of @p range and appends the resulting page mappings to @p outAdds. Returns false
		 * without changing the table if a page has a pending external removal or the pool is out of memory. Must be called with mMutex locked.
		 */
		bool TryCommitFromPoolLocked(const GpuPageRange& range, FrameVector<GpuPageMapping>& outAdds);

		/**
		 * Gives non-owned @p memory to the pages starting at @p firstPageIndex and writes the resulting mapping to @p outAdd. Returns false
		 * without changing the table if any page already has memory or a pending removal. Must be called with mMutex locked.
		 */
		bool TryCommitExternalLocked(u32 firstPageIndex, const GpuPageAllocation& memory, GpuPageMapping& outAdd);

		/**
		 * Marks committed pages of @p range as pending removal at @p currentFrame. Returns true if the table has any pending removals. Must be
		 * called with mMutex locked.
		 */
		bool DecommitLocked(const GpuPageRange& range, u64 currentFrame);

		/**
		 * Collects pending removals whose frame @p frameCompletionTracker reports complete into @p outRemovals, and their owned memory into
		 * @p outReleasedMemory. Returns true if removals are still pending. Must be called with mMutex locked.
		 */
		bool TakeCompletedRemovalsLocked(const IGpuCompletionTracker& frameCompletionTracker, FrameVector<GpuPageMapping>& outRemovals,
			TInlineArray<GpuPageAllocation, 4>& outReleasedMemory);

		/** Returns the index of the first run that ends after @p pageIndex, or the run count if none does. Must be called with mMutex locked. */
		u32 FindRunIndex(u32 pageIndex) const;

		/** Splits the run that contains @p pageIndex, unless it starts there. Must be called with mMutex locked. */
		void SplitRunAt(u32 pageIndex);

		/**
		 * Replaces runs @p firstRunIndex to @p endRunIndex (exclusive) with @p runs, which are sorted and cover no other pages, and merges
		 * them with their neighbours. Must be called with mMutex locked.
		 */
		void ReplaceRuns(u32 firstRunIndex, u32 endRunIndex, TArrayView<const Run> runs);

		/**
		 * Removes the runs from @p firstRunIndex to @p endRunIndex (exclusive) that have neither memory nor a pending removal, and merges
		 * adjacent runs with contiguous memory, including the runs on both sides of the range. Must be called with mMutex locked.
		 */
		void MergeRuns(u32 firstRunIndex, u32 endRunIndex);

		/** Returns true if a page of @p range has memory or a pending removal. Must be called with mMutex locked. */
		bool HasRunsIn(const GpuPageRange& range) const;

		/** Returns true if a run has a pending removal. Must be called with mMutex locked. */
		bool HasPendingRemovals() const { return mPendingRemovalPageCount > 0; }

		GpuPageMappingQueue& mQueue;
		IGpuResource& mResource;
		IGpuPagePool& mPagePool;
		u32 mPageCount = 0;
		GpuPageTableFlags mFlags;

		TArray<Run> mRuns; /**< Sorted by first page and non-overlapping. Adjacent runs with contiguous memory are merged. */
		u32 mCommittedPageCount = 0;
		u32 mPendingRemovalPageCount = 0; /**< Number of pages of runs with a pending removal. */
		mutable Mutex mMutex;
	};

	/** @} */
} // namespace b3d
