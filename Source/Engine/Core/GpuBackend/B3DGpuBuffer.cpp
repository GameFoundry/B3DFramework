//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "GpuBackend/B3DGpuBuffer.h"
#include "B3DApplication.h"
#include "B3DGpuCommandBuffer.h"
#include "B3DGpuDevice.h"
#include "B3DGpuDeviceCapabilities.h"
#include "CoreObject/B3DCoreObjectSync.h"
#include "FileSystem/B3DDataStream.h"
#include "Renderer/B3DRenderer.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "FrameGraph/B3DFrameGraph.h"
#include "GpuBackend/B3DGpuTransferQueue.h"
#include "GpuBackend/Allocators/B3DGpuResource.h"

using namespace b3d;

/** Returns the number of bytes of vertex or index data in the buffer, without the padding that follows it. */
static u32 CalculateVertexOrIndexDataSize(const GpuBufferInformation& information)
{
	if(information.Type == GpuBufferType::Vertex)
		return information.Vertex.Count * information.Vertex.ElementSize;

	return information.Index.Count * GpuBuffer::GetIndexSize(information.Index.Type);
}

static u32 CalculateUnalignedGpuBufferSize(const GpuBufferInformation& information)
{
	switch(information.Type)
	{
	case GpuBufferType::Vertex:
	case GpuBufferType::Index:
		// Shaders can read any vertex or index buffer through a raw view, in 32-bit words
		return Math::CeilToMultiple(CalculateVertexOrIndexDataSize(information), 4u);
	case GpuBufferType::Uniform: 
		return information.Uniform.Size;
	case GpuBufferType::SimpleStorage:
		return information.SimpleStorage.Count * GpuBuffer::GetFormatSize(information.SimpleStorage.Format);
	case GpuBufferType::StructuredStorage: 
		return information.StructuredStorage.Count * information.StructuredStorage.ElementSize;
	case GpuBufferType::StagingRead:
	case GpuBufferType::StagingWrite:
		return information.Staging.Size;
	}

	B3D_ENSURE(false);
	return 128;
}

// Explicit template instantiations.
namespace b3d
{
	template class B3D_EXPORT TGpuBufferSuballocation<false>;
	template class B3D_EXPORT TGpuBufferSuballocation<true>;
	template class B3D_EXPORT TGpuBufferMappedScope<false>;
	template class B3D_EXPORT TGpuBufferMappedScope<true>;
} // namespace b3d

GpuBuffer::GpuBuffer(const GpuBufferCreateInformation& createInformation)
	: mInformation(createInformation)
{
	const TShared<GpuDevice>& gpuDevice = GetApplication().GetPrimaryGpuDevice();
	mSuballocationSize = CalculateSuballocatedBufferSize(createInformation, gpuDevice);
	mTotalSize = CalculateTotalBufferSize(createInformation, gpuDevice);
}

void GpuBuffer::Initialize()
{
	mCache = (u8*)B3DAllocate(mTotalSize);
}

void GpuBuffer::Destroy()
{
	if(mCache != nullptr)
	{
		B3DFree(mCache);
	}
}

void GpuBuffer::Write(u32 offset, u32 length, const void* source)
{
	if(!B3D_ENSURE(mCache != nullptr))
		return;

	if(!B3D_ENSURE((offset + length) <= mTotalSize))
		return;

	memcpy(mCache + offset, source, length);
	MarkRenderProxyDataDirty();
}

u32 GpuBuffer::WriteTyped(u32 offset, const GpuDataParameterTypeInformation& typeInformation, const void* source)
{
	const u8* value = (const u8*)source;

	const u32 startOffset = offset;
	for(u32 row = 0; row < typeInformation.NumRows; ++row)
	{
		const u32 rowSize = typeInformation.NumColumns * typeInformation.BaseTypeSize;
		Write(offset, rowSize, value);

		offset += typeInformation.Alignment;
		value += rowSize;
	}

	return offset - startOffset;
}

void GpuBuffer::ZeroOut(u32 offset, u32 length)
{
	if(!B3D_ENSURE(mCache != nullptr))
		return;

	if(!B3D_ENSURE((offset + length) <= mTotalSize))
		return;

	memset(mCache + offset, 0, length);
	MarkRenderProxyDataDirty();
}

void GpuBuffer::Read(u32 offset, u32 length, void* destination)
{
	if(!B3D_ENSURE(mCache != nullptr))
		return;

	if(!B3D_ENSURE((offset + length) <= mTotalSize))
		return;

	memcpy(destination, mCache + offset, length);
}

TShared<render::RenderProxy> GpuBuffer::CreateRenderProxy() const
{
	const TShared<GpuDevice>& gpuDevice = GetApplication().GetPrimaryGpuDevice();
	if(!gpuDevice)
		return nullptr;

	const GpuBufferCreateInformation createInformation = mInformation;
	return gpuDevice->CreateGpuBuffer(createInformation, GpuObjectCreateFlag::DeferredInitialize | GpuObjectCreateFlag::RenderThreadDestroy);
}

namespace b3d
{
	B3D_SYNC_BLOCK_BEGIN(GpuBuffer, SyncPacket)
		B3D_SYNC_BLOCK_ENTRY_CUSTOM(u32, BufferSize)
		B3D_SYNC_BLOCK_ENTRY_CUSTOM(u8*, BufferData)
	B3D_SYNC_BLOCK_END
}

