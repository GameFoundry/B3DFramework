//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DGpuDevice.h"
#include "B3DGpuCommandBuffer.h"
#include "B3DGpuSubmitThread.h"
#include "Image/B3DTexture.h"
#include "GpuBackend/B3DGpuBackend.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/B3DGpuAccelerationStructure.h"
#include "GpuBackend/B3DGpuDeviceCapabilities.h"
#include "GpuBackend/B3DGpuPageMappingQueue.h"
#include "GpuBackend/B3DGpuVirtualMemory.h"
#include "GpuBackend/B3DGpuPipelineState.h"
#include "GpuBackend/B3DGpuProgram.h"
#include "GpuBackend/B3DGpuProgramParameterDescription.h"
#include "GpuBackend/B3DGpuShaderBindingTable.h"
#include "GpuBackend/B3DGpuTransferQueue.h"
#include "GpuBackend/B3DGpuVertexInputManager.h"
#include "GpuBackend/Allocators/B3DGpuResource.h"
#include "GpuBackend/Allocators/B3DGpuPagePool.h"
#include "GpuBackend/Allocators/B3DGpuTransientHeapPool.h"
#include "Material/B3DShaderCompiler.h"
#include "CoreObject/B3DRenderThread.h"

#include <atomic>

using namespace b3d;

GpuDevice::GpuDevice()
	: mVertexInputManager(B3DMakeUnique<render::GpuVertexInputManager>(*this)), mMemoryDefragmenter(*this)
{
	mPageMappingQueue = B3DMakeUnique<GpuPageMappingQueue>(*this, mFrameCompletionTracker);
}

GpuDevice::~GpuDevice()
{
	B3D_ASSERT(mTransientHeapPools.Empty() && "The backend must destroy its transient heap pools before its heap backends.");
	B3D_ASSERT(mPagePools.Empty() && "The backend must destroy its page pools before its heap backends.");
	B3D_ASSERT(mVertexInputManager == nullptr && "The backend must destroy its vertex input manager before its resource manager.");
	B3D_ASSERT(mBindlessHeaps == nullptr && "The backend must destroy the bindless heaps before its native heaps.");
	B3D_ASSERT(mPendingUnpins.Empty() && "The backend must release the unpinned resources before its resource manager.");
	B3D_ASSERT(mTransferQueue == nullptr && "The backend must destroy the transfer queue before its submit thread.");
}

void GpuDevice::CreateTransferQueue()
{
	B3D_ASSERT(mSubmitThread != nullptr && "The transfer queue submits its uploads through the submit thread.");
	mTransferQueue = B3DMakeUnique<GpuTransferQueue>(*this);
}

void GpuDevice::DestroyTransferQueue()
{
	mTransferQueue = nullptr;
}

TShared<GpuProgramBytecode> GpuDevice::CompileGpuProgramBytecode(const GpuProgramCreateInformation& createInformation) const
{
	if(!IsGpuProgramLanguageSupported(createInformation.Language))
		return nullptr;

	const TShared<IGpuBytecodeCompiler> bytecodeCompiler = ShaderCompilers::Instance().GetBytecodeCompiler(createInformation.Language);
	if(bytecodeCompiler == nullptr)
		return nullptr;

	return bytecodeCompiler->CompileBytecode(createInformation);
}

TUnique<IGpuAllocator> GpuDevice::CreateScratchAllocator(u32 /*memoryType*/, IGpuCompletionTracker& /*completionTracker*/, GpuScratchAllocatorFlags /*flags*/)
{
	// Default: context-owned scratch allocation is unsupported. Backends that support it override this.
	return nullptr;
}

IGpuTransientHeapPool* GpuDevice::GetTransientHeapPool(u32 /*memoryType*/)
{
	// Default: transient resources use persistent memory. Backends that support aliasing override this.
	return nullptr;
}

TArrayView<IGpuTransientHeapPool* const> GpuDevice::GetTransientHeapPools() const
{
	return TArrayView<IGpuTransientHeapPool* const>(mTransientHeapPools.Data(), mTransientHeapPools.Size());
}

IGpuPagePool* GpuDevice::GetPagePool(u32 /*memoryType*/)
{
	return nullptr;
}

bool GpuDevice::TryGetVirtualTextureLayout(const TextureCreateInformation& /*createInformation*/, GpuVirtualTextureLayout& /*outLayout*/) const
{
	return false;
}

void GpuDevice::MapVirtualMemory(TArrayView<const GpuPageMapping> /*mappings*/)
{
	B3D_ENSURE_LOG(false, "The GPU device doesn't support immediate page mappings.");
}

void GpuDevice::FlushPageMappings()
{
	mPageMappingQueue->Flush();
}

