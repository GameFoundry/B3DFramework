//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DMetalGpuMemoryManager.h"
#include "B3DMetalGpuDevice.h"
#include "B3DMetalTexture.h"
#include "B3DMetalUtility.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/Allocators/B3DGpuPagePool.h"
#include "GpuBackend/Allocators/B3DGpuTransientHeapPool.h"
#include "Debug/B3DLog.h"
#import <Foundation/NSProcessInfo.h>

namespace b3d
{
	namespace render
	{
		namespace
		{
			/** Returns the memory type backing @p storageMode, or MetalMemoryType::Count if heaps cannot back it. */
			MetalMemoryType GetStorageModeMemoryType(MTLStorageMode storageMode)
			{
				switch (storageMode)
				{
				case MTLStorageModePrivate:
					return MetalMemoryType::Private;
				case MTLStorageModeShared:
					return MetalMemoryType::Shared;
				default:
					return MetalMemoryType::Count;
				}
			}

			/** Returns true if @p texture can be bound as a render pass attachment. */
			bool IsAttachment(id<MTLTexture> texture)
			{
				return ([texture usage] & MTLTextureUsageRenderTarget) != 0;
			}
		} // namespace

		MetalGpuMemoryManager::MetalGpuMemoryManager(MetalGpuDevice& device, IGpuCompletionTracker& frameCompletionTracker)
			: mDevice(device), mResidencySet(device.GetMetalDevice()), mHeapBackend(device, mResidencySet)
		{
			// This backend requires Apple Silicon, where GPU and CPU share physical memory.
			mDeviceMemoryCapacity = [[NSProcessInfo processInfo] physicalMemory];

			for (u32 memoryTypeIndex = 0; memoryTypeIndex < (u32)MetalMemoryType::Count; memoryTypeIndex++)
			{
				const MetalMemoryType memoryType = (MetalMemoryType)memoryTypeIndex;
				GpuMemoryAllocator::Configuration configuration;

				// Resources free their memory only once they retire, so it can be reclaimed immediately
				configuration.DeferralMode = GpuAllocatorFreeDeferralMode::ResourceLifecycle;

				// Shared memory mostly holds small staging and uniform data, so it starts with smaller heaps
				if (memoryType == MetalMemoryType::Shared)
				{
					configuration.InitialHeapSize = 16ull * 1024 * 1024;
					configuration.MaxHeapSize = 64ull * 1024 * 1024;
				}
				else
				{
					configuration.InitialHeapSize = 64ull * 1024 * 1024;
					configuration.MaxHeapSize = 256ull * 1024 * 1024;
				}

				configuration.GrowthFactor = 2;
				configuration.MaxEmptyHeapCount = 1;
				configuration.HeapCreateInfo.MemoryType = memoryType;

				mGpuMemoryAllocators[(u32)memoryType] = B3DMakeUnique<GpuMemoryAllocator>(&mHeapBackend, nullptr, configuration);
			}

			TGpuTransientHeapPool<MetalHeapBackend>::Configuration transientConfiguration;
			transientConfiguration.HeapCreateInformation.MemoryType = MetalMemoryType::Private;
			transientConfiguration.CompletionTracker = &frameCompletionTracker;
			mTransientHeapPool = AddTransientHeapPool(B3DMakeUnique<TGpuTransientHeapPool<MetalHeapBackend>>(&mHeapBackend, transientConfiguration));

			// Page pool heaps can be mapped to the pages of placement sparse resources with a sparse page size of kGpuPageSize
			if (device.GetCapabilities().HasCapability(RSC_VIRTUAL_BUFFERS))
			{
				TGpuPagePool<MetalHeapBackend>::Configuration pageConfiguration;
				pageConfiguration.HeapCreateInformation.MemoryType = MetalMemoryType::Private;
				pageConfiguration.HeapCreateInformation.Flags = MetalHeapFlag::SparsePages;
				pageConfiguration.CompletionTracker = &frameCompletionTracker;
				pageConfiguration.MaxEmptyHeapCount = 1;
				mPagePool = AddPagePool(B3DMakeUnique<TGpuPagePool<MetalHeapBackend>>(&mHeapBackend, pageConfiguration));
			}
		}