RenderProxySyncPacket* GpuBuffer::CreateRenderProxySyncPacket(FrameAllocator& allocator, u32 flags)
{
	SyncPacket* syncPacket = allocator.Construct<SyncPacket>(*this, allocator, flags);
	syncPacket->BufferSize = mTotalSize;
	syncPacket->BufferData = allocator.Allocate(mTotalSize);
	Read(0, mTotalSize, syncPacket->BufferData);

	return syncPacket;
}

TShared<GpuBuffer> GpuBuffer::Create(const GpuBufferCreateInformation& createInformation)
{
	TShared<GpuBuffer> buffer = B3DMakeSharedFromExisting<GpuBuffer>(new(B3DAllocate<GpuBuffer>()) GpuBuffer(createInformation));
	buffer->SetShared(buffer);
	buffer->Initialize();

	return buffer;
}

u32 GpuBuffer::GetFormatSize(GpuBufferFormat format)
{
	static bool lookupInitialized = false;

	static u32 lookup[BF_COUNT];
	if(!lookupInitialized)
	{
		lookup[BF_16X1F] = 2;
		lookup[BF_16X2F] = 4;
		lookup[BF_16X4F] = 8;
		lookup[BF_32X1F] = 4;
		lookup[BF_32X2F] = 8;
		lookup[BF_32X3F] = 12;
		lookup[BF_32X4F] = 16;
		lookup[BF_8X1] = 1;
		lookup[BF_8X2] = 2;
		lookup[BF_8X4] = 4;
		lookup[BF_16X1] = 2;
		lookup[BF_16X2] = 4;
		lookup[BF_16X4] = 8;
		lookup[BF_8X1S] = 1;
		lookup[BF_8X2S] = 2;
		lookup[BF_8X4S] = 4;
		lookup[BF_16X1S] = 2;
		lookup[BF_16X2S] = 4;
		lookup[BF_16X4S] = 8;
		lookup[BF_32X1S] = 4;
		lookup[BF_32X2S] = 8;
		lookup[BF_32X3S] = 12;
		lookup[BF_32X4S] = 16;
		lookup[BF_8X1U] = 1;
		lookup[BF_8X2U] = 2;
		lookup[BF_8X4U] = 4;
		lookup[BF_16X1U] = 2;
		lookup[BF_16X2U] = 4;
		lookup[BF_16X4U] = 8;
		lookup[BF_32X1U] = 4;
		lookup[BF_32X2U] = 8;
		lookup[BF_32X3U] = 12;
		lookup[BF_32X4U] = 16;
		lookup[BF_64X1F] = 8;
		lookup[BF_64X2F] = 16;
		lookup[BF_64X3F] = 24;
		lookup[BF_64X4F] = 32;
		lookup[BF_64X1S] = 8;
		lookup[BF_64X2S] = 16;
		lookup[BF_64X3S] = 24;
		lookup[BF_64X4S] = 32;
		lookup[BF_64X1U] = 8;
		lookup[BF_64X2U] = 16;
		lookup[BF_64X3U] = 24;
		lookup[BF_64X4U] = 32;

		lookupInitialized = true;
	}

	if(format >= BF_COUNT)
		return 0;

	return lookup[(u32)format];
}

u32 GpuBuffer::CalculateSuballocatedBufferSize(const GpuBufferInformation& information, const TShared<GpuDevice>& gpuDevice)
{
	const u32 unalignedBufferSize = CalculateUnalignedGpuBufferSize(information);

	if(information.SuballocationCount > 1 && gpuDevice)
		return CalculateSuballocatedBufferSize(information, *gpuDevice);
	
	return unalignedBufferSize;
}

u32 GpuBuffer::CalculateSuballocatedBufferSize(const GpuBufferInformation& information, const GpuDevice& gpuDevice)
{
	const u32 unalignedBufferSize = CalculateUnalignedGpuBufferSize(information);

	if(information.SuballocationCount > 1)
	{
		if(information.Type == GpuBufferType::Uniform)
			return Math::CeilToMultiple(unalignedBufferSize, gpuDevice.GetCapabilities().MinimumUniformBufferOffsetAlignment);
		else if(information.Type == GpuBufferType::StagingWrite || information.Type == GpuBufferType::StagingRead)
			return Math::CeilToMultiple(unalignedBufferSize, gpuDevice.GetCapabilities().OptimalBufferToBufferCopyOffsetAlignment); // Note: Not handling buffers used for image copies here, presumably we don't suballocate those
		else
			B3D_ENSURE(false);
	}
	
	return unalignedBufferSize;
}

u32 GpuBuffer::CalculateTotalBufferSize(const GpuBufferInformation& information, const TShared<GpuDevice>& gpuDevice)
{
	// Without a device, suballocations stay unaligned, matching CalculateSuballocatedBufferSize()
	if(gpuDevice == nullptr)
		return CalculateUnalignedGpuBufferSize(information) * Math::Max(1u, information.SuballocationCount);

	return CalculateTotalBufferSize(information, *gpuDevice);
}

u32 GpuBuffer::CalculateTotalBufferSize(const GpuBufferInformation& information, const GpuDevice& gpuDevice)
{
	const u32 stride = CalculateSuballocatedBufferSize(information, gpuDevice);
	return stride * Math::Max(1u, information.SuballocationCount);
}