void GpuDevice::EndFrame()
{
	ASSERT_IF_NOT_RENDER_THREAD

	// Before the frame boundary, so the next frame's work on every queue waits for heap patches through the frame fence
	if(mBindlessHeaps != nullptr)
		mBindlessHeaps->ApplyPendingChanges();

	// Before the page pools reclaim memory, so that removals are queued before any add that maps the reclaimed memory to other pages
	mPageMappingQueue->QueueCompletedRemovals();

	// Uploads nothing pulled in yet become part of this frame
	mTransferQueue->SubmitAllQueuedTransfers();

	// Signal end-of-frame to the submit thread. This blocks until the previous frame's resources are safe to reuse.
	mSubmitThread->QueueEndFrameAndWaitForPreviousFrame();

	for(IGpuTransientHeapPool* pool : mTransientHeapPools)
		pool->ReclaimUnused();

	for(IGpuPagePool* pool : mPagePools)
		pool->ReclaimUnused();

	mFrameCompletionTracker.AdvanceFrame();

	if(mBindlessHeaps != nullptr)
		mBindlessHeaps->ProcessReleases();

	ReleaseUnpinnedResources(false);
}

void GpuDevice::PinResource(IGpuResource& resource)
{
	resource.NotifyPinned();
}

void GpuDevice::UnpinResource(IGpuResource& resource)
{
	Lock lock(mPendingUnpinMutex);
	mPendingUnpins.Add(PendingUnpin(mFrameCompletionTracker.GetCurrentMarker(), &resource));
}

void GpuDevice::ReleaseUnpinnedResources(bool isGpuIdle)
{
	FrameAllocatorScope frameScope;
	FrameVector<IGpuResource*> unpinnedResources;
	{
		Lock lock(mPendingUnpinMutex);

		u32 completeUnpinCount = 0;
		for(const PendingUnpin& unpin : mPendingUnpins)
		{
			if(!isGpuIdle && !mFrameCompletionTracker.IsMarkerComplete(unpin.FrameIndex))
				break;

			completeUnpinCount++;
		}

		unpinnedResources.reserve(completeUnpinCount);
		for(u32 unpinIndex = 0; unpinIndex < completeUnpinCount; unpinIndex++)
			unpinnedResources.push_back(mPendingUnpins[unpinIndex].Resource);

		mPendingUnpins.Erase(mPendingUnpins.begin(), mPendingUnpins.begin() + completeUnpinCount);
	}

	// Unpinning may destroy the resource, so it runs without the lock held
	for(IGpuResource* resource : unpinnedResources)
		resource->NotifyUnpinned();
}

bool GpuDevice::CreateBindlessHeaps(TUnique<GpuBindlessHeaps> heaps)
{
	B3D_ASSERT(mBindlessHeaps == nullptr);

	mBindlessHeaps = std::move(heaps);
	if(!mBindlessHeaps->Initialize())
	{
		mBindlessHeaps = nullptr;
		return false;
	}

	// Creating the global samplers allocates their slots through GetBindlessHeaps()
	mBindlessHeaps->CreateGlobalSamplers();
	return true;
}

void GpuDevice::GetBindlessResourceCapacities(u32 deviceMaximumCapacity, u32& outCapacity, u32& outMaximumCapacity)
{
	outMaximumCapacity = std::min(gGpuBindlessResourceMaximumCapacity.Get(), deviceMaximumCapacity);
	outCapacity = std::min(gGpuBindlessResourceCapacity.Get(), outMaximumCapacity);
}

u32 GpuDevice::EvictUnusedSamplerStates()
{
	// Destroying sampler states releases their bindless slots, which must happen without the cache lock held
	TInlineArray<TShared<SamplerState>, 16> evictedSamplerStates;
	{
		Lock lock(mSamplerStateMutex);

		for(auto iter = mCachedSamplerStates.begin(); iter != mCachedSamplerStates.end();)
		{
			if(iter->second.use_count() == 1)
			{
				evictedSamplerStates.Add(std::move(iter->second));
				iter = mCachedSamplerStates.erase(iter);
			}
			else
				++iter;
		}
	}

	return (u32)evictedSamplerStates.Size();
}

IGpuTransientHeapPool* GpuDevice::AddTransientHeapPool(TUnique<IGpuTransientHeapPool> pool)
{
	B3D_ASSERT(pool != nullptr);

	mTransientHeapPools.Add(pool.release());
	return mTransientHeapPools.Back();
}

void GpuDevice::DestroyTransientHeapPools()
{
	for(IGpuTransientHeapPool* pool : mTransientHeapPools)
		B3DDelete(pool);

	mTransientHeapPools.Clear();
}

IGpuPagePool* GpuDevice::AddPagePool(TUnique<IGpuPagePool> pool)
{
	B3D_ASSERT(pool != nullptr);

	mPagePools.Add(pool.release());
	return mPagePools.Back();
}

void GpuDevice::DestroyPagePools()
{
	for(IGpuPagePool* pool : mPagePools)
		B3DDelete(pool);

	mPagePools.Clear();
}

TShared<render::GpuSplitBarrier> GpuDevice::CreateSplitBarrier(TOptional<GpuQueueType> releaseQueue, TOptional<GpuQueueType> acquireQueue)
{
	return B3DMakeShared<render::GpuSplitBarrier>(releaseQueue, acquireQueue);
}

