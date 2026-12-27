//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Math/B3DVector3I.h"

namespace b3d
{
	struct IGpuHeap;
	class IGpuResource;
	class GpuVirtualTextureLayout;

	/** @addtogroup GpuBackend
	 *  @{
	 */

	/** Size of a page of virtual GPU memory, in bytes. The same on every device. */
	constexpr u32 kGpuPageSize = 64 * 1024;

	/** Returns the number of pages (see kGpuPageSize) that hold @p size bytes. */
	constexpr u32 GetGpuPageCount(u64 size) { return (u32)Math::DivideAndRoundUp(size, (u64)kGpuPageSize); }

	/** Consecutive pages, of a virtual texture or buffer or of a heap. */
	struct GpuPageRange
	{
		GpuPageRange() = default;
		GpuPageRange(u32 firstPageIndex, u32 pageCount)
			: FirstPageIndex(firstPageIndex), PageCount(pageCount)
		{ }

		/** Returns the index of the page after the last page of the range. */
		u32 GetEndPageIndex() const { return FirstPageIndex + PageCount; }

		/** Returns true if the range shares a page with @p other. */
		bool Overlaps(const GpuPageRange& other) const { return FirstPageIndex < other.GetEndPageIndex() && other.FirstPageIndex < GetEndPageIndex(); }

		u32 FirstPageIndex = 0;
		u32 PageCount = 0;
	};

	/** Consecutive pages of memory in a heap. */
	struct GpuPageAllocation
	{
		GpuPageAllocation() = default;
		GpuPageAllocation(IGpuHeap* heap, const GpuPageRange& pages)
			: Heap(heap), Pages(pages)
		{ }

		IGpuHeap* Heap = nullptr; /**< Null for no memory. */
		GpuPageRange Pages; /**< Pages of Heap. */
	};

	/** Heap memory that a page range of a virtual buffer or texture maps to, replacing the memory it mapped to before. */
	struct GpuPageMapping
	{
		GpuPageMapping() = default;
		GpuPageMapping(IGpuResource* resource, const GpuPageRange& pages, IGpuHeap* heap, u32 firstHeapPageIndex)
			: Resource(resource), Pages(pages), Heap(heap), FirstHeapPageIndex(firstHeapPageIndex)
		{ }

		IGpuResource* Resource = nullptr;
		GpuPageRange Pages; /**< Pages of Resource. */
		IGpuHeap* Heap = nullptr; /**< Heap whose pages become the memory of Pages. Null unmaps them. */
		u32 FirstHeapPageIndex = 0; /**< Index of the page of Heap that the first page of Pages maps to. */
	};

	/** Describes the geometry and tiling of a virtual texture for constructing a GpuVirtualTextureLayout. */
	struct GpuVirtualTextureLayoutDescription
	{
		GpuVirtualTextureLayoutDescription() = default;

		Vector3I Size; /**< Texels of mip level 0. */
		u32 MipLevelCount = 0; /**< Number of mip levels, the tail included. */
		u32 ArrayLayerCount = 1; /**< Number of array layers (or cubemap faces). One for 3D textures, whose tiles extend over depth instead. */
		Vector3I TileSize; /**< Texels one page covers in a mip level outside the tail. */
		u32 FirstTailMipLevel = 0; /**< This mip level and all smaller ones share the tail pages. Equals MipLevelCount if there is no tail. */
		u32 TailPageCount = 0;
		bool HasSharedTail = false; /**< One tail for all array layers, instead of one per layer. */
	};

	/** Kind of region a GpuVirtualTexturePageRun covers. */
	enum class GpuVirtualTexturePageRunType : u8
	{
		MipTiles, /**< Consecutive tiles of one mip level outside the tail, in raster order (depth slice, row, column). */
		LayerTail, /**< Consecutive pages of one array layer's mip tail. */
		SharedTail /**< Consecutive pages of the mip tail shared by all array layers. */
	};