namespace b3d::render
{
	GpuBuffer::GpuBuffer(GpuDevice& device, const GpuBufferCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags)
		: mInformation(createInformation), mDevice(device), mSuballocationSize(b3d::GpuBuffer::CalculateSuballocatedBufferSize(createInformation, device)), mTotalSize(createInformation.SuballocationCount * mSuballocationSize), mRequestedAllocation(allocation), mIsAliased(flags.IsSet(GpuObjectCreateFlag::Aliased))
	{ }

	GpuBuffer::~GpuBuffer()
	{ }

	void GpuBuffer::Initialize()
	{
		NotifyDescriptorsChanged(GpuDescriptorChangeFlag::NativeResource);

		// Before the bindless slots, since shaders may read the buffer through them as soon as they exist
		if(mInformation.Flags.IsSet(GpuBufferFlag::Virtual) && B3D_ENSURE(GetGpuResource() != nullptr))
		{
			GpuMemoryManager& memoryManager = mDevice.GetMemoryManager();
			const GpuMemoryRequirements memoryRequirements = memoryManager.GetMemoryRequirements(GpuBufferCreateInformation(mInformation));
			IGpuPagePool* pagePool = memoryManager.GetPagePool(memoryRequirements.MemoryType);
			if(B3D_ENSURE(pagePool != nullptr))
			{
				const u32 pageCount = GetGpuPageCount(mTotalSize);
				const GpuPageTableFlags pageTableFlags = mInformation.Flags.IsSet(GpuBufferFlag::Bindless) ? GpuPageTableFlag::Bindless : GpuPageTableFlag::None;
				mPageTable = B3DMakeUnique<GpuPageTable>(mDevice.GetPageMappingQueue(), *GetGpuResource(), pageCount, *pagePool, pageTableFlags);
			}
		}

		if(mInformation.Flags.IsSet(GpuBufferFlag::Bindless) && B3D_ENSURE(GetGpuResource() != nullptr))
		{
			// Vertex streams interleave formats and indices may be 16-bit, so shaders read both as raw words
			const bool isVertexOrIndex = mInformation.Type == GpuBufferType::Vertex || mInformation.Type == GpuBufferType::Index;
			const GpuBufferViewType defaultViewType = isVertexOrIndex ? GpuBufferViewType::Raw : GpuBufferViewType::Typed;

			mBindlessSlots.Register(mDevice, *GetGpuResource(), GpuBindlessResourceView(*this, defaultViewType, BF_UNKNOWN));
		}

		RenderProxy::Initialize();
	}

	void GpuBuffer::Destroy()
	{
		// The pin moves with the native resource when the buffer is relocated, so the current one is pinned
		if(IGpuResource* nativeResource = GetGpuResource())
			mBindlessSlots.Unregister(*nativeResource);

		// Before the native resource is destroyed, which may free its allocation
		SetCurrentAllocation(GpuAllocation());
		mPageTable = nullptr;

		RenderProxy::Destroy();
	}

	u32 GpuBuffer::GetOrCreateBindlessIndex(GpuBufferViewType viewType, GpuBufferFormat format)
	{
		const bool isSimpleStorage = mInformation.Type == GpuBufferType::SimpleStorage;
		const bool isVertexOrIndex = mInformation.Type == GpuBufferType::Vertex || mInformation.Type == GpuBufferType::Index;
		if(!B3D_ENSURE_LOG(viewType != GpuBufferViewType::Raw || mInformation.Type == GpuBufferType::StructuredStorage || isVertexOrIndex, "Raw bindless views are only supported for structured storage, vertex and index buffers. Buffer: '{0}'.", mName))
			return kGpuBindlessInvalidIndex;

		if(!B3D_ENSURE_LOG(viewType == GpuBufferViewType::Raw || !isVertexOrIndex, "Vertex and index buffers only have raw bindless views. Buffer: '{0}'.", mName))
			return kGpuBindlessInvalidIndex;

		if(!B3D_ENSURE_LOG(format == BF_UNKNOWN || (viewType == GpuBufferViewType::Typed && isSimpleStorage), "Only typed bindless views of simple storage buffers can have an element format. Buffer: '{0}'.", mName))
			return kGpuBindlessInvalidIndex;

		// The default view uses the buffer's own format
		const GpuBufferFormat viewFormat = isSimpleStorage && format == mInformation.SimpleStorage.Format ? BF_UNKNOWN : format;
		return mBindlessSlots.GetOrCreateIndex(GpuBindlessResourceView(*this, viewType, viewFormat));
	}

