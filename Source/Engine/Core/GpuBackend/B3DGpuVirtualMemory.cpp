//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "GpuBackend/B3DGpuVirtualMemory.h"

#include <algorithm>

using namespace b3d;

Vector3I GpuVirtualTexturePageRun::GetTileCoordinate(u32 tileOffset) const
{
	B3D_ASSERT(!IsTail() && tileOffset < Pages.PageCount);

	const u32 tileIndex = FirstTileIndex + tileOffset;
	const u32 tilesPerSlice = (u32)(TileCount.X * TileCount.Y);
	const u32 tileZ = tileIndex / tilesPerSlice;
	const u32 sliceTileIndex = tileIndex % tilesPerSlice;

	return Vector3I((i32)(sliceTileIndex % (u32)TileCount.X), (i32)(sliceTileIndex / (u32)TileCount.X), (i32)tileZ);
}

GpuVirtualTexturePageRunRange::Iterator::Iterator(const GpuVirtualTextureLayout* layout, u32 pageIndex, u32 endPageIndex)
	: mLayout(layout), mPageIndex(pageIndex), mEndPageIndex(endPageIndex)
{
	if(mPageIndex >= mEndPageIndex)
		return;

	B3D_ASSERT(mLayout != nullptr && mEndPageIndex <= mLayout->GetPageCount());

	const u32 sharedTailPageCount = mLayout->HasSharedTail() ? mLayout->GetTailPageCount() : 0;
	if(mPageIndex < sharedTailPageCount)
	{
		const u32 runPageCount = std::min(sharedTailPageCount - mPageIndex, mEndPageIndex - mPageIndex);
		mCurrentRun = GpuVirtualTexturePageRun(GpuVirtualTexturePageRunType::SharedTail, GpuPageRange(mPageIndex, runPageCount), 0, mLayout->GetFirstTailMipLevel(), mPageIndex, Vector3I());
		return;
	}

	const u32 arrayLayer = (mPageIndex - sharedTailPageCount) / mLayout->GetPageCountPerLayer();
	const u32 layerFirstPageIndex = sharedTailPageCount + arrayLayer * mLayout->GetPageCountPerLayer();
	const u32 layerTailPageCount = mLayout->HasSharedTail() ? 0 : mLayout->GetTailPageCount();
	const u32 layerTailEndPageIndex = layerFirstPageIndex + layerTailPageCount;

	if(mPageIndex < layerTailEndPageIndex)
	{
		const u32 runPageCount = std::min(layerTailEndPageIndex - mPageIndex, mEndPageIndex - mPageIndex);
		mCurrentRun = GpuVirtualTexturePageRun(GpuVirtualTexturePageRunType::LayerTail, GpuPageRange(mPageIndex, runPageCount), arrayLayer, mLayout->GetFirstTailMipLevel(), mPageIndex - layerFirstPageIndex, Vector3I());
		return;
	}

	// Mip levels follow the tail, from the smallest to the largest
	u32 mipLevel = mLayout->GetFirstTailMipLevel() - 1;
	u32 mipFirstPageIndex = layerTailEndPageIndex;
	Vector3I tileCount = mLayout->GetTileCount(mipLevel);
	u32 mipPageCount = (u32)(tileCount.X * tileCount.Y * tileCount.Z);
	while(mPageIndex >= mipFirstPageIndex + mipPageCount)
	{
		mipFirstPageIndex += mipPageCount;
		mipLevel--;
		tileCount = mLayout->GetTileCount(mipLevel);
		mipPageCount = (u32)(tileCount.X * tileCount.Y * tileCount.Z);
	}

	const u32 tileIndex = mPageIndex - mipFirstPageIndex;
	const u32 runPageCount = std::min(mipPageCount - tileIndex, mEndPageIndex - mPageIndex);
	mCurrentRun = GpuVirtualTexturePageRun(GpuVirtualTexturePageRunType::MipTiles, GpuPageRange(mPageIndex, runPageCount), arrayLayer, mipLevel, tileIndex, tileCount);
}