	/**
	 * Consecutive pages of a virtual texture that all belong to one mip level of one array layer, or to one mip tail.
	 * Produced by iterating GpuVirtualTextureLayout::GetPageRuns().
	 */
	struct GpuVirtualTexturePageRun
	{
		GpuVirtualTexturePageRun() = default;
		GpuVirtualTexturePageRun(GpuVirtualTexturePageRunType type, const GpuPageRange& pages, u32 arrayLayer, u32 mipLevel, u32 firstTileIndex, const Vector3I& tileCount)
			: Type(type), Pages(pages), ArrayLayer(arrayLayer), MipLevel(mipLevel), FirstTileIndex(firstTileIndex), TileCount(tileCount)
		{ }

		/** Returns true if the run covers pages of a mip tail (LayerTail or SharedTail). */
		bool IsTail() const { return Type != GpuVirtualTexturePageRunType::MipTiles; }

		/** Returns the 3D tile coordinates of the page at @p tileOffset from the start of the run. Only valid for MipTiles runs. */
		B3D_EXPORT Vector3I GetTileCoordinate(u32 tileOffset = 0) const;

		GpuVirtualTexturePageRunType Type = GpuVirtualTexturePageRunType::MipTiles;
		GpuPageRange Pages; /**< Pages of the texture covered by this run. */
		u32 ArrayLayer = 0; /**< Array layer of the run. Zero for SharedTail. */
		u32 MipLevel = 0; /**< Mip level of the run. Equals FirstTailMipLevel for tail runs. */
		u32 FirstTileIndex = 0; /**< Raster index of the first tile within MipLevel, or first page index within the tail. */
		Vector3I TileCount; /**< Number of tiles of MipLevel along each axis. Only valid for MipTiles runs. */
	};

	/**
	 * Range of GpuVirtualTexturePageRun entries covering a GpuPageRange in page order, returned by GpuVirtualTextureLayout::GetPageRuns().
	 * Performs no heap allocations and advances across consecutive mip levels and array layers in constant time.
	 */
	class GpuVirtualTexturePageRunRange
	{
	public:
		class Iterator
		{
		public:
			Iterator() = default;
			B3D_EXPORT Iterator(const GpuVirtualTextureLayout* layout, u32 pageIndex, u32 endPageIndex);

			const GpuVirtualTexturePageRun& operator*() const { return mCurrentRun; }
			const GpuVirtualTexturePageRun* operator->() const { return &mCurrentRun; }

			B3D_EXPORT Iterator& operator++();
			bool operator==(const Iterator& other) const { return mPageIndex == other.mPageIndex; }
			bool operator!=(const Iterator& other) const { return mPageIndex != other.mPageIndex; }

		private:
			const GpuVirtualTextureLayout* mLayout = nullptr;
			u32 mPageIndex = 0;
			u32 mEndPageIndex = 0;
			GpuVirtualTexturePageRun mCurrentRun;
		};

		GpuVirtualTexturePageRunRange(const GpuVirtualTextureLayout& layout, const GpuPageRange& range)
			: mLayout(&layout), mRange(range)
		{ }

		Iterator begin() const { return Iterator(mLayout, mRange.FirstPageIndex, mRange.GetEndPageIndex()); }
		Iterator end() const { return Iterator(mLayout, mRange.GetEndPageIndex(), mRange.GetEndPageIndex()); }

	private:
		const GpuVirtualTextureLayout* mLayout = nullptr;
		GpuPageRange mRange;
	};

	/**
	 * How the pages of a virtual texture map to its mip levels, array layers and texels.
	 *
	 * Pages are in this order: the shared tail if there is one, then layer by layer. Within a layer the tail comes first, then the mip levels
	 * from the smallest to the largest. Within a mip level, tiles are in raster order: by depth slice, then row, then column. So the pages a
	 * mip chain needs are one consecutive range per layer, and streaming a mip level in or out commits or decommits the pages next to them.
	 */
	class GpuVirtualTextureLayout
	{
	public:
		GpuVirtualTextureLayout() = default;