namespace
{
	/**
	 * Checks that a resource with @p memoryRequirements can be created at @p allocation with @p flags, logging the reason
	 * if it can't.
	 */
	bool ValidateResourceAllocation(const GpuAllocation& allocation, const GpuMemoryRequirements& memoryRequirements, GpuObjectCreateFlags flags)
	{
		if(!B3D_ENSURE_LOG(allocation.HasMemory() || allocation.IsPending(), "Cannot create a GPU resource at an empty allocation."))
			return false;

		if(!B3D_ENSURE_LOG(!flags.IsSet(GpuObjectCreateFlag::Aliased) || allocation.HasMemory(), "Only a GPU resource created at a fixed memory location can be aliased."))
			return false;

		if(memoryRequirements.MemoryType == GpuMemoryRequirements::kUnsupportedMemoryType)
			return false;

		if(!allocation.HasMemory())
			return true;

		return B3D_ENSURE_LOG(allocation.Size >= memoryRequirements.Size && allocation.Offset % memoryRequirements.Alignment == 0,
			"Allocation (offset {0}, size {1}) does not satisfy the resource's requirements (size {2}, alignment {3}).",
			allocation.Offset, allocation.Size, memoryRequirements.Size, memoryRequirements.Alignment);
	}

	/** Checks that a bindless resource can be created on @p device with @p flags, logging the reason if it can't. */
	bool ValidateBindlessResource(const GpuDevice& device, const String& name, GpuObjectCreateFlags flags)
	{
		if(!B3D_ENSURE_LOG(device.GetBindlessHeaps() != nullptr, "Cannot create bindless resource '{0}', the GPU device doesn't support bindless resources.", name))
			return false;

		return B3D_ENSURE_LOG(!flags.IsSet(GpuObjectCreateFlag::Aliased), "Bindless resource '{0}' cannot be aliased. Bindless resources must stay at rest.", name);
	}

	/** Checks that a virtual texture described by @p createInformation can be created on @p device with @p flags, logging the reason if it can't. */
	bool ValidateVirtualTexture(const GpuDevice& device, const TextureCreateInformation& createInformation, GpuObjectCreateFlags flags)
	{
		const String& name = createInformation.Name;
		if(!B3D_ENSURE_LOG(device.GetCapabilities().HasCapability(RSC_VIRTUAL_TEXTURES), "Cannot create virtual texture '{0}', the GPU device doesn't support virtual textures.", name))
			return false;

		if(!B3D_ENSURE_LOG(!flags.IsSet(GpuObjectCreateFlag::Aliased), "Virtual texture '{0}' cannot be aliased. Its memory is mapped by page.", name))
			return false;

		if(!B3D_ENSURE_LOG(createInformation.InitialData == nullptr, "Virtual texture '{0}' cannot have initial data, since it is created without memory.", name))
			return false;

		if(!B3D_ENSURE_LOG(!createInformation.Usage.IsSet(TextureUsageFlag::StoreOnCPUWithGPUAccess), "Virtual texture '{0}' must be stored on the GPU.", name))
			return false;

		const bool isRenderTarget = createInformation.Usage.IsSet(TextureUsageFlag::RenderTarget) || createInformation.Usage.IsSet(TextureUsageFlag::DepthStencil);
		if(!B3D_ENSURE_LOG(!isRenderTarget || device.GetCapabilities().VirtualMemory.SupportsRenderTargets,
			"Cannot create virtual texture '{0}' as a render target, the GPU device doesn't support virtual render targets.", name))
		{
			return false;
		}

		GpuVirtualTextureLayout layout;
		return B3D_ENSURE_LOG(device.TryGetVirtualTextureLayout(createInformation, layout), "The GPU device cannot create texture '{0}' as a virtual texture.", name);
	}

	/** Checks that a texture described by @p createInformation can be created on @p device with @p flags, logging the reason if it can't. */
	bool ValidateTexture(const GpuDevice& device, const TextureCreateInformation& createInformation, GpuObjectCreateFlags flags)
	{
		if(createInformation.Usage.IsSet(TextureUsageFlag::Virtual) && !ValidateVirtualTexture(device, createInformation, flags))
			return false;

		if(!createInformation.Usage.IsSet(TextureUsageFlag::Bindless))
			return true;

		return ValidateBindlessResource(device, createInformation.Name, flags);
	}