	void GpuBuffer::SetAllocation(const GpuAllocation& allocation, GpuObjectCreateFlags flags)
	{
		if(!B3D_ENSURE_LOG(!IsRelocationLocked(), "Cannot move buffer '{0}' while a relocation lock is held.", mName))
			return;

		if(!B3D_ENSURE_LOG(!mInformation.Flags.IsSet(GpuBufferFlag::Bindless), "Cannot move bindless buffer '{0}' to an allocation. Bindless buffers keep their contents when they move.", mName))
			return;

		if(!B3D_ENSURE_LOG(!mInformation.Flags.IsSet(GpuBufferFlag::Virtual), "Cannot move virtual buffer '{0}' to an allocation. Its memory is mapped by page.", mName))
			return;

		if(!B3D_ENSURE_LOG(allocation.HasMemory() || allocation.IsPending(), "Cannot move buffer '{0}' to an empty allocation.", mName))
			return;

		if(!B3D_ENSURE_LOG(!flags.IsSet(GpuObjectCreateFlag::Aliased) || allocation.HasMemory(), "Only a buffer moved to a fixed memory location can be aliased. Buffer: '{0}'.", mName))
			return;

		// Transient buffers, the only ones placed this way while initialized, are written through command buffers
		B3D_ASSERT((GetGpuResource() == nullptr || !GetGpuResource()->HasQueuedTransfers()) && "Cannot move a buffer with transfers queued on GpuTransferQueue.");

		mRequestedAllocation = allocation;
		mIsAliased = flags.IsSet(GpuObjectCreateFlag::Aliased);
		if(IsInitialized())
		{
			RecreateInternalBuffer();
			NotifyDescriptorsChanged(GpuDescriptorChangeFlag::NativeResource);
		}
	}

	bool GpuBuffer::WillMapWait(GpuMapOptions options) const
	{
		// Staging buffers are always mapped, whatever memory they request
		const bool isStaging = mInformation.Type == GpuBufferType::StagingRead || mInformation.Type == GpuBufferType::StagingWrite;
		if(!IsMappable() || mInformation.Memory != GpuBufferMemory::Device || isStaging)
			return false;

		if(options.IsSet(GpuMapOption::Write) && IsBeingDefragmented())
			return true;

		// Transfers are dequeued only once their command buffer counts as a use, so check them in this order
		const IGpuResource* const gpuResource = GetGpuResource();
		return gpuResource != nullptr && (gpuResource->HasQueuedTransfers() || !gpuResource->GetUseInfo(GpuAccessFlag::Write).IsEmpty());
	}

	void GpuBuffer::WaitUntilMappable(GpuMapOptions options)
	{
		B3D_ASSERT(IsRelocationLocked());

		if(options.IsSet(GpuMapOption::Write) && IsBeingDefragmented())
		{
			// Keep the fence alive without holding the relocation mutex while the GPU reads the buffer.
			GpuTimelineFenceAndValue completion;
			{
				Lock lock = GetDevice().AcquireRelocationMutex();
				if(const GpuTimelineFenceAndValue* pending = mDefragmentation.load())
					completion = *pending;
			}

			if(completion.Fence != nullptr)
			{
				completion.Fence->Wait(completion.Value);

#if B3D_BUILD_TYPE_DEVELOPMENT
				// Retire the completed read before ValidateMap() checks for conflicting GPU uses.
				GpuDevice& device = GetDevice();
				device.GetQueue(device.GetMemoryDefragmenter().GetCopyQueueType(), 0)->WaitUntilFence(completion.Fence, completion.Value);
#endif

				// Keep uploads on the staging path until the read finishes. The relocation lock prevents another move from starting.
				Lock lock = GetDevice().AcquireRelocationMutex();
				NotifyDefragmentationFinished();
			}
		}

		// The memory of a buffer that moved at frame end holds no contents until the queued copy runs
		if(WillMapWait(options))
			GetDevice().GetTransferQueue().WaitUntilHostReadable(std::static_pointer_cast<GpuBuffer>(GetShared()));
	}

	void GpuBuffer::Relocate(GpuBuffer& target)
	{
		B3D_ASSERT(!HasFixedLocation() && target.HasFixedLocation());

		IGpuResource* const previousNativeResource = GetGpuResource();
		const GpuAllocation allocation = target.mCurrentAllocation;
		const GpuAllocation targetAllocation = mCurrentAllocation;

		// The registration of the old allocation goes before the target can free it
		SetCurrentAllocation(GpuAllocation());
		SwapInternalBuffer(target);
		SetCurrentAllocation(allocation);
		target.SetCurrentAllocation(targetAllocation);

		NotifyDescriptorsChanged(GpuDescriptorChangeFlag::NativeResource, previousNativeResource);
		target.NotifyDescriptorsChanged(GpuDescriptorChangeFlag::NativeResource);
	}

	void GpuBuffer::NotifyDescriptorsChanged(GpuDescriptorChangeFlags flags, IGpuResource* previousNativeResource)
	{
		mChangeStamp++;

		// A copy still in flight reads the old allocation. Writes to its replacement need not wait for it. Defragmenter checks the change stamp so it knows to ignore the operation.
		if(flags.IsSet(GpuDescriptorChangeFlag::NativeResource))
			NotifyDefragmentationFinished();

		if(flags.IsSet(GpuDescriptorChangeFlag::ViewProperties))
			mBindlessSlots.Refresh();

		IGpuResource* const nativeResource = GetGpuResource();
		if(flags.IsSet(GpuDescriptorChangeFlag::NativeResource) && previousNativeResource != nullptr && nativeResource != nullptr)
			mBindlessSlots.Retarget(*previousNativeResource, *nativeResource);
	}