		/** Constructs a layout from @p description and computes its per-layer and total page counts. */
		B3D_EXPORT explicit GpuVirtualTextureLayout(const GpuVirtualTextureLayoutDescription& description);

		/** Returns true if the layout describes at least one page. */
		bool IsValid() const { return mPageCount > 0; }

		/** Returns the texel dimensions of mip level 0. */
		const Vector3I& GetSize() const { return mSize; }

		/** Returns the number of mip levels, the tail included. */
		u32 GetMipLevelCount() const { return mMipLevelCount; }

		/** Returns the number of array layers (or cubemap faces). One for 3D textures. */
		u32 GetArrayLayerCount() const { return mArrayLayerCount; }

		/** Returns the texel dimensions one page covers in a mip level outside the tail. */
		const Vector3I& GetTileSize() const { return mTileSize; }

		/** Returns the first mip level whose texels live in the tail, or GetMipLevelCount() if there is no tail. */
		u32 GetFirstTailMipLevel() const { return mFirstTailMipLevel; }

		/** Returns the number of pages in a single mip tail (shared or per-layer). Zero if there is no tail. */
		u32 GetTailPageCount() const { return mTailPageCount; }

		/** Returns true if the texture has a mip tail. */
		bool HasTail() const { return mTailPageCount > 0; }

		/** Returns true if all array layers share one mip tail instead of having one per layer. */
		bool HasSharedTail() const { return mHasSharedTail; }

		/** Returns the number of pages of one array layer, without the shared tail. */
		u32 GetPageCountPerLayer() const { return mPageCountPerLayer; }

		/** Returns the total number of pages of the texture. */
		u32 GetPageCount() const { return mPageCount; }

		/** Returns the texel dimensions of @p mipLevel. */
		B3D_EXPORT Vector3I GetMipSize(u32 mipLevel) const;

		/** Returns the number of tiles of a mip level outside the tail, along each axis. */
		B3D_EXPORT Vector3I GetTileCount(u32 mipLevel) const;

		/** Returns the pages of the mip tail of @p arrayLayer, or of the shared tail if HasSharedTail(). Empty if there is no tail. */
		B3D_EXPORT GpuPageRange GetTailPages(u32 arrayLayer = 0) const;

		/** Returns the pages of one mip level of one array layer. For a tail mip level, returns GetTailPages(arrayLayer). */
		B3D_EXPORT GpuPageRange GetMipLevelPages(u32 arrayLayer, u32 mipLevel) const;

		/**
		 * Returns the pages of all mip levels from @p firstMipLevel to the smallest, of one array layer. One consecutive range. A shared tail
		 * is not part of the range unless @p firstMipLevel is a tail mip level, see GetTailPages().
		 */
		B3D_EXPORT GpuPageRange GetMipChainPages(u32 arrayLayer, u32 firstMipLevel) const;

		/** Returns the page that holds one tile of a mip level outside the tail. */
		B3D_EXPORT u32 GetPageIndex(u32 arrayLayer, u32 mipLevel, const Vector3I& tile) const;

		/** Splits @p range into consecutive per-layer, per-mip (or mip tail) runs in page order. */
		B3D_EXPORT GpuVirtualTexturePageRunRange GetPageRuns(const GpuPageRange& range) const;

	private:
		Vector3I mSize;
		u32 mMipLevelCount = 0;
		u32 mArrayLayerCount = 0;
		Vector3I mTileSize;
		u32 mFirstTailMipLevel = 0;
		u32 mTailPageCount = 0;
		bool mHasSharedTail = false;
		u32 mPageCountPerLayer = 0;
		u32 mPageCount = 0;
	};

	/** Flags that describe the resource of a GpuPageTable. */
	enum class GpuPageTableFlag
	{
		None = 0,

		/** The resource has a bindless slot, so any command buffer that binds a bindless heap may read it. */
		Bindless = 1 << 0
	};

	using GpuPageTableFlags = Flags<GpuPageTableFlag>;
	B3D_FLAGS_OPERATORS(GpuPageTableFlag);

	/** @} */
} // namespace b3d