GpuVirtualTexturePageRunRange::Iterator& GpuVirtualTexturePageRunRange::Iterator::operator++()
{
	mPageIndex = mCurrentRun.Pages.GetEndPageIndex();
	if(mPageIndex >= mEndPageIndex)
		return *this;

	u32 nextArrayLayer = 0;
	u32 nextMipLevel = 0;
	bool nextIsLayerTail = false;

	if(mCurrentRun.Type == GpuVirtualTexturePageRunType::SharedTail)
	{
		nextArrayLayer = 0;
		nextMipLevel = mLayout->GetFirstTailMipLevel() - 1;
	}
	else if(mCurrentRun.Type == GpuVirtualTexturePageRunType::LayerTail)
	{
		if(mLayout->GetFirstTailMipLevel() > 0)
		{
			nextArrayLayer = mCurrentRun.ArrayLayer;
			nextMipLevel = mLayout->GetFirstTailMipLevel() - 1;
		}
		else
		{
			nextArrayLayer = mCurrentRun.ArrayLayer + 1;
			nextMipLevel = 0;
			nextIsLayerTail = true;
		}
	}
	else if(mCurrentRun.MipLevel > 0)
	{
		nextArrayLayer = mCurrentRun.ArrayLayer;
		nextMipLevel = mCurrentRun.MipLevel - 1;
	}
	else
	{
		nextArrayLayer = mCurrentRun.ArrayLayer + 1;
		nextIsLayerTail = !mLayout->HasSharedTail() && mLayout->GetTailPageCount() > 0;
		nextMipLevel = nextIsLayerTail ? mLayout->GetFirstTailMipLevel() : mLayout->GetFirstTailMipLevel() - 1;
	}

	if(nextIsLayerTail)
	{
		const u32 runPageCount = std::min(mLayout->GetTailPageCount(), mEndPageIndex - mPageIndex);
		mCurrentRun = GpuVirtualTexturePageRun(GpuVirtualTexturePageRunType::LayerTail, GpuPageRange(mPageIndex, runPageCount), nextArrayLayer, nextMipLevel, 0, Vector3I());
	}
	else
	{
		const Vector3I tileCount = mLayout->GetTileCount(nextMipLevel);
		const u32 mipPageCount = (u32)(tileCount.X * tileCount.Y * tileCount.Z);
		const u32 runPageCount = std::min(mipPageCount, mEndPageIndex - mPageIndex);
		mCurrentRun = GpuVirtualTexturePageRun(GpuVirtualTexturePageRunType::MipTiles, GpuPageRange(mPageIndex, runPageCount), nextArrayLayer, nextMipLevel, 0, tileCount);
	}

	return *this;
}

GpuVirtualTextureLayout::GpuVirtualTextureLayout(const GpuVirtualTextureLayoutDescription& description)
	: mSize(description.Size), mMipLevelCount(description.MipLevelCount), mArrayLayerCount(description.ArrayLayerCount),
	  mTileSize(description.TileSize), mFirstTailMipLevel(std::min(description.FirstTailMipLevel, description.MipLevelCount)),
	  mTailPageCount(mFirstTailMipLevel < mMipLevelCount ? description.TailPageCount : 0),
	  mHasSharedTail(mTailPageCount > 0 && description.HasSharedTail)
{
	mPageCountPerLayer = mHasSharedTail ? 0 : mTailPageCount;
	for(u32 mipLevel = 0; mipLevel < mFirstTailMipLevel; mipLevel++)
	{
		const Vector3I tileCount = GetTileCount(mipLevel);
		mPageCountPerLayer += (u32)(tileCount.X * tileCount.Y * tileCount.Z);
	}

	mPageCount = (mHasSharedTail ? mTailPageCount : 0) + mPageCountPerLayer * mArrayLayerCount;
}