	/** Checks that a buffer described by @p createInformation can be created on @p device with @p flags, logging the reason if it can't. */
	bool ValidateGpuBuffer(const GpuDevice& device, const GpuBufferCreateInformation& createInformation, GpuObjectCreateFlags flags)
	{
		const GpuBufferType type = createInformation.Type;
		if(createInformation.Flags.IsSet(GpuBufferFlag::AccelerationStructureInput))
		{
			if(!B3D_ENSURE_LOG(device.GetCapabilities().HasCapability(RSC_ACCELERATION_STRUCTURES), "Cannot create an acceleration structure input buffer, the GPU device doesn't support acceleration structures."))
				return false;

			const bool isInputType = type == GpuBufferType::Vertex || type == GpuBufferType::Index || type == GpuBufferType::StructuredStorage;
			if(!B3D_ENSURE_LOG(isInputType, "An acceleration structure input buffer must be a vertex, index or structured storage buffer."))
				return false;
		}

		if(createInformation.Flags.IsSet(GpuBufferFlag::Virtual))
		{
			if(!B3D_ENSURE_LOG(device.GetCapabilities().HasCapability(RSC_VIRTUAL_BUFFERS), "Cannot create a virtual buffer, the GPU device doesn't support virtual buffers."))
				return false;

			if(!B3D_ENSURE_LOG(!flags.IsSet(GpuObjectCreateFlag::Aliased), "A virtual buffer cannot be aliased. Its memory is mapped by page."))
				return false;

			if(!B3D_ENSURE_LOG(createInformation.Memory == GpuBufferMemory::Device && type != GpuBufferType::StagingWrite && type != GpuBufferType::StagingRead,
				"A virtual buffer must be in GpuBufferMemory::Device memory, and cannot be a staging buffer."))
			{
				return false;
			}

			if(!B3D_ENSURE_LOG(createInformation.SuballocationCount <= 1, "A virtual buffer cannot have suballocations."))
				return false;
		}

		if(!createInformation.Flags.IsSet(GpuBufferFlag::Bindless))
			return true;

		// Buffers are named after creation
		static const String kBufferName = "<buffer>";
		if(!ValidateBindlessResource(device, kBufferName, flags))
			return false;

		// These buffers have no suballocations, so each one has a single view
		const bool isStorage = type == GpuBufferType::SimpleStorage || type == GpuBufferType::StructuredStorage;
		return B3D_ENSURE_LOG(isStorage || type == GpuBufferType::Vertex || type == GpuBufferType::Index, "A bindless buffer must be a storage, vertex or index buffer.");
	}
}

TShared<render::Texture> GpuDevice::CreateTexture(const TextureCreateInformation& createInformation, GpuObjectCreateFlags flags)
{
	// Validated first, since a device may not be able to report the memory requirements of a virtual texture it can't create
	const bool isVirtual = createInformation.Usage.IsSet(TextureUsageFlag::Virtual);
	if(isVirtual && !ValidateTexture(*this, createInformation, flags))
		return nullptr;

	const GpuMemoryRequirements memoryRequirements = GetMemoryRequirements(createInformation);
	if(memoryRequirements.MemoryType == GpuMemoryRequirements::kUnsupportedMemoryType)
		return nullptr;

	// A virtual texture is created without memory, and its pages are mapped later
	if(isVirtual)
	{
		if(!B3D_ENSURE_LOG(GetPagePool(memoryRequirements.MemoryType) != nullptr, "The GPU device has no page pool for virtual texture '{0}'.", createInformation.Name))
			return nullptr;

		return CreateTextureInternal(createInformation, GpuAllocation(), flags);
	}

	const GpuAllocation allocation = GpuAllocation::CreatePending(GetPersistentAllocator(memoryRequirements.MemoryType));
	if(!ValidateResourceAllocation(allocation, memoryRequirements, flags))
		return nullptr;

	if(!ValidateTexture(*this, createInformation, flags))
		return nullptr;

	return CreateTextureInternal(createInformation, allocation, flags);
}

TShared<render::Texture> GpuDevice::CreateTexture(const TextureCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags)
{
	if(!B3D_ENSURE_LOG(!createInformation.Usage.IsSet(TextureUsageFlag::Virtual), "Cannot create virtual texture '{0}' at an allocation. Its memory is mapped by page.", createInformation.Name))
		return nullptr;

	if(!ValidateResourceAllocation(allocation, GetMemoryRequirements(createInformation), flags))
		return nullptr;

	if(!ValidateTexture(*this, createInformation, flags))
		return nullptr;

	return CreateTextureInternal(createInformation, allocation, flags);
}

TShared<render::GpuBuffer> GpuDevice::CreateGpuBuffer(const GpuBufferCreateInformation& createInformation, GpuObjectCreateFlags flags)
{
	// Before the memory requirements, which backends only answer for buffers they can create
	if(!ValidateGpuBuffer(*this, createInformation, flags))
		return nullptr;

	const GpuMemoryRequirements memoryRequirements = GetMemoryRequirements(createInformation);
	if(memoryRequirements.MemoryType == GpuMemoryRequirements::kUnsupportedMemoryType)
		return nullptr;

	// A virtual buffer is created without memory, and its pages are mapped later
	if(createInformation.Flags.IsSet(GpuBufferFlag::Virtual))
	{
		if(!B3D_ENSURE_LOG(GetPagePool(memoryRequirements.MemoryType) != nullptr, "The GPU device has no page pool for virtual buffers."))
			return nullptr;

		return CreateGpuBufferInternal(createInformation, GpuAllocation(), flags);
	}

	const GpuAllocation allocation = GpuAllocation::CreatePending(GetPersistentAllocator(memoryRequirements.MemoryType));
	if(!ValidateResourceAllocation(allocation, memoryRequirements, flags))
		return nullptr;

	return CreateGpuBufferInternal(createInformation, allocation, flags);
}