		MetalGpuMemoryManager::~MetalGpuMemoryManager()
		{
			// Transient resources are destroyed with the GpuWorkContexts that cache them, before the device
			DestroyPools();

			// Allocators and scratch page pools own the native heaps, so destroy them before their heap backend, a member that outlives
			// them
			for (TUnique<GpuMemoryAllocator>& allocator : mGpuMemoryAllocators)
			{
				if (allocator != nullptr)
				{
					allocator->ReclaimUnused(true);
					allocator.reset();
				}
			}

			for (TUnique<LinearPagePool>& pagePool : mLinearPagePools)
				pagePool.reset();
		}

		MetalMemoryType MetalGpuMemoryManager::GetBufferMemoryType(const GpuBufferInformation& information)
		{
			return MetalUtility::GetBufferStorageMode(information) == MTLStorageModeShared
				? MetalMemoryType::Shared
				: MetalMemoryType::Private;
		}

		GpuMemoryRequirements MetalGpuMemoryManager::GetMemoryRequirements(const TextureCreateInformation& createInformation) const
		{
			id<MTLDevice> device = mDevice.GetMetalDevice();
			MTLTextureDescriptor* descriptor = MetalTexture::CreateDescriptor(device, TextureProperties(createInformation));
			if (descriptor == nil)
			{
				GpuMemoryRequirements output;
				output.MemoryType = GpuMemoryType::Unsupported();
				return output;
			}

			if (createInformation.Usage.IsSet(TextureUsageFlag::Virtual))
			{
				GpuMemoryRequirements output;
				output.MemoryType = ToGpuMemoryType(MetalMemoryType::Private);
				return output;
			}

			GpuMemoryRequirements output;

			const MetalMemoryType memoryType = GetStorageModeMemoryType(descriptor.storageMode);
			if (device == nil || memoryType >= MetalMemoryType::Count)
			{
				output.MemoryType = GpuMemoryType::Unsupported();
				return output;
			}

			const MTLSizeAndAlign sizeAndAlign = [device heapTextureSizeAndAlignWithDescriptor:descriptor];
			output.MemoryType = ToGpuMemoryType(memoryType);
			output.Size = sizeAndAlign.size;
			output.Alignment = sizeAndAlign.align;

			return output;
		}

		GpuMemoryRequirements MetalGpuMemoryManager::GetMemoryRequirements(const GpuBufferCreateInformation& createInformation) const
		{
			// Metal disallows zero-length buffers; clamp to a small minimum
			u64 size = b3d::GpuBuffer::CalculateTotalBufferSize(createInformation, mDevice);
			if (size == 0)
				size = 64;

			const MetalMemoryType memoryType = GetBufferMemoryType(createInformation);

			GpuMemoryRequirements output;
			output.MemoryType = ToGpuMemoryType(memoryType);

			id<MTLDevice> device = mDevice.GetMetalDevice();
			if (device == nil)
			{
				output.MemoryType = GpuMemoryType::Unsupported();
				return output;
			}

			const MTLResourceOptions options = MetalUtility::GetResourceOptions(GetMemoryTypeStorageMode(memoryType));
			const MTLSizeAndAlign sizeAndAlign = [device heapBufferSizeAndAlignWithLength:size options:options];
			output.Size = sizeAndAlign.size;
			output.Alignment = sizeAndAlign.align;

			return output;
		}

		TOptional<u64> MetalGpuMemoryManager::GetDeviceMemoryUsage() const
		{
			return [mDevice.GetMetalDevice() currentAllocatedSize];
		}

		IGpuAllocator& MetalGpuMemoryManager::GetPersistentAllocator(GpuMemoryType memoryType)
		{
			return GetGpuMemoryAllocator(ToMetalMemoryType(memoryType));
		}

		void MetalGpuMemoryManager::GetPersistentAllocators(TArray<IGpuAllocator*>& outAllocators)
		{
			for (u32 memoryTypeIndex = 0; memoryTypeIndex < (u32)MetalMemoryType::Count; memoryTypeIndex++)
				outAllocators.Add(&GetGpuMemoryAllocator((MetalMemoryType)memoryTypeIndex));
		}

		IGpuAllocator& MetalGpuMemoryManager::GetGpuMemoryAllocator(MetalMemoryType memoryType)
		{
			B3D_ASSERT(memoryType < MetalMemoryType::Count);
			B3D_ASSERT(mGpuMemoryAllocators[(u32)memoryType] != nullptr);

			return *mGpuMemoryAllocators[(u32)memoryType];
		}

