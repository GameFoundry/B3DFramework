//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DMetalGpuParameterSetPool.h"
#include "B3DMetalGpuDevice.h"
#include "B3DMetalGpuMemoryManager.h"
#include "B3DMetalGpuParameterSet.h"
#include "B3DMetalGpuPipelineParameterLayout.h"
#include "B3DMetalShaderABI.h"
#include "Debug/B3DLog.h"
#include "Utility/B3DBitwise.h"

namespace b3d
{
	namespace render
	{
		MetalGpuParameterSetPool::MetalGpuParameterSetPool(MetalGpuDevice& device, const GpuParameterSetPoolCreateInformation& createInformation)
			: GpuParameterSetPool(createInformation), mDevice(device)
		{
		}

		MetalGpuParameterSetPool::~MetalGpuParameterSetPool()
		{
			// The owning work context drains its GPU work before tearing down the pool, so nothing can still read these.
			MetalGpuMemoryManager& memoryManager = mDevice.GetMemoryManager();
			for (Block& block : mBlocks)
				memoryManager.FreeMemory(block.Buffer, block.Allocation);

			for (DirectBuffer& buffer : mDirectBuffers)
				memoryManager.FreeMemory(buffer.Buffer, buffer.Allocation);

			mBlocks.clear();
			mDirectBuffers.clear();
		}

		TShared<GpuParameterSet> MetalGpuParameterSetPool::Create(const TShared<GpuPipelineParameterSetLayout>& layout, u32 setIndex, GpuObjectCreateFlags flags)
		{
			if (setIndex > kMetalMaximumParameterSetIndex)
			{
				B3D_LOG(Error, LogRenderBackend, "Metal parameter set index {0} exceeds the supported maximum of {1}.", setIndex, kMetalMaximumParameterSetIndex);
				return nullptr;
			}

			const bool isTransient = mInformation.Mode == GpuParameterSetPoolMode::Transient;
			if (isTransient)
			{
				if (mAllocatedSetCount >= mInformation.MaxSets)
					return nullptr;

				mAllocatedSetCount++;
			}

			MetalGpuParameters* rawParameterSet = new(B3DAllocate<MetalGpuParameters>()) MetalGpuParameters(mDevice, layout, setIndex, isTransient ? this : nullptr);

			TShared<MetalGpuParameters> parameterSet = flags.IsSet(GpuObjectCreateFlag::RenderThreadDestroy) ? B3DMakeSharedFromExisting(rawParameterSet) : GpuDevice::MakeSharedStandalone(rawParameterSet);
			parameterSet->SetShared(parameterSet);

			if (!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
			{
				parameterSet->Initialize();
				if (!parameterSet->IsArgumentBufferAllocated())
					return nullptr;
			}

			return parameterSet;
		}

		void MetalGpuParameterSetPool::Reset()
		{
			if (mInformation.Mode == GpuParameterSetPoolMode::Persistent)
			{
				B3D_LOG(Error, LogRenderBackend, "Cannot perform Reset on a Persistent mode parameter set pool.");
				return;
			}

			mAllocatedSetCount = 0;

			// Rewind the ring but keep its blocks, so subsequent frames reuse them. The caller guarantees no in-flight
			// command buffer references any set that owned a slice.
			for (Block& block : mBlocks)
				block.Cursor = 0;

			// Dedicated buffers are not part of the ring. Reset invalidates every set the pool handed out, so they can go.
			MetalGpuMemoryManager& memoryManager = mDevice.GetMemoryManager();
			for (DirectBuffer& buffer : mDirectBuffers)
				memoryManager.FreeMemory(buffer.Buffer, buffer.Allocation);

			mDirectBuffers.clear();
		}

		id<MTLBuffer> MetalGpuParameterSetPool::AcquireArgumentBufferSlice(u64 size, u32 alignment, u64& outOffset)
		{
			outOffset = 0;
			if (size == 0)
				return nil;

			// Oversized requests get a dedicated buffer rather than pinning most of a block.
			if (size > kLargeSliceThreshold)
			{
				DirectBuffer direct;
				direct.Buffer = AllocateBuffer(size, direct.Allocation);
				if (direct.Buffer == nil)
				{
					B3D_LOG(Error, LogRenderBackend, "MetalGpuParameterSetPool: direct-path argument buffer allocation failed for {0} bytes.", size);
					return nil;
				}

				mDirectBuffers.push_back(direct);
				return direct.Buffer;
			}

			// Scan from oldest to newest so allocations cluster in the first block and later blocks only light up
			// under pressure.
			for (Block& block : mBlocks)
			{
				const u64 alignedCursor = Bitwise::AlignUp<u64>(block.Cursor, alignment);
				if (alignedCursor + size <= block.Size)
				{
					block.Cursor = alignedCursor + size;
					outOffset = alignedCursor;
					return block.Buffer;
				}
			}

			// No existing block has room. A fresh block starts at offset zero, which satisfies any alignment, and is at
			// least as large as the request.
			Block* grown = GrowByBlock(std::max<u64>(kDefaultBlockSize, size));
			if (grown == nullptr)
				return nil;

			grown->Cursor = size;
			return grown->Buffer;
		}

		MetalGpuParameterSetPool::Block* MetalGpuParameterSetPool::GrowByBlock(u64 minimumSize)
		{
			Block block;
			block.Buffer = AllocateBuffer(minimumSize, block.Allocation);
			if (block.Buffer == nil)
			{
				B3D_LOG(Error, LogRenderBackend, "MetalGpuParameterSetPool: failed to grow ring by a {0}-byte block.", minimumSize);
				return nullptr;
			}

			block.Size = minimumSize;
			mBlocks.push_back(block);

			return &mBlocks.back();
		}

		id<MTLBuffer> MetalGpuParameterSetPool::AllocateBuffer(u64 size, GpuAllocation& outAllocation)
		{
			MetalGpuMemoryManager& memoryManager = mDevice.GetMemoryManager();
			const MetalMemoryType memoryType = MetalMemoryType::Shared;

			return memoryManager.CreateBuffer(size, memoryType, GpuAllocation::CreatePending(memoryManager.GetPersistentAllocator(ToGpuMemoryType(memoryType))), outAllocation);
		}
	} // namespace render
} // namespace b3d