	void GpuBuffer::SetCurrentAllocation(const GpuAllocation& allocation)
	{
		if(mIsAllocationOwner)
			mCurrentAllocation.Allocator->SetAllocationOwner(mCurrentAllocation, GpuAllocationOwner());

		mCurrentAllocation = allocation;
		mIsAllocationOwner = !HasFixedLocation() && allocation.IsOwned() && allocation.Allocator->SupportsDefragmentation();

		if(mIsAllocationOwner)
			allocation.Allocator->SetAllocationOwner(allocation, GpuAllocationOwner(*this));
	}

#if B3D_BUILD_TYPE_DEVELOPMENT
	void GpuBuffer::ValidateMap(u32 offset, u32 size, GpuMapOptions options)
	{
		const IGpuResource* const gpuResource = GetGpuResource();
		if(gpuResource != nullptr && gpuResource->HasQueuedPageMappingAdds())
		{
			B3D_LOG(Error, LogRenderBackend, "Mapping the virtual buffer '{0}' while mappings of its pages are queued. Pages committed since may have no memory yet, and accessing them may crash. Use GpuBufferUtility::Write() or Read(), or commit with GpuPageMappingQueue::TryCommitImmediately().", mName);
		}

		if(options.IsSet(GpuMapOption::Write))
		{
			// We currently don't track exact bound ranges for buffers that aren't suballocated, so we cannot warn in that case
			const bool isEntireBuffer = offset == 0 && size == mTotalSize;
			const bool ignoreWarning = mInformation.SuballocationCount <= 1 && !isEntireBuffer;

			if(!ignoreWarning)
			{
				if(IsRangeInUse(offset, size))
					B3D_LOG(Warning, LogRenderBackend, "Writing to a buffer that is currently used on the GPU. This will result in undefined behaviour. Buffer: {0}", mName);
				else if(!options.IsSet(GpuMapOption::NoOverwrite) && IsRangeBound(offset, size))
					B3D_LOG(Warning, LogRenderBackend, "Writing to a buffer that is currently bound on a command buffer. Previous usages of the buffer will be affected. Buffer: {0}", mName);
				else if(!options.IsSet(GpuMapOption::NoOverwrite) && isEntireBuffer && gpuResource != nullptr && gpuResource->HasQueuedTransfers()) // Their ranges aren't tracked, even with suballocations
					B3D_LOG(Warning, LogRenderBackend, "Writing to a buffer that has queued transfers. Queued uploads will overwrite the write, and queued reads will see it. Buffer: {0}", mName);
			}
		}
		else
		{
			// TODO - When reading buffers writable by the GPU we should also check if they are currently used by the GPU. But it's not a common case to have a CPU visible buffers writable by the GPU, so skipping that for now.
		}
	}

	bool GpuBuffer::ValidateCommitted(u32 offset, u32 length) const
	{
		if(mPageTable == nullptr || length == 0)
			return true;

		const u32 firstPageIndex = offset / kGpuPageSize;
		const u32 endPageIndex = GetGpuPageCount((u64)offset + length);
		return B3D_ENSURE_LOG(mPageTable->IsCommitted(GpuPageRange(firstPageIndex, endPageIndex - firstPageIndex)), "Cannot access {0} bytes at offset {1} of the virtual buffer '{2}', since some of its pages have no memory. Commit them first.", length, offset, GetName());
	}
#endif

	void GpuBuffer::Write(u32 offset, u32 length, const void* source)
	{
		if(!B3D_ENSURE((offset + length) <= mTotalSize))
			return;

		GpuBufferMappedScope mapping = Map(offset, length, GpuMapOption::Write);
		if(!B3D_ENSURE_LOG(mapping.IsValid(), "Buffer '{0}' isn't mapped. Write it with GpuBufferUtility::Write().", mName))
			return;

		memcpy(mapping.GetMappedMemory(), source, length);
	}

	u32 GpuBuffer::WriteTyped(u32 offset, const GpuDataParameterTypeInformation& typeInformation, const void* source)
	{
		const u32 length = typeInformation.NumRows * typeInformation.Alignment;
		GpuBufferMappedScope mapping = Map(offset, length, GpuMapOption::Write);
		if(!B3D_ENSURE_LOG(mapping.IsValid(), "Buffer '{0}' isn't mapped. Write it with GpuBufferUtility::Write().", mName))
			return 0;

		void* destination = mapping.GetMappedMemory();

		const u8* value = (const u8*)source;
		for(u32 row = 0; row < typeInformation.NumRows; ++row)
		{
			const u32 rowSize = typeInformation.NumColumns * typeInformation.BaseTypeSize;
			memcpy(destination, value, rowSize);

			offset += typeInformation.Alignment;
			value += rowSize;
		}

		return length;
	}

	void GpuBuffer::ZeroOut(u32 offset, u32 length)
	{
		if(!B3D_ENSURE((offset + length) <= mTotalSize))
			return;

		GpuBufferMappedScope mapping = Map(offset, length, GpuMapOption::Write);
		if(!B3D_ENSURE_LOG(mapping.IsValid(), "Buffer '{0}' isn't mapped. Write it with GpuBufferUtility::Write().", mName))
			return;

		memset(mapping.GetMappedMemory(), 0, length);
	}

	void GpuBuffer::Read(u32 offset, u32 length, void* destination)
	{
		if(!B3D_ENSURE((offset + length) <= mTotalSize))
			return;

		GpuBufferMappedScope mapping = Map(offset, length, GpuMapOption::Read);
		if(!B3D_ENSURE_LOG(mapping.IsValid(), "Buffer '{0}' isn't mapped. Read it with GpuBufferUtility::Read().", mName))
			return;

		memcpy(destination, mapping.GetMappedMemory(), length);
	}