		MetalGpuMemoryManager::LinearPagePool& MetalGpuMemoryManager::GetOrCreateLinearPagePool(MetalMemoryType memoryType)
		{
			B3D_ASSERT(memoryType < MetalMemoryType::Count);

			Lock lock(mLinearPagePoolMutex);
			TUnique<LinearPagePool>& pagePool = mLinearPagePools[(u32)memoryType];
			if (pagePool != nullptr)
				return *pagePool;

			LinearPagePool::Configuration configuration;
			configuration.PageSize = 8ull * 1024 * 1024;
			configuration.MaxRetainedPages = 4;
			configuration.HeapCreateInfo.MemoryType = memoryType;

			pagePool = B3DMakeUnique<LinearPagePool>(&mHeapBackend, configuration);
			return *pagePool;
		}

		TUnique<IGpuAllocator> MetalGpuMemoryManager::CreateScratchAllocator(GpuMemoryType memoryType, IGpuCompletionTracker& completionTracker, GpuScratchAllocatorFlags flags)
		{
			const MetalMemoryType metalMemoryType = ToMetalMemoryType(memoryType);
			if (metalMemoryType >= MetalMemoryType::Count)
				return nullptr;

			LinearPagePool& pagePool = GetOrCreateLinearPagePool(metalMemoryType);

			ScratchAllocator::Configuration configuration;
			configuration.PageSize = pagePool.GetPageSize();
			configuration.HeapCreateInfo.MemoryType = metalMemoryType;

			if (flags.IsSet(GpuScratchAllocatorFlag::ThreadSafe))
				return B3DMakeUnique<ThreadSafeScratchAllocator>(&mHeapBackend, &completionTracker, configuration, &pagePool);

			return B3DMakeUnique<ScratchAllocator>(&mHeapBackend, &completionTracker, configuration, &pagePool);
		}

		IGpuTransientHeapPool* MetalGpuMemoryManager::GetTransientHeapPool(GpuMemoryType memoryType)
		{
			return ToMetalMemoryType(memoryType) == MetalMemoryType::Private ? mTransientHeapPool : nullptr;
		}

		IGpuPagePool* MetalGpuMemoryManager::GetPagePool(GpuMemoryType memoryType)
		{
			return ToMetalMemoryType(memoryType) == MetalMemoryType::Private ? mPagePool : nullptr;
		}

		id<MTLBuffer> MetalGpuMemoryManager::CreateBuffer(u64 length, MetalMemoryType memoryType, const GpuAllocation& requestedAllocation, GpuAllocation& outAllocation)
		{
			outAllocation.Reset();

			if (length == 0 || memoryType >= MetalMemoryType::Count)
				return nil;

			id<MTLDevice> device = mDevice.GetMetalDevice();
			if (device == nil)
				return nil;

			const MTLResourceOptions options = MetalUtility::GetResourceOptions(GetMemoryTypeStorageMode(memoryType));

			if (requestedAllocation.HasMemory())
			{
				MetalGpuHeap& heap = ToMetalGpuHeap(requestedAllocation.Heap);
				B3D_ASSERT(heap.MemoryType == memoryType && "Allocation's memory type cannot back the buffer.");

				id<MTLBuffer> buffer = [heap.Heap newBufferWithLength:length options:options offset:requestedAllocation.Offset];
				if (buffer != nil)
					outAllocation = requestedAllocation;

				return buffer;
			}

			IGpuAllocator& allocator = *requestedAllocation.Allocator;
			const MTLSizeAndAlign sizeAndAlign = [device heapBufferSizeAndAlignWithLength:length options:options];

			GpuAllocation allocation;
			if (allocator.TryAllocate(sizeAndAlign.size, (u32)sizeAndAlign.align, allocation))
			{
				MetalGpuHeap& heap = ToMetalGpuHeap(allocation.Heap);
				if (heap.MemoryType == memoryType)
				{
					id<MTLBuffer> buffer = [heap.Heap newBufferWithLength:length options:options offset:allocation.Offset];
					if (buffer != nil)
					{
						outAllocation = allocation;
						return buffer;
					}
				}
				else
				{
					B3D_LOG(Error, LogRenderBackend, "Metal buffer allocator returned memory type {0}, expected {1}.", (u32)heap.MemoryType, (u32)memoryType);
				}

				allocator.FreeAndReclaim(allocation);
			}

			if (&allocator != mGpuMemoryAllocators[(u32)memoryType].get())
				return nil;

			id<MTLBuffer> buffer = [device newBufferWithLength:length options:options];
			mResidencySet.Add(buffer);

			return buffer;
		}