TShared<render::GpuBuffer> GpuDevice::CreateGpuBuffer(const GpuBufferCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags)
{
	if(!B3D_ENSURE_LOG(!createInformation.Flags.IsSet(GpuBufferFlag::Virtual), "Cannot create a virtual buffer at an allocation. Its memory is mapped by page."))
		return nullptr;

	// Before the memory requirements, which backends only answer for buffers they can create
	if(!ValidateGpuBuffer(*this, createInformation, flags))
		return nullptr;

	if(!ValidateResourceAllocation(allocation, GetMemoryRequirements(createInformation), flags))
		return nullptr;

	return CreateGpuBufferInternal(createInformation, allocation, flags);
}

TShared<render::GpuAccelerationStructure> GpuDevice::CreateGpuAccelerationStructure(const GpuAccelerationStructureCreateInformation& createInformation)
{
	if(!B3D_ENSURE_LOG(GetCapabilities().HasCapability(RSC_ACCELERATION_STRUCTURES), "Cannot create acceleration structure '{0}', the GPU device doesn't support acceleration structures.", createInformation.Name))
		return nullptr;

	if(!B3D_ENSURE_LOG(createInformation.Size > 0, "Acceleration structure '{0}' must have a size.", createInformation.Name))
		return nullptr;

	if(createInformation.Flags.IsSet(GpuAccelerationStructureFlag::Bindless))
	{
		if(!B3D_ENSURE_LOG(createInformation.Type == GpuAccelerationStructureType::TopLevel, "Acceleration structure '{0}' is bindless, which only a top level structure can be.", createInformation.Name))
			return nullptr;

		if(!B3D_ENSURE_LOG(GetCapabilities().RayTracing.SupportsBindlessAccelerationStructures, "Cannot create bindless acceleration structure '{0}', the GPU device doesn't support them.", createInformation.Name))
			return nullptr;

		if(!ValidateBindlessResource(*this, createInformation.Name, GpuObjectCreateFlag::None))
			return nullptr;
	}

	TShared<render::GpuAccelerationStructure> accelerationStructure = CreateGpuAccelerationStructureInternal(createInformation);
	if(accelerationStructure != nullptr)
		accelerationStructure->Initialize();

	return accelerationStructure;
}

TShared<render::GpuAccelerationStructure> GpuDevice::CreateGpuAccelerationStructureInternal(const GpuAccelerationStructureCreateInformation& /*createInformation*/)
{
	return nullptr;
}

