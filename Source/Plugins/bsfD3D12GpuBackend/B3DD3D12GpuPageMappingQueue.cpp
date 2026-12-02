//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DD3D12GpuPageMappingQueue.h"
#include "B3DD3D12GpuDevice.h"
#include "B3DD3D12GpuBuffer.h"
#include "B3DD3D12GpuTimelineFence.h"
#include "B3DD3D12HeapBackend.h"
#include "B3DD3D12Texture.h"
#include "GpuBackend/B3DGpuVirtualMemory.h"
#include "GpuBackend/Allocators/B3DGpuResource.h"

#include <algorithm>

using namespace b3d;
using namespace b3d::render;

namespace
{
	/** Range of tiles of a reserved resource, mapped to as many consecutive tiles of a heap. */
	struct D3D12TileRange
	{
		D3D12TileRange(const D3D12_TILED_RESOURCE_COORDINATE& coordinate, u32 tileCount, u32 firstHeapTileIndex)
			: Coordinate(coordinate), TileCount(tileCount), FirstHeapTileIndex(firstHeapTileIndex)
		{ }

		D3D12_TILED_RESOURCE_COORDINATE Coordinate; /**< First tile of the range. */
		u32 TileCount = 0;
		u32 FirstHeapTileIndex = 0; /**< Ignored if the range is unmapped. */
	};

	/**
	 * Adds the tile ranges of @p mapping to @p outRanges. The tiles of a buffer are its pages. The pages of a texture become one range per mip
	 * level, since a range covers the tiles of a mip level in raster order and then moves on to the next subresource, while the texture's
	 * page order has the mip levels from the smallest to the largest (see GpuVirtualTextureLayout).
	 */
	void AddTileRanges(const GpuPageMapping& mapping, FrameVector<D3D12TileRange>& outRanges)
	{
		const auto fnAddRange = [&mapping, &outRanges](u32 pageIndex, u32 endPageIndex, u32 subresource, u32 tileX, u32 tileY)
		{
			D3D12_TILED_RESOURCE_COORDINATE coordinate = {};
			coordinate.X = tileX;
			coordinate.Y = tileY;
			coordinate.Subresource = subresource;

			outRanges.push_back(D3D12TileRange(coordinate, endPageIndex - pageIndex, mapping.FirstHeapPageIndex + pageIndex - mapping.Pages.FirstPageIndex));
		};

		const u32 endPageIndex = mapping.Pages.GetEndPageIndex();
		IGpuImageResource* const imageResource = mapping.Resource->AsImage();
		if(imageResource == nullptr)
		{
			fnAddRange(mapping.Pages.FirstPageIndex, endPageIndex, 0, mapping.Pages.FirstPageIndex, 0);
			return;
		}

		const D3D12Image& image = static_cast<const D3D12Image&>(*imageResource);
		if(!B3D_ENSURE(image.IsReserved()))
			return;

		// Every array layer has a tail of its own (see TryGetReservedTextureLayout() in B3DD3D12Texture.cpp)
		const GpuVirtualTextureLayout& layout = static_cast<const D3D12ReservedImage&>(image).GetPageLayout();
		u32 pageIndex = mapping.Pages.FirstPageIndex;
		while(pageIndex < endPageIndex)
		{
			const u32 arrayLayer = pageIndex / layout.PageCountPerLayer;
			const u32 firstLayerPageIndex = arrayLayer * layout.PageCountPerLayer;
			const u32 firstSubresource = arrayLayer * layout.MipLevelCount;

			// Tiles of the packed mip levels are addressed by their index in the tail, at the subresource of the first packed mip level
			const u32 tailEndPageIndex = firstLayerPageIndex + layout.TailPageCount;
			if(pageIndex < tailEndPageIndex)
			{
				const u32 rangeEndPageIndex = std::min(tailEndPageIndex, endPageIndex);
				fnAddRange(pageIndex, rangeEndPageIndex, firstSubresource + layout.FirstTailMipLevel, pageIndex - firstLayerPageIndex, 0);
				pageIndex = rangeEndPageIndex;
				continue;
			}

			// Mip levels follow the tail, from the smallest to the largest
			u32 mipLevel = layout.FirstTailMipLevel - 1;
			u32 firstMipPageIndex = tailEndPageIndex;
			Vector3I tileCount = layout.GetTileCount(mipLevel);
			while(pageIndex >= firstMipPageIndex + (u32)(tileCount.X * tileCount.Y))
			{
				firstMipPageIndex += (u32)(tileCount.X * tileCount.Y);
				mipLevel--;
				tileCount = layout.GetTileCount(mipLevel);
			}

			const u32 rangeEndPageIndex = std::min(firstMipPageIndex + (u32)(tileCount.X * tileCount.Y), endPageIndex);
			const u32 tileIndex = pageIndex - firstMipPageIndex;
			fnAddRange(pageIndex, rangeEndPageIndex, firstSubresource + mipLevel, tileIndex % (u32)tileCount.X, tileIndex / (u32)tileCount.X);
			pageIndex = rangeEndPageIndex;
		}
	}
} // namespace