	void GpuBuffer::SyncFromCoreObject(const CoreSyncData& data, FrameAllocator& allocator)
	{
		auto* const syncPacket = data.GetSyncPacket<b3d::GpuBuffer::SyncPacket>();
		if(!syncPacket)
			return;

		if(syncPacket->BufferData == nullptr)
			return;

		if(B3D_ENSURE(mTotalSize == syncPacket->BufferSize))
		{
			// TODO - This should write to CPU cached buffer directly via map/unmap. But we need a ring buffer to handle usage over multiple frames
			GpuBufferUtility::Write(std::static_pointer_cast<GpuBuffer>(GetShared()), 0, syncPacket->BufferSize, syncPacket->BufferData);
		}

		allocator.Free(syncPacket->BufferData);
	}

	void GpuBufferUtility::Write(const TShared<GpuBuffer>& buffer, u32 offset, u32 length, const void* source, GpuBufferWriteFlags flags, const TShared<GpuCommandBuffer>& commandBuffer)
	{
		B3D_ASSERT(buffer != nullptr);

		if((offset + length) > buffer->GetTotalSize())
			return;

		if(length == 0)
			return;

#if B3D_BUILD_TYPE_DEVELOPMENT
		if(!buffer->ValidateCommitted(offset, length))
			return;
#endif

		const GpuBufferInformation& gpuBufferInformation = buffer->GetInformation();
		const bool supportsGPUWrites = gpuBufferInformation.Flags.IsSet(GpuBufferFlag::GpuWrite);

		GpuMapOptions mapOptions = GpuMapOption::Write;
		if(flags.IsSet(GpuBufferWriteFlag::NoOverwrite))
			mapOptions |= GpuMapOption::NoOverwrite;

		GpuTransferQueue& transferQueue = buffer->GetDevice().GetTransferQueue();

		// A write of all the data replaces the contents. Vertex and index buffers end in padding that holds no data.
		const bool isVertexOrIndex = gpuBufferInformation.Type == GpuBufferType::Vertex || gpuBufferInformation.Type == GpuBufferType::Index;
		const u32 dataSize = isVertexOrIndex ? CalculateVertexOrIndexDataSize(gpuBufferInformation) : buffer->GetTotalSize();
		const bool writesAllData = offset == 0 && length >= dataSize;

		const bool canDiscardBuffer = (flags.IsSet(GpuBufferWriteFlag::Discard) || writesAllData) && !buffer->HasFixedLocation()
			&& !gpuBufferInformation.Flags.IsSet(GpuBufferFlag::Bindless);

		// Uploads queued earlier would overwrite a direct write once they run. Read before the counts: the transfer queue clears it only once the
		// command buffer it recorded the transfers into counts as used, so with no queued transfers the counts never show that command buffer as
		// recorded but not submitted.
		const IGpuResource* const gpuResource = buffer->GetGpuResource();
		const bool hasQueuedTransfers = gpuResource != nullptr && gpuResource->HasQueuedTransfers();

		// Pages committed since mappings of a virtual buffer were queued may have no memory yet
		const bool hasQueuedPageMappingAdds = gpuResource != nullptr && gpuResource->HasQueuedPageMappingAdds();

		// Check is the GPU currently reading or writing from the buffer
		const u32 useCount = buffer->GetUseCount();
		const u32 boundCount = buffer->GetBoundCount();

		// We don't track bindless heap reads, so we must assume if the resource was written at least once, it is being used by the GPU.
		// This is a conservative assumption, but it is safe. Most bindless resources are expected to be written just once.
		const bool mayHaveUntrackedReads = gpuBufferInformation.Flags.IsSet(GpuBufferFlag::Bindless) && gpuResource != nullptr && gpuResource->HasBeenWritten();

		// Memory other than GpuBufferMemory::Device can't be the destination of a GPU copy on every backend, so it's still written directly.
		const bool requiresStagingForUntrackedReads = mayHaveUntrackedReads && gpuBufferInformation.Memory == GpuBufferMemory::Device;

		// A relocation reads the entire buffer, including regions the caller can otherwise write with NoOverwrite.
		// Stage the write so the GPU orders it after that read without making the caller wait.
		if(buffer->IsMappable() && !buffer->IsBeingDefragmented() && !hasQueuedTransfers && !hasQueuedPageMappingAdds)
		{
			const bool isBound = boundCount > 0;

			// Recreate the internal buffer if it is bound to a command buffer, to avoid overwriting the old data. But only if the user
			// allows discard via a flag. In case the user provided an explicit command buffer, perfer a staging buffer over discard
			// (it still costs us creation of a new buffer, and the original buffer bindings remain valid). Finally, if no-overwrite is
			// specified, we never recreate the buffer as the user guarantees he won't touch the previously bound region.
			const bool recreateInternalBuffer = isBound && commandBuffer == nullptr && canDiscardBuffer && !flags.IsSet(GpuBufferWriteFlag::NoOverwrite);

			// Even if the buffer is directly mappable we might wish to avoid mapping it directly in these situations:
			const bool shouldMapDirectly =
				recreateInternalBuffer // A freshly recreated backing resource is unreferenced by the GPU, so mapping it is always safe (and required on backends where mappable memory cannot be a GPU copy destination - D3D12 upload heaps)
				|| (!isBound && !supportsGPUWrites && !requiresStagingForUntrackedReads) // Buffer isn't bound, has no pending GPU writes, and no reads through the bindless heap to wait for
				|| (flags.IsSet(GpuBufferWriteFlag::NoOverwrite) && !buffer->WillMapWait(mapOptions)); // If no-overwrite flag is set, user guarantees he won't touch the memory the GPU is using. But the copy of a relocation writes the entire buffer.

			if(shouldMapDirectly && (!recreateInternalBuffer || transferQueue.TryRecreateNativeResource(*buffer)))
			{
#if B3D_BUILD_TYPE_DEVELOPMENT
				if(mayHaveUntrackedReads && !flags.IsSet(GpuBufferWriteFlag::NoOverwrite))
					B3D_LOG(Warning, LogRenderBackend, "Overwriting the bindless buffer '{0}' in mapped memory. Shaders may be reading it while it's written, as the write doesn't wait for the GPU. Write a mapped bindless buffer only once, create a new one to replace its contents, or use NoOverwrite if no GPU work reads the written memory.", buffer->GetName());
#endif

				GpuBufferMappedScope mapping = buffer->Map(offset, length, mapOptions);
				memcpy(mapping.GetMappedMemory(), source, length);

				return;
			}
		}

		// Note: Not supporting staging memory. Not sure if there's a benefit.

		// A command buffer recorded but not submitted yet that uses the buffer pulls in the queued upload when it is submitted, so it would
		// see this write instead of the contents it was recorded after. Recreating the internal buffer leaves the old one to that command
		// buffer. With uploads already queued that command buffer also expects those, so the buffer isn't recreated. QueueUpload() warns
		// about writes that the command buffer would see. With an explicit command buffer, the caller orders the copy.
		const bool isBoundWithoutUse = boundCount > useCount;
		if(isBoundWithoutUse && commandBuffer == nullptr && !hasQueuedTransfers && canDiscardBuffer && transferQueue.TryRecreateNativeResource(*buffer))
		{
			// The recreated backing resource is fresh - nothing on the GPU references it - so CPU-mappable
			// buffers can be written directly. This is both cheaper than a staging round-trip and required on
			// backends where CPU-visible memory is not a valid GPU copy destination (D3D12 upload heaps).
			if(buffer->IsMappable())
			{
				GpuBufferMappedScope mapping = buffer->Map(offset, length, mapOptions);
				memcpy(mapping.GetMappedMemory(), source, length);

				return;
			}
		}

		GpuStagingBuffer stagingBuffer = transferQueue.CreateStagingWriteBuffer(length);
		if(!B3D_ENSURE(stagingBuffer.GetBuffer() != nullptr))
			return;

		// Copy the source into the staging buffer
		{
			GpuBufferMappedScope mapping = stagingBuffer.GetBuffer()->Map(0, length, GpuMapOption::Write);
			memcpy(mapping.GetMappedMemory(), source, length);
		}

		// The submission of the copy waits for the earlier uses of the buffer on other queues, as it tracks the buffer as written
		if(commandBuffer == nullptr)
		{
			transferQueue.QueueUpload(std::move(stagingBuffer), buffer, offset, length, flags);
			return;
		}

		transferQueue.RecordUpload(std::move(stagingBuffer), buffer, offset, length, *commandBuffer);
	}