TShared<GpuRayTracingPipelineState> GpuDevice::CreateGpuRayTracingPipelineState(const GpuRayTracingPipelineStateCreateInformation& createInformation, GpuObjectCreateFlags flags)
{
	const GpuDeviceCapabilities& capabilities = GetCapabilities();
	if(!B3D_ENSURE_LOG(capabilities.HasCapability(RSC_RAY_TRACING_PIPELINE), "Cannot create a ray tracing pipeline, the GPU device doesn't support ray tracing pipelines."))
		return nullptr;

	if(!B3D_ENSURE_LOG(!createInformation.RayGenerationPrograms.empty(), "A ray tracing pipeline needs at least one ray generation program."))
		return nullptr;

	const u32 maximumRecursionDepth = capabilities.RayTracing.MaximumRecursionDepth;
	if(!B3D_ENSURE_LOG(createInformation.MaximumRecursionDepth >= 1 && createInformation.MaximumRecursionDepth <= maximumRecursionDepth,
		"A ray tracing pipeline has maximum recursion depth {0}, which must be between 1 and {1}.", createInformation.MaximumRecursionDepth, maximumRecursionDepth))
	{
		return nullptr;
	}

	// Every program has the type of its place, runs on the device, uses no push constants or dynamic offsets, and declares the parameters of the
	// first program and was compiled in its group. @p role names its place.
	const u32 maximumHitAttributeSize = capabilities.RayTracing.MaximumHitAttributeSize;
	const GpuProgram* firstProgram = nullptr;
	const auto fnValidateProgram = [&firstProgram, maximumHitAttributeSize](const GpuProgram& program, GpuProgramType type, const String& role)
	{
		if(!B3D_ENSURE_LOG(program.GetType() == type, "{0} of a ray tracing pipeline, '{1}', is a {2} program.", role, program.GetName(), GetProgramTypeName(program.GetType())))
			return false;

		if(!B3D_ENSURE_LOG(program.IsSupported(), "{0} of a ray tracing pipeline, '{1}', can't run on the GPU device.", role, program.GetName()))
			return false;

		const GpuProgramEntryPointReflection& reflection = program.GetEntryPointReflection();
		if(!B3D_ENSURE_LOG(reflection.HitAttributeSize <= maximumHitAttributeSize, "{0} of a ray tracing pipeline, '{1}', has {2} bytes of hit attributes. The maximum is {3}.",
			role, program.GetName(), reflection.HitAttributeSize, maximumHitAttributeSize))
		{
			return false;
		}

		// Ray tracing pipeline programs bind per-dispatch data through ordinary uniform buffers
		if(!B3D_ENSURE_LOG(reflection.PushConstantBufferSize == 0, "{0} of a ray tracing pipeline, '{1}', declares push constants, which ray tracing pipeline programs can't use.",
			role, program.GetName()))
		{
			return false;
		}

		if(const TShared<GpuProgramParameterDescription> parameters = program.GetParameterDescription())
		{
			for(const auto& entry : parameters->UniformBuffers)
			{
				if(!B3D_ENSURE_LOG(!entry.second.UsesDynamicOffset, "{0} of a ray tracing pipeline, '{1}', binds uniform buffer '{2}' with a dynamic offset, which ray tracing pipeline programs can't use.",
					role, program.GetName(), entry.second.Name))
				{
					return false;
				}
			}
		}

		if(firstProgram == nullptr)
			firstProgram = &program;
		else if(!B3D_ENSURE_LOG(program.GetParameterLayoutHash() == firstProgram->GetParameterLayoutHash(),
			"{0} of a ray tracing pipeline, '{1}', declares other parameters than '{2}'. Every program of a pipeline must declare the same parameters.",
			role, program.GetName(), firstProgram->GetName()))
		{
			return false;
		}
		else if(!B3D_ENSURE_LOG(program.GetProgramGroupHash() == firstProgram->GetProgramGroupHash(),
			"{0} of a ray tracing pipeline, '{1}', was compiled in another group than '{2}'. Every program of a pipeline must come from the same pass of one shader variation.",
			role, program.GetName(), firstProgram->GetName()))
		{
			return false;
		}

		return true;
	};

	const auto fnValidateProgramList = [&fnValidateProgram](const Vector<TShared<GpuProgram>>& programs, GpuProgramType type, const char* listName)
	{
		for(u32 programIndex = 0; programIndex < (u32)programs.size(); programIndex++)
		{
			const String role = StringUtility::Format("{0} program {1}", listName, programIndex);
			if(!B3D_ENSURE_LOG(programs[programIndex] != nullptr, "{0} of a ray tracing pipeline is null.", role))
				return false;

			if(!fnValidateProgram(*programs[programIndex], type, role))
				return false;
		}

		return true;
	};

	if(!fnValidateProgramList(createInformation.RayGenerationPrograms, GPT_RAY_GENERATION_PROGRAM, "Ray generation") ||
		!fnValidateProgramList(createInformation.MissPrograms, GPT_MISS_PROGRAM, "Miss") ||
		!fnValidateProgramList(createInformation.CallablePrograms, GPT_CALLABLE_PROGRAM, "Callable"))
	{
		return nullptr;
	}

	for(u32 hitGroupIndex = 0; hitGroupIndex < (u32)createInformation.HitGroups.size(); hitGroupIndex++)
	{
		const GpuRayTracingHitGroup& hitGroup = createInformation.HitGroups[hitGroupIndex];
		if(!B3D_ENSURE_LOG(hitGroup.ClosestHitProgram != nullptr || hitGroup.AnyHitProgram != nullptr || hitGroup.IntersectionProgram != nullptr,
			"Hit group {0} of a ray tracing pipeline has no program.", hitGroupIndex))
		{
			return nullptr;
		}

		if(hitGroup.ClosestHitProgram != nullptr && !fnValidateProgram(*hitGroup.ClosestHitProgram, GPT_CLOSEST_HIT_PROGRAM, StringUtility::Format("Closest hit program of hit group {0}", hitGroupIndex)))
			return nullptr;

		if(hitGroup.AnyHitProgram != nullptr && !fnValidateProgram(*hitGroup.AnyHitProgram, GPT_ANY_HIT_PROGRAM, StringUtility::Format("Any hit program of hit group {0}", hitGroupIndex)))
			return nullptr;

		if(hitGroup.IntersectionProgram != nullptr && !fnValidateProgram(*hitGroup.IntersectionProgram, GPT_INTERSECTION_PROGRAM, StringUtility::Format("Intersection program of hit group {0}", hitGroupIndex)))
			return nullptr;
	}

	return CreateGpuRayTracingPipelineStateInternal(createInformation, flags);
}

TShared<GpuRayTracingPipelineState> GpuDevice::CreateGpuRayTracingPipelineStateInternal(const GpuRayTracingPipelineStateCreateInformation& /*createInformation*/, GpuObjectCreateFlags /*flags*/)
{
	return nullptr;
}

