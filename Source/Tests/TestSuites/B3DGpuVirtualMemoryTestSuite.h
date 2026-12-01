//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "Testing/B3DTestSuite.h"

namespace b3d
{
	/** Tests for virtual buffers and textures: the page pool, the page layout of virtual textures and page tables. */
	class GpuVirtualMemoryTestSuite : public TestSuite
	{
	public:
		GpuVirtualMemoryTestSuite();

	private:
		/**
		 * Verifies the page pool on a heap backend stub: best fit and longest-run allocation, heaps added for missing pages, all-or-nothing
		 * failure, pages returned by Free() only once their frame completes, pages returned by FreeAndReclaim() at once, and the release
		 * of idle heaps except for the spares the pool keeps.
		 */
		void TestPagePool();

		/** Verifies the page order of virtual texture layouts, with a tail per layer and a shared tail, and the Null device's tile sizes. */
		void TestTextureLayout();

		/**
		 * Verifies the page table of a virtual buffer on devices that support virtual buffers: commits, decommits whose removal is pending until
		 * their frame completes, re-commits that get the old memory back, commits of memory from an allocation, rejected over pages with
		 * memory or a pending removal, interleaved committed and empty pages, the memory a destroyed buffer returns, and the rejection of invalid ranges
		 * and resources.
		 */
		void TestPageTable();

		/** Verifies that a virtual texture gets a page table with the pages of its layout, on devices that support virtual textures. */
		void TestVirtualTexture();

		/**
		 * Verifies the layouts a GPU device reports for virtual textures: the standard tile shapes, page counts consistent with
		 * GpuVirtualTextureLayout::UpdatePageCounts(), and no layout for 1D, volume, multisampled, render target and depth textures. Not on
		 * the Null device, which TestTextureLayout() covers.
		 */
		void TestVirtualTextureDeviceLayouts();

		/**
		 * Verifies that every mip level and array layer of virtual 2D textures, arrays and cubemaps holds what was uploaded to it, and keeps it
		 * when its pages are decommitted and committed again in one frame. Not on the Null device, whose textures have no memory.
		 */
		void TestVirtualTextureContents();

		/**
		 * Verifies that sampling a virtual texture never goes below its resident mip level: through a parameter set right after the level
		 * changes, through a bindless slot once the frame ends, at explicit levels of detail, and through a view whose first mip level is
		 * finer than the resident one. Also samples after lowering the level and decommitting the finer mip level in the same frame. Not on
		 * the Null device.
		 */
		void TestVirtualTextureResidentMipLevel();

		/** Verifies that a compute program writes a committed mip level of a virtual texture through a storage view. Not on the Null device. */
		void TestVirtualTextureStorageWrites();

		/**
		 * Verifies that writes reach the pages of a virtual buffer committed immediately and queued, and that the contents of committed
		 * pages survive decommits and commits of other pages, on devices that support virtual buffers. Checks contents only on backends
		 * that give buffers memory.
		 */
		void TestVirtualBufferContents();
	};
} // namespace b3d