	void GpuBufferUtility::Read(const TShared<GpuBuffer>& buffer, u32 offset, u32 length, void* destination)
	{
		B3D_ASSERT(buffer != nullptr);

		if((offset + length) > buffer->GetTotalSize())
			return;

		if(length == 0)
			return;

		const GpuBufferInformation& gpuBufferInformation = buffer->GetInformation();
		const bool supportsGPUWrites = gpuBufferInformation.Flags.IsSet(GpuBufferFlag::GpuWrite);

		GpuTransferQueue& transferQueue = buffer->GetDevice().GetTransferQueue();

		// The transfer queue runs the uploads queued to the buffer before the read
		const IGpuResource* const gpuResource = buffer->GetGpuResource();
		const bool hasQueuedTransfers = gpuResource != nullptr && gpuResource->HasQueuedTransfers();

		// Check is the GPU currently writing to the buffer
		const GpuQueueMask writeUseMask = buffer->GetUseMask(GpuAccessFlag::Write);

		// If memory is host visible try mapping it directly, unless it's uncached memory, which is slow to read from. Uncached reads of a
		// discrete GPU's memory (Resizable BAR) cross PCI Express, so those read through a staging buffer the CPU caches instead.
		const GpuDeviceCapabilities& capabilities = buffer->GetDevice().GetCapabilities();
		const bool isCached = gpuBufferInformation.Type == GpuBufferType::StagingRead || gpuBufferInformation.Memory == GpuBufferMemory::MappedCached;
		// Pages committed since mappings of a virtual buffer were queued may have no memory yet
		const bool hasQueuedPageMappingAdds = gpuResource != nullptr && gpuResource->HasQueuedPageMappingAdds();
		const bool readsThroughStaging = (!isCached && capabilities.HasCapability(RSC_RESIZABLE_BAR)) || hasQueuedPageMappingAdds;

		if(!readsThroughStaging && buffer->IsMappable())
		{
			// Note: Even if GPU isn't currently using the buffer, but the buffer supports GPU writes, we consider it as
			// being used because the write could have completed yet still not visible, so we need to wait for any
			// GPU operations to complete.
			const bool isUsedOnGPU = !writeUseMask.IsEmpty() || supportsGPUWrites || hasQueuedTransfers;

			// If used on the GPU, wait until all write operations complete and are visible to the CPU before mapping it
			if(isUsedOnGPU)
				transferQueue.WaitUntilHostReadable(buffer);

			GpuBufferMappedScope mapping = buffer->Map(offset, length, GpuMapOption::Read);
			memcpy(destination, mapping.GetMappedMemory(), length);

			return;
		}

		// Not directly mappable, will need a staging buffer to copy into
		const GpuStagingBuffer stagingBuffer = transferQueue.CreateStagingReadBuffer(length);
		if(!B3D_ENSURE(stagingBuffer.GetBuffer() != nullptr))
			return;

		transferQueue.CopyToStagingAndWait(buffer, offset, length, stagingBuffer);

		GpuBufferMappedScope mapping = stagingBuffer.GetBuffer()->Map(0, length, GpuMapOption::Read);
		memcpy(destination, mapping.GetMappedMemory(), length);
	}