TShared<render::GpuShaderBindingTable> GpuDevice::CreateGpuShaderBindingTable(const GpuShaderBindingTableCreateInformation& createInformation)
{
	if(!B3D_ENSURE_LOG(GetCapabilities().HasCapability(RSC_RAY_TRACING_PIPELINE), "Cannot create a shader binding table, the GPU device doesn't support ray tracing pipelines."))
		return nullptr;

	if(!B3D_ENSURE_LOG(createInformation.Pipeline != nullptr, "A shader binding table needs a pipeline."))
		return nullptr;

	if(!B3D_ENSURE_LOG(!createInformation.RayGenerationRecords.empty(), "A shader binding table needs at least one ray generation record."))
		return nullptr;

	// Every record refers to a program or hit group of the pipeline. Only hit group records can run nothing.
	const GpuRayTracingPipelineStateInformation& pipeline = createInformation.Pipeline->GetInformation();
	const auto fnValidateRecords = [](const Vector<u32>& records, u32 programCount, const char* recordName, const char* programName, bool allowsEmptyRecord)
	{
		for(u32 recordIndex = 0; recordIndex < (u32)records.size(); recordIndex++)
		{
			const u32 programIndex = records[recordIndex];
			if(allowsEmptyRecord && programIndex == kGpuShaderBindingTableEmptyRecord)
				continue;

			if(!B3D_ENSURE_LOG(programIndex < programCount, "{0} record {1} of a shader binding table refers to {2} {3}, but the pipeline has {4}.",
				recordName, recordIndex, programName, programIndex, programCount))
			{
				return false;
			}
		}

		return true;
	};

	if(!fnValidateRecords(createInformation.RayGenerationRecords, (u32)pipeline.RayGenerationPrograms.size(), "Ray generation", "ray generation program", false) ||
		!fnValidateRecords(createInformation.MissRecords, (u32)pipeline.MissPrograms.size(), "Miss", "miss program", false) ||
		!fnValidateRecords(createInformation.HitGroupRecords, (u32)pipeline.HitGroups.size(), "Hit group", "hit group", true) ||
		!fnValidateRecords(createInformation.CallableRecords, (u32)pipeline.CallablePrograms.size(), "Callable", "callable program", false))
	{
		return nullptr;
	}

	// The CPU writes tables into the GPU's memory when it can. Otherwise every table is in system memory, which the GPU reads over PCI
	// Express on every ray trace, so this is logged once.
	static std::atomic<bool> sHasLoggedSystemMemoryTables = false;
	const GpuDeviceCapabilities& capabilities = GetCapabilities();
	const bool hasCpuWritableGpuMemory = capabilities.HasCapability(RSC_RESIZABLE_BAR) || capabilities.HasCapability(RSC_UNIFIED_MEMORY);
	if(!hasCpuWritableGpuMemory && !sHasLoggedSystemMemoryTables.exchange(true))
	{
		B3D_LOG(Warning, LogRenderBackend, "Shader binding tables are in system memory, which the GPU reads more slowly, over PCI Express, because the CPU can't "
			"write the GPU's memory. Enabling Resizable BAR in the BIOS (and for D3D12, a driver with GPU upload heaps) places them in GPU memory.");
	}

	return CreateGpuShaderBindingTableInternal(createInformation);
}

TShared<render::GpuShaderBindingTable> GpuDevice::CreateGpuShaderBindingTableInternal(const GpuShaderBindingTableCreateInformation& /*createInformation*/)
{
	return nullptr;
}

bool GpuDevice::GetAccelerationStructureSizes(const GpuAccelerationStructureInputs& inputs, GpuAccelerationStructureSizes& outSizes) const
{
	outSizes = GpuAccelerationStructureSizes();

	if(!B3D_ENSURE_LOG(GetCapabilities().HasCapability(RSC_ACCELERATION_STRUCTURES), "Cannot query acceleration structure sizes, the GPU device doesn't support acceleration structures."))
		return false;

#if B3D_BUILD_TYPE_DEVELOPMENT
	if(!render::GpuAccelerationStructure::ValidateInputs(*this, inputs))
		return false;
#endif

	return true;
}

bool GpuDevice::GetSerializedAccelerationStructureInformation(TArrayView<const u8> data, GpuSerializedAccelerationStructureInformation& outInformation) const
{
	outInformation = GpuSerializedAccelerationStructureInformation();

	const GpuRayTracingCapabilities& rayTracing = GetCapabilities().RayTracing;
	if(!B3D_ENSURE_LOG(rayTracing.SupportsSerialization, "Cannot read serialized acceleration structure data, the GPU device doesn't support serialization."))
		return false;

	return B3D_ENSURE_LOG(data.size() >= rayTracing.SerializedHeaderSize, "Serialized acceleration structure data has {0} bytes, fewer than the {1} bytes of its header.",
		data.size(), rayTracing.SerializedHeaderSize);
}