D3D12GpuPageMappingQueue::D3D12GpuPageMappingQueue(D3D12GpuDevice& device, const IGpuCompletionTracker& frameCompletionTracker, ID3D12CommandQueue* commandQueue)
	: GpuPageMappingQueue(device, frameCompletionTracker), mCommandQueue(commandQueue)
{ }

void D3D12GpuPageMappingQueue::QueueMapInternal(TArrayView<const GpuPageMapping> mappings, const GpuTimelineFenceAndValue& signalFence)
{
	if(!B3D_ENSURE_LOG(mCommandQueue != nullptr, "The D3D12 device doesn't support page mappings."))
		return;

	// Submissions that use the changed resources wait for the fence
	ID3D12Fence* const fence = signalFence.Fence != nullptr ? static_cast<D3D12GpuTimelineFence&>(*signalFence.Fence).GetD3D12Fence() : nullptr;
	if(!B3D_ENSURE(fence != nullptr))
		return;

	static_assert(D3D12_TILED_RESOURCE_TILE_SIZE_IN_BYTES == kGpuPageSize, "A tile of a reserved resource must be one page.");

	// Mappings of one resource to one heap, executed by one UpdateTileMappings() call
	struct TileMappingGroup
	{
		TileMappingGroup(IGpuResource* resource, IGpuHeap* heap)
			: Resource(resource), Heap(heap)
		{ }

		IGpuResource* Resource = nullptr;
		IGpuHeap* Heap = nullptr;
		u32 FirstRangeIndex = 0;
		u32 RangeCount = 0;
		u32 FilledRangeCount = 0;
	};

	// Number of pending updates past which UpdateTileMappings() slows down (measured on NVIDIA and AMD). A call never holds more ranges.
	static constexpr u32 kMaximumRangeCountPerCall = 128;

	FrameAllocatorScope frameScope;

	// A resource maps to several heaps, since the page pool grows in heaps of gpu.VirtualMemory.PageHeapSize, and removals map to none. A
	// mapping joins the latest group of its resource only if that group maps to the same heap, so mappings of the same pages execute in
	// order. Every mapping becomes one or more tile ranges of its group (see AddTileRanges()).
	FrameVector<TileMappingGroup> groups;
	FrameVector<D3D12TileRange> tileRanges;
	FrameVector<u32> groupIndices;
	FrameUnorderedMap<IGpuResource*, u32> latestGroupIndices;
	tileRanges.reserve(mappings.size());
	groupIndices.reserve(mappings.size());
	for(const GpuPageMapping& mapping : mappings)
	{
		u32 groupIndex = (u32)groups.size();
		const auto latestGroupIterator = latestGroupIndices.find(mapping.Resource);
		if(latestGroupIterator != latestGroupIndices.end() && groups[latestGroupIterator->second].Heap == mapping.Heap)
			groupIndex = latestGroupIterator->second;
		else
		{
			groups.push_back(TileMappingGroup(mapping.Resource, mapping.Heap));
			latestGroupIndices[mapping.Resource] = groupIndex;
		}

		const u32 firstNewRangeIndex = (u32)tileRanges.size();
		AddTileRanges(mapping, tileRanges);
		groups[groupIndex].RangeCount += (u32)tileRanges.size() - firstNewRangeIndex;
		groupIndices.resize(tileRanges.size(), groupIndex);
	}

	u32 nextRangeIndex = 0;
	for(TileMappingGroup& group : groups)
	{
		group.FirstRangeIndex = nextRangeIndex;
		nextRangeIndex += group.RangeCount;
	}

	// Every tile range is one region of the resource and one range of the heap, of the same size. The ranges of a group are consecutive.
	const u32 rangeCount = (u32)tileRanges.size();
	FrameVector<D3D12_TILED_RESOURCE_COORDINATE> regionCoordinates(rangeCount);
	FrameVector<D3D12_TILE_REGION_SIZE> regionSizes(rangeCount);
	FrameVector<D3D12_TILE_RANGE_FLAGS> rangeFlags(rangeCount);
	FrameVector<UINT> heapRangeFirstTileIndices(rangeCount);
	FrameVector<UINT> rangeTileCounts(rangeCount);
	for(u32 tileRangeIndex = 0; tileRangeIndex < rangeCount; tileRangeIndex++)
	{
		const D3D12TileRange& tileRange = tileRanges[tileRangeIndex];
		TileMappingGroup& group = groups[groupIndices[tileRangeIndex]];
		const u32 rangeIndex = group.FirstRangeIndex + group.FilledRangeCount++;

		regionCoordinates[rangeIndex] = tileRange.Coordinate;
		regionSizes[rangeIndex].NumTiles = tileRange.TileCount;
		rangeFlags[rangeIndex] = group.Heap != nullptr ? D3D12_TILE_RANGE_FLAG_NONE : D3D12_TILE_RANGE_FLAG_NULL;
		heapRangeFirstTileIndices[rangeIndex] = tileRange.FirstHeapTileIndex;
		rangeTileCounts[rangeIndex] = tileRange.TileCount;
	}

	for(const TileMappingGroup& group : groups)
	{
		IGpuImageResource* const imageResource = group.Resource->AsImage();
		ID3D12Resource* const resource = imageResource != nullptr ? static_cast<D3D12Image*>(imageResource)->GetD3D12Resource() :
			static_cast<D3D12Buffer*>(group.Resource->AsBuffer())->GetD3D12Resource();
		ID3D12Heap* const heap = group.Heap != nullptr ? ToD3D12GpuHeap(group.Heap).Heap.Get() : nullptr;

		const u32 endRangeIndex = group.FirstRangeIndex + group.RangeCount;
		for(u32 firstRangeIndex = group.FirstRangeIndex; firstRangeIndex < endRangeIndex; firstRangeIndex += kMaximumRangeCountPerCall)
		{
			const u32 rangeCount = std::min(kMaximumRangeCountPerCall, endRangeIndex - firstRangeIndex);
			mCommandQueue->UpdateTileMappings(resource, rangeCount, &regionCoordinates[firstRangeIndex], &regionSizes[firstRangeIndex], heap, rangeCount,
				&rangeFlags[firstRangeIndex], &heapRangeFirstTileIndices[firstRangeIndex], &rangeTileCounts[firstRangeIndex], D3D12_TILE_MAPPING_FLAG_NONE);
		}
	}

	mCommandQueue->Signal(fence, signalFence.Value);

	static_cast<D3D12GpuDevice&>(GetDevice()).LogDebugLayerMessages();
}