		id<MTLTexture> MetalGpuMemoryManager::CreateTexture(MTLTextureDescriptor* descriptor, const GpuAllocation& requestedAllocation, GpuAllocation& outAllocation)
		{
			outAllocation.Reset();

			if (descriptor == nil)
				return nil;

			id<MTLDevice> device = mDevice.GetMetalDevice();
			if (device == nil)
				return nil;

			const MetalMemoryType memoryType = GetStorageModeMemoryType(descriptor.storageMode);

			if (requestedAllocation.HasMemory())
			{
				MetalGpuHeap& heap = ToMetalGpuHeap(requestedAllocation.Heap);
				B3D_ASSERT(heap.MemoryType == memoryType && "Allocation's memory type cannot back the texture.");

				id<MTLTexture> texture = [heap.Heap newTextureWithDescriptor:descriptor offset:requestedAllocation.Offset];
				if (texture != nil)
				{
					outAllocation = requestedAllocation;
					AddHeapAttachmentResidency(texture);
				}

				return texture;
			}

			if (memoryType >= MetalMemoryType::Count)
			{
				id<MTLTexture> texture = [device newTextureWithDescriptor:descriptor];
				mResidencySet.Add(texture);

				return texture;
			}

			IGpuAllocator& allocator = *requestedAllocation.Allocator;
			const MTLSizeAndAlign sizeAndAlign = [device heapTextureSizeAndAlignWithDescriptor:descriptor];

			GpuAllocation allocation;
			if (allocator.TryAllocate(sizeAndAlign.size, (u32)sizeAndAlign.align, allocation))
			{
				MetalGpuHeap& heap = ToMetalGpuHeap(allocation.Heap);
				id<MTLTexture> texture = [heap.Heap newTextureWithDescriptor:descriptor offset:allocation.Offset];
				if (texture != nil)
				{
					outAllocation = allocation;
					AddHeapAttachmentResidency(texture);
					return texture;
				}

				allocator.FreeAndReclaim(allocation);
			}

			if (&allocator != mGpuMemoryAllocators[(u32)memoryType].get())
				return nil;

			id<MTLTexture> texture = [device newTextureWithDescriptor:descriptor];
			mResidencySet.Add(texture);

			return texture;
		}

		id<MTLAccelerationStructure> MetalGpuMemoryManager::CreateAccelerationStructure(u64 size, GpuAllocation& outAllocation)
		{
			outAllocation.Reset();

			id<MTLDevice> device = mDevice.GetMetalDevice();
			if (device == nil || size == 0)
				return nil;

			IGpuAllocator& allocator = *mGpuMemoryAllocators[(u32)MetalMemoryType::Private];
			const MTLSizeAndAlign sizeAndAlign = [device heapAccelerationStructureSizeAndAlignWithSize:size];

			GpuAllocation allocation;
			if (allocator.TryAllocate(sizeAndAlign.size, (u32)sizeAndAlign.align, allocation))
			{
				MetalGpuHeap& heap = ToMetalGpuHeap(allocation.Heap);
				id<MTLAccelerationStructure> accelerationStructure = [heap.Heap newAccelerationStructureWithSize:size offset:allocation.Offset];
				if (accelerationStructure != nil)
				{
					outAllocation = allocation;
					return accelerationStructure;
				}

				allocator.FreeAndReclaim(allocation);
			}

			id<MTLAccelerationStructure> accelerationStructure = [device newAccelerationStructureWithSize:size];
			if (accelerationStructure != nil)
				mResidencySet.Add(accelerationStructure);

			return accelerationStructure;
		}

		void MetalGpuMemoryManager::FreeMemory(id<MTLResource> resource, GpuAllocation& allocation)
		{
			if (!allocation.HasMemory())
			{
				mResidencySet.Remove(resource);
				return;
			}

			if ([resource conformsToProtocol:@protocol(MTLTexture)] && IsAttachment((id<MTLTexture>)resource))
				mResidencySet.Remove(resource);

			if (allocation.IsOwned())
				allocation.Allocator->Free(allocation);
		}

		void MetalGpuMemoryManager::AddHeapAttachmentResidency(id<MTLTexture> texture)
		{
			// The heap's residency covers the texture, but the validation layer warns about attachments that are not resident
			// themselves
			if (IsAttachment(texture))
				mResidencySet.Add(texture);
		}
	} // namespace render
} // namespace b3d