bool GpuDevice::WriteRayTracingInstances(TArrayView<const GpuRayTracingInstance> instances, void* destination) const
{
	if(!B3D_ENSURE_LOG(GetCapabilities().HasCapability(RSC_ACCELERATION_STRUCTURES), "Cannot write ray tracing instances, the GPU device doesn't support acceleration structures."))
		return false;

#if B3D_BUILD_TYPE_DEVELOPMENT
	const u64 maximumInstanceCount = GetCapabilities().RayTracing.MaximumInstanceCount;
	if(!B3D_ENSURE_LOG(instances.size() <= maximumInstanceCount, "Cannot write {0} ray tracing instances, the device supports at most {1}.", instances.size(), maximumInstanceCount))
		return false;

	static constexpr u32 kMaximum24BitValue = (1u << 24) - 1;
	const GpuRayTracingInstanceFlags forcedOpacity = GpuRayTracingInstanceFlag::ForceOpaque | GpuRayTracingInstanceFlag::ForceNonOpaque;
	for(u32 instanceIndex = 0; instanceIndex < (u32)instances.size(); instanceIndex++)
	{
		const GpuRayTracingInstance& instance = instances[instanceIndex];
		if(!B3D_ENSURE_LOG(instance.InstanceId <= kMaximum24BitValue && instance.HitGroupIndexOffset <= kMaximum24BitValue,
			"Ray tracing instance {0} has instance id {1} and hit group index offset {2}. Both must fit in 24 bits.", instanceIndex, instance.InstanceId, instance.HitGroupIndexOffset))
		{
			return false;
		}

		if(!B3D_ENSURE_LOG((instance.Flags & forcedOpacity) != forcedOpacity, "Ray tracing instance {0} cannot force its geometry to be both opaque and non-opaque.", instanceIndex))
			return false;

		if(!B3D_ENSURE_LOG(instance.BottomLevel == nullptr || instance.BottomLevel->GetType() == GpuAccelerationStructureType::BottomLevel,
			"Ray tracing instance {0} references a top level acceleration structure. Instances can only reference bottom level ones.", instanceIndex))
		{
			return false;
		}
	}
#endif

	return true;
}

bool GpuDevice::WriteAccelerationStructureReferences(TArrayView<const render::GpuAccelerationStructure* const> bottomLevels, void* destination) const
{
	if(!B3D_ENSURE_LOG(GetCapabilities().HasCapability(RSC_ACCELERATION_STRUCTURES), "Cannot write acceleration structure references, the GPU device doesn't support acceleration structures."))
		return false;

#if B3D_BUILD_TYPE_DEVELOPMENT
	for(u32 structureIndex = 0; structureIndex < (u32)bottomLevels.size(); structureIndex++)
	{
		const render::GpuAccelerationStructure* bottomLevel = bottomLevels[structureIndex];
		if(!B3D_ENSURE_LOG(bottomLevel == nullptr || bottomLevel->GetType() == GpuAccelerationStructureType::BottomLevel,
			"Acceleration structure {0} is a top level structure. Only references to bottom level structures can be written.", structureIndex))
		{
			return false;
		}
	}
#endif

	return true;
}

render::GpuStageFlags GpuDevice::GetSupportedStageFlags() const
{
	using namespace render;
	const GpuDeviceCapabilities& capabilities = GetCapabilities();

	GpuStageFlags stages = GpuStageFlag::All;
	if(!capabilities.HasCapability(RSC_RAY_TRACING_PIPELINE))
		stages &= ~GpuStageFlags(GpuStageFlag::RayTracingShaderNonUniform | GpuStageFlag::RayTracingShaderUniform | GpuStageFlag::RayTracingShaderAccelerationStructure);

	// Without inline ray tracing, only ray tracing programs trace rays
	if(!capabilities.HasCapability(RSC_RAY_QUERY))
		stages &= ~GpuStageFlags(GpuStageFlag::VertexShaderAccelerationStructure | GpuStageFlag::FragmentShaderAccelerationStructure | GpuStageFlag::ComputeShaderAccelerationStructure);

	if(!capabilities.HasCapability(RSC_ACCELERATION_STRUCTURES))
		stages &= ~GpuStageFlags(GpuStageFlag::AccelerationStructureBuild | GpuStageFlag::AccelerationStructureBuildInput | GpuStageFlag::AccelerationStructureCopy);

	return stages;
}

void GpuDevice::DoForEachQueue(const std::function<void(GpuQueue&)>&& callback) const
{
	for(u32 queueTypeIndex = 0; queueTypeIndex < GQT_COUNT; queueTypeIndex++)
	{
		const GpuQueueType queueType = (GpuQueueType)queueTypeIndex;

		const u32 queueCount = GetQueueCount(queueType);
		for(u32 queueIndex = 0; queueIndex < queueCount; queueIndex++)
		{
			const TShared<GpuQueue>& queue = GetQueue(queueType, queueIndex);
			callback(*queue);
		}
	}
}

void GpuDevice::PresentRenderWindow(const TShared<render::RenderWindow>& renderWindow, GpuQueueMask syncMask)
{
	const TShared<GpuQueue> queue = GetQueue(GQT_GRAPHICS, 0);
	if(!B3D_ENSURE(queue != nullptr))
		return;

	queue->PresentRenderWindow(renderWindow, syncMask);
}

TShared<SamplerState> GpuDevice::FindOrCreateSamplerState(const SamplerStateCreateInformation& createInformation)
{
	Lock lock(mSamplerStateMutex);

	if (auto found = mCachedSamplerStates.find(createInformation); found != mCachedSamplerStates.end())
	{
		TShared<SamplerState> existingSamplerState = found->second;
		if (existingSamplerState != nullptr)
			return existingSamplerState;
	}

	TShared<SamplerState> newSamplerState = CreateSamplerState(createInformation);
	mCachedSamplerStates[createInformation] = newSamplerState;

	return newSamplerState;
}