	namespace
	{
		/**
		 * Completes @p operation with the first @p length bytes of @p stagingBuffer once @p commandBuffer completes, or with null if the
		 * command buffer is destroyed without being submitted. Releases the staging buffer after either.
		 */
		void CompleteReadOnCompletion(GpuCommandBuffer& commandBuffer, const TShared<GpuStagingBuffer>& stagingBuffer, u32 length, TAsyncOp<TShared<MemoryDataStream>> operation)
		{
			auto fnOnCommandBufferCompleted = [stagingBuffer, length, operation]() mutable
			{
				{
					GpuBufferMappedScope mapping = stagingBuffer->GetBuffer()->Map(0, length, GpuMapOption::Read);
					const TShared<MemoryDataStream> dataStream = B3DMakeShared<MemoryDataStream>(length);
					memcpy(dataStream->Data(), mapping.GetMappedMemory(), length);

					operation.CompleteOperation(dataStream);
				}

				*stagingBuffer = GpuStagingBuffer();
			};

			auto fnOnCommandBufferDestroyed = [stagingBuffer, operation](bool isSubmitted) mutable
			{
				// In this case the completion callback will trigger.
				if(isSubmitted)
					return;

				operation.CompleteOperation(nullptr);
				*stagingBuffer = GpuStagingBuffer();
			};

			commandBuffer.OnDidComplete.Connect(fnOnCommandBufferCompleted);
			commandBuffer.OnDestroyed.Connect(fnOnCommandBufferDestroyed);
		}
	} // namespace

	TAsyncOp<TShared<MemoryDataStream>> GpuBufferUtility::ReadAsync(const TShared<GpuBuffer>& buffer, u32 offset, u32 length, GpuCommandBuffer& commandBuffer)
	{
		if(buffer == nullptr)
			return {};

		TAsyncOp<TShared<MemoryDataStream>> op;

		// TODO - Staging buffer might not be necessary if he texture is directly mappable
		const TShared<GpuStagingBuffer> stagingBuffer = B3DMakeShared<GpuStagingBuffer>(buffer->GetDevice().GetTransferQueue().CreateStagingReadBuffer(length));
		if(!B3D_ENSURE(stagingBuffer->GetBuffer() != nullptr))
		{
			op.CompleteOperation(nullptr);
			return op;
		}

		GpuBackendUtility::CopyToStagingBuffer(commandBuffer, buffer, offset, length, stagingBuffer->GetBuffer());
		CompleteReadOnCompletion(commandBuffer, stagingBuffer, length, op);

		return op;
	}

	TAsyncOp<TShared<MemoryDataStream>> GpuBufferUtility::ReadAsync(FrameGraph& graph, const TShared<GpuBuffer>& buffer, u32 offset, u32 length)
	{
		if(buffer == nullptr)
			return {};

		TAsyncOp<TShared<MemoryDataStream>> op;

		const TShared<GpuStagingBuffer> stagingBuffer = B3DMakeShared<GpuStagingBuffer>(buffer->GetDevice().GetTransferQueue().CreateStagingReadBuffer(length));
		if(!B3D_ENSURE(stagingBuffer->GetBuffer() != nullptr))
		{
			op.CompleteOperation(nullptr);
			return op;
		}

		graph.ImportBuffer(stagingBuffer->GetBuffer());

		FrameGraphCopyPass pass;
		pass.AddSource(buffer);
		pass.AddDestination(stagingBuffer->GetBuffer());

		graph.AddCopyPass("Readback", std::move(pass), [buffer, offset, length, stagingBuffer, op](FrameGraphPassContext& passContext)
		{
			GpuCommandBuffer& commandBuffer = passContext.GetCommandBuffer();
			commandBuffer.CopyBufferToBuffer(buffer, stagingBuffer->GetBuffer(), offset, 0, length);
			CompleteReadOnCompletion(commandBuffer, stagingBuffer, length, op);
		});

		return op;
	}
}