Vector3I GpuVirtualTextureLayout::GetMipSize(u32 mipLevel) const
{
	B3D_ASSERT(mipLevel < mMipLevelCount);

	return Vector3I(std::max(mSize.X >> mipLevel, 1), std::max(mSize.Y >> mipLevel, 1), std::max(mSize.Z >> mipLevel, 1));
}

Vector3I GpuVirtualTextureLayout::GetTileCount(u32 mipLevel) const
{
	B3D_ASSERT(mipLevel < mFirstTailMipLevel);

	const Vector3I mipSize = GetMipSize(mipLevel);
	return Vector3I((mipSize.X + mTileSize.X - 1) / mTileSize.X, (mipSize.Y + mTileSize.Y - 1) / mTileSize.Y, (mipSize.Z + mTileSize.Z - 1) / mTileSize.Z);
}

GpuPageRange GpuVirtualTextureLayout::GetTailPages(u32 arrayLayer) const
{
	B3D_ASSERT(arrayLayer < mArrayLayerCount);

	if(mTailPageCount == 0)
		return GpuPageRange();

	if(mHasSharedTail)
		return GpuPageRange(0, mTailPageCount);

	const u32 layerFirstPageIndex = arrayLayer * mPageCountPerLayer;
	return GpuPageRange(layerFirstPageIndex, mTailPageCount);
}

GpuPageRange GpuVirtualTextureLayout::GetMipLevelPages(u32 arrayLayer, u32 mipLevel) const
{
	B3D_ASSERT(arrayLayer < mArrayLayerCount && mipLevel < mMipLevelCount);

	if(mipLevel >= mFirstTailMipLevel)
		return GetTailPages(arrayLayer);

	const u32 sharedTailPageCount = mHasSharedTail ? mTailPageCount : 0;
	const u32 layerFirstPageIndex = sharedTailPageCount + arrayLayer * mPageCountPerLayer;

	// Smaller mip levels come first
	u32 mipFirstPageIndex = layerFirstPageIndex + (mHasSharedTail ? 0 : mTailPageCount);
	for(u32 smallerMipLevel = mipLevel + 1; smallerMipLevel < mFirstTailMipLevel; smallerMipLevel++)
	{
		const Vector3I tileCount = GetTileCount(smallerMipLevel);
		mipFirstPageIndex += (u32)(tileCount.X * tileCount.Y * tileCount.Z);
	}

	const Vector3I tileCount = GetTileCount(mipLevel);
	return GpuPageRange(mipFirstPageIndex, (u32)(tileCount.X * tileCount.Y * tileCount.Z));
}

GpuPageRange GpuVirtualTextureLayout::GetMipChainPages(u32 arrayLayer, u32 firstMipLevel) const
{
	if(firstMipLevel >= mFirstTailMipLevel)
		return GetTailPages(arrayLayer);

	const u32 layerFirstPageIndex = (mHasSharedTail ? mTailPageCount : 0) + arrayLayer * mPageCountPerLayer;
	const GpuPageRange mipLevelPages = GetMipLevelPages(arrayLayer, firstMipLevel);

	return GpuPageRange(layerFirstPageIndex, mipLevelPages.GetEndPageIndex() - layerFirstPageIndex);
}

u32 GpuVirtualTextureLayout::GetPageIndex(u32 arrayLayer, u32 mipLevel, const Vector3I& tile) const
{
	const Vector3I tileCount = GetTileCount(mipLevel);
	B3D_ASSERT(tile.X >= 0 && tile.Y >= 0 && tile.Z >= 0 && tile.X < tileCount.X && tile.Y < tileCount.Y && tile.Z < tileCount.Z);

	const u32 tileIndex = (u32)((tile.Z * tileCount.Y + tile.Y) * tileCount.X + tile.X);
	return GetMipLevelPages(arrayLayer, mipLevel).FirstPageIndex + tileIndex;
}

GpuVirtualTexturePageRunRange GpuVirtualTextureLayout::GetPageRuns(const GpuPageRange& range) const
{
	B3D_ASSERT(range.GetEndPageIndex() <= mPageCount);

	return GpuVirtualTexturePageRunRange(*this, range);
}
