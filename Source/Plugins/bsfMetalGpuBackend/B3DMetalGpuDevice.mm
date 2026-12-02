//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DMetalGpuDevice.h"
#include "B3DMetalBindlessHeaps.h"
#include "B3DMetalGpuQueue.h"
#include "B3DMetalGpuCommandBuffer.h"
#include "B3DMetalGpuCommandBufferPool.h"
#include "B3DMetalGpuBuffer.h"
#include "B3DMetalTexture.h"
#include "B3DMetalHeapAllocator.h"
#include "B3DMetalResourceManager.h"
#include "B3DMetalClearPipeline.h"
#include "B3DMetalGpuProgram.h"
#include "B3DMetalGpuPipelineState.h"
#include "Math/B3DMath.h"
#include "B3DMetalGpuParameterSet.h"
#include "B3DMetalGpuParameterSetPool.h"
#include "B3DMetalShaderABI.h"
#include "B3DMetalGpuPipelineParameterLayout.h"
#include "Material/B3DShaderCompiler.h"
#include "B3DMetalSamplerState.h"
#include "GpuBackend/B3DGpuPipelineParameterLayout.h"
#include "GpuBackend/B3DGpuParameterSet.h"
#include "GpuBackend/B3DGpuProgramParameterDescription.h"
#include "GpuBackend/B3DGpuPushConstants.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "B3DMetalEventQuery.h"
#include "B3DMetalGpuQueryPool.h"
#include "MacOS/B3DMacOSVideoModeInfo.h"
#include "GpuBackend/B3DGpuTimelineFence.h"
#include "B3DMetalGpuTimelineFence.h"
#include "Math/B3DMatrix4.h"
#include "Utility/B3DCommonTypes.h"
#include "Debug/B3DLog.h"
#include "Utility/B3DScopeGuard.h"
#include <atomic>
#include <cstring>
#include "Threading/B3DThreading.h"
#include "CoreObject/B3DRenderThread.h"
#include "GpuBackend/B3DGpuSubmitThread.h"
#include "GpuBackend/B3DGpuPageMappingQueue.h"
#include "GpuBackend/B3DGpuVirtualMemory.h"
#include "GpuBackend/Allocators/B3DGpuPagePool.h"
#include "Allocators/B3DFrameAllocator.h"
#include "B3DMetalVertexInput.h"
#include "B3DMetalUtility.h"
#include "B3DMetalGpuAccelerationStructure.h"
#include "GpuBackend/B3DGpuAccelerationStructure.h"


namespace b3d
{
	namespace render
	{
		namespace
		{
			/**
			 * Adds the operations that update the mappings of the pages of @p mapping, pages of a texture with @p layout, to @p outOperations.
			 * Within a mip level, pages are tiles in raster order, and a map operation assigns heap tiles to its region in the same order. So the
			 * pages of a mip level become up to three regions: the rest of the first row, the whole rows after it and the start of the last row.
			 * Pages of the tail are addressed by their index in the tail, at the first mip level of the tail.
			 */
			void AddTextureMappingOperations(const GpuPageMapping& mapping, const GpuVirtualTextureLayout& layout, FrameVector<MTL4UpdateSparseTextureMappingOperation>& outOperations)
			{
				const auto fnAddOperation = [&mapping, &outOperations](u32 pageIndex, u32 arrayLayer, u32 mipLevel, const MTLRegion& region)
				{
					MTL4UpdateSparseTextureMappingOperation operation;
					operation.mode = mapping.Heap != nullptr ? MTLSparseTextureMappingModeMap : MTLSparseTextureMappingModeUnmap;
					operation.textureRegion = region;
					operation.textureLevel = mipLevel;
					operation.textureSlice = arrayLayer;
					operation.heapOffset = mapping.Heap != nullptr ? mapping.FirstHeapPageIndex + pageIndex - mapping.Pages.FirstPageIndex : 0;
					outOperations.push_back(operation);
				};

				// Every array layer has a tail of its own (see MetalGpuDevice::TryGetSparseTextureLayout())
				const u32 endPageIndex = mapping.Pages.GetEndPageIndex();
				u32 pageIndex = mapping.Pages.FirstPageIndex;
				while (pageIndex < endPageIndex)
				{
					const u32 arrayLayer = pageIndex / layout.PageCountPerLayer;
					const u32 firstLayerPageIndex = arrayLayer * layout.PageCountPerLayer;

					const u32 tailEndPageIndex = firstLayerPageIndex + layout.TailPageCount;
					if (pageIndex < tailEndPageIndex)
					{
						const u32 rangeEndPageIndex = std::min(tailEndPageIndex, endPageIndex);
						fnAddOperation(pageIndex, arrayLayer, layout.FirstTailMipLevel, MTLRegionMake2D(pageIndex - firstLayerPageIndex, 0, rangeEndPageIndex - pageIndex, 1));
						pageIndex = rangeEndPageIndex;
						continue;
					}

					// Mip levels follow the tail, from the smallest to the largest
					u32 mipLevel = layout.FirstTailMipLevel - 1;
					u32 firstMipPageIndex = tailEndPageIndex;
					Vector3I tileCount = layout.GetTileCount(mipLevel);
					while (pageIndex >= firstMipPageIndex + (u32)(tileCount.X * tileCount.Y))
					{
						firstMipPageIndex += (u32)(tileCount.X * tileCount.Y);
						mipLevel--;
						tileCount = layout.GetTileCount(mipLevel);
					}

					const u32 rangeEndPageIndex = std::min(firstMipPageIndex + (u32)(tileCount.X * tileCount.Y), endPageIndex);
					const u32 rowLength = (u32)tileCount.X;
					const u32 endTileIndex = rangeEndPageIndex - firstMipPageIndex;
					u32 tileIndex = pageIndex - firstMipPageIndex;
					while (tileIndex < endTileIndex)
					{
						const u32 tileX = tileIndex % rowLength;
						const u32 tileY = tileIndex / rowLength;
						const u32 remainingTileCount = endTileIndex - tileIndex;

						MTLRegion region;
						if (tileX != 0 || remainingTileCount < rowLength)
							region = MTLRegionMake2D(tileX, tileY, std::min(rowLength - tileX, remainingTileCount), 1);
						else
							region = MTLRegionMake2D(0, tileY, rowLength, remainingTileCount / rowLength);

						fnAddOperation(firstMipPageIndex + tileIndex, arrayLayer, mipLevel, region);
						tileIndex += (u32)(region.size.width * region.size.height);
					}

					pageIndex = rangeEndPageIndex;
				}
			}
		} // namespace

		MetalGpuDevice::MetalGpuDevice()
		{
			mVideoModeInfo = B3DMakeShared<MacOSVideoModeInfo>();
		}

		MetalGpuDevice::~MetalGpuDevice()
		{
			if (mSubmitThread != nullptr)
			{
				WaitUntilIdle();
				DestroyTransferQueue();
				mPageMappingQueue->Clear();
				mSubmitThread = nullptr;
			}

			mClearPipeline.reset();

			// Releases the heaps the pinned resources were read through, then the pinned resources, while the resource manager is still alive
			mCachedSamplerStates.clear();
			mBindlessHeaps = nullptr;
			ReleaseUnpinnedResources(true);

			// Queues the cached vertex inputs for destroy while the resource manager is still alive
			mVertexInputManager = nullptr;
			mResourceManager.reset();

			// The pools create their heaps through the heap allocator's backend
			DestroyTransientHeapPools();
			DestroyPagePools();
			if (mHeapAllocator != nullptr)
			{
				mHeapAllocator->Free(mNullVertexBuffer, mNullVertexBufferAllocation);
				mHeapAllocator->Free(mDummyArgumentBuffer, mDummyArgumentBufferAllocation);
				mHeapAllocator->Free(mVisibilityResultBuffer, mVisibilityResultBufferAllocation);
				mHeapAllocator.reset();
			}

			mCounterHeaps.Clear();

			mNullVertexBuffer = nil;
			mDummyArgumentBuffer = nil;
			mVisibilityResultBuffer = nil;

			for (QueueInfo& queueInfo : mQueueInfos)
				queueInfo.Queues.Clear();

			mPageMappingCommandQueue = nil;
			mLastPageMappingSignal = GpuTimelineFenceAndValue();
			mPageMappingBarrierCommandBuffer = nil;
			mPageMappingBarrierAllocators.Clear();

			// No blocking wait can still be registered: every fence and query pool is owned by
			// objects torn down above, and the queues have been drained.
			mSharedEventListener = nil;
			mListenerDispatchQueue = nullptr;
			mCompletionListener = nil;
			mCompletionDispatchQueue = nullptr;

			mMetalDevice = nil;
		}

		void MetalGpuDevice::BeginFrame()
		{
			ASSERT_IF_NOT_RENDER_THREAD
		}

		bool MetalGpuDevice::Initialize()
		{
			if (mIsInitialized)
				return true;

			// The engine cannot run without a device, so every failure below is fatal

			// Apple Silicon Macs expose one integrated GPU, so the system default is the only supported adapter.
			mMetalDevice = MTLCreateSystemDefaultDevice();
			if (mMetalDevice == nil)
				B3D_LOG(Fatal, LogRenderBackend, "Failed to acquire a default Metal device. The Metal backend requires a Metal-capable GPU.");

			NSString* deviceName = [mMetalDevice name];
			const String deviceNameString = deviceName ? String([deviceName UTF8String]) : String("<unknown>");
			if (![mMetalDevice supportsFamily:MTLGPUFamilyApple7])
				B3D_LOG(Fatal, LogRenderBackend, "Metal backend requires an Apple Silicon GPU (Apple family 7 or newer). Reported device '{0}' does not qualify.", deviceNameString);

			if (![mMetalDevice supportsFamily:MTLGPUFamilyMetal4])
				B3D_LOG(Fatal, LogRenderBackend, "Metal backend requires Metal 4 support. Reported device '{0}' does not qualify.", deviceNameString);

			if (![mMetalDevice hasUnifiedMemory])
				B3D_LOG(Fatal, LogRenderBackend, "Metal backend requires Apple Silicon unified memory. Reported device '{0}' does not expose unified memory.", deviceNameString);

			// The parameter-set ABI requires Tier 2 argument buffers. Query the feature directly;
			// GPU-family inference is not equivalent (Apple family 6 is the first Tier 2 family).
			if ([mMetalDevice argumentBuffersSupport] != MTLArgumentBuffersTier2)
				B3D_LOG(Fatal, LogRenderBackend, "Metal backend requires Tier 2 argument-buffer support. Reported device '{0}' does not qualify.", deviceNameString);

			// One listener serves every blocking CPU wait in the backend (see GetSharedEventListener).
			// Failure is not fatal: the fence and query-pool wait paths fall back to polling when the
			// listener is nil.
			mListenerDispatchQueue = dispatch_queue_create("b3d.metal.eventlistener", DISPATCH_QUEUE_CONCURRENT);
			if (mListenerDispatchQueue != nullptr)
				mSharedEventListener = [[MTLSharedEventListener alloc] initWithDispatchQueue:mListenerDispatchQueue];

			if (mSharedEventListener == nil)
				B3D_LOG(Warning, LogRenderBackend, "Failed to create the Metal shared event listener; blocking CPU waits will poll instead.");

			mCompletionDispatchQueue = dispatch_queue_create("b3d.metal.completion", DISPATCH_QUEUE_SERIAL);
			if (mCompletionDispatchQueue != nullptr)
				mCompletionListener = [[MTLSharedEventListener alloc] initWithDispatchQueue:mCompletionDispatchQueue];

			if (mCompletionListener == nil)
				B3D_LOG(Fatal, LogRenderBackend, "Failed to create the Metal submission completion listener.");

			mHeapAllocator = B3DMakeUnique<MetalHeapAllocator>(*this);

			// Create one command queue per GpuQueueType. Metal exposes a single unified queue family
			// (every queue accepts graphics, compute, and blit work), so the per-type split mirrors
			// the engine's abstraction without any real affinity.
			for (u32 queueTypeIndex = 0; queueTypeIndex < GQT_COUNT; queueTypeIndex++)
			{
				MTL4CommandQueueDescriptor* queueDescriptor = [[MTL4CommandQueueDescriptor alloc] init];
				queueDescriptor.label = [NSString stringWithFormat:@"Banshee queue %u", queueTypeIndex];

				NSError* error = nil;
				id<MTL4CommandQueue> commandQueue = [mMetalDevice newMTL4CommandQueueWithDescriptor:queueDescriptor error:&error];
				if (commandQueue == nil)
				{
					B3D_LOG(Fatal, LogRenderBackend, "Failed to create a Metal command queue for queue type {0}: {1}", queueTypeIndex,
						error ? String([[error localizedDescription] UTF8String]) : String("No error details were provided."));
				}

				[commandQueue addResidencySet:mHeapAllocator->GetResidencySet().GetMetalResidencySet()];

				id<MTLSharedEvent> queueEvent = [mMetalDevice newSharedEvent];
				if (queueEvent == nil)
					B3D_LOG(Fatal, LogRenderBackend, "Failed to create a Metal shared event for queue type {0}.", queueTypeIndex);

				mQueueInfos[queueTypeIndex].FamilyIndex = queueTypeIndex;
				mQueueInfos[queueTypeIndex].Queues.Add(B3DMakeShared<MetalGpuQueue>(*this, (GpuQueueType)queueTypeIndex, 0, commandQueue, queueEvent));
			}

			InitializeCapabilities();

			mTransientHeapPool = AddTransientHeapPool(mHeapAllocator->CreateTransientHeapPool(mFrameCompletionTracker));

			if (mCapabilities.HasCapability(RSC_VIRTUAL_BUFFERS))
			{
				mPagePool = AddPagePool(mHeapAllocator->CreatePagePool(mFrameCompletionTracker));

				MTL4CommandQueueDescriptor* pageMappingQueueDescriptor = [[MTL4CommandQueueDescriptor alloc] init];
				pageMappingQueueDescriptor.label = @"Banshee page mapping queue";

				NSError* error = nil;
				mPageMappingCommandQueue = [mMetalDevice newMTL4CommandQueueWithDescriptor:pageMappingQueueDescriptor error:&error];
				if (mPageMappingCommandQueue == nil)
				{
					B3D_LOG(Fatal, LogRenderBackend, "Failed to create the Metal page mapping queue: {0}",
						error ? String([[error localizedDescription] UTF8String]) : String("No error details were provided."));
				}

				[mPageMappingCommandQueue addResidencySet:mHeapAllocator->GetResidencySet().GetMetalResidencySet()];

				if (mCapabilities.HasCapability(RSC_VIRTUAL_TEXTURES))
				{
					mPageMappingBarrierCommandBuffer = [mMetalDevice newCommandBuffer];
					if (mPageMappingBarrierCommandBuffer == nil)
						B3D_LOG(Fatal, LogRenderBackend, "Failed to create the Metal page mapping barrier command buffer.");
				}
			}

			mResourceManager = B3DMakeUnique<MetalResourceManager>(*this);

			mClearPipeline = B3DMakeUnique<MetalClearPipeline>(*this);

			const GpuAllocation sharedAllocation = GpuAllocation::CreatePending(mHeapAllocator->GetGpuMemoryAllocator(MetalMemoryType::Shared));
			mNullVertexBuffer = mHeapAllocator->AllocateBuffer(kMetalNullVertexStreamStride, MetalMemoryType::Shared, sharedAllocation, mNullVertexBufferAllocation);
			if (mNullVertexBuffer == nil)
				B3D_LOG(Fatal, LogRenderBackend, "Failed to create the shared null vertex buffer.");

			std::memset([mNullVertexBuffer contents], 0, kMetalNullVertexStreamStride);

			// Pools reset their slots before their first use, so the initial contents only matter to queries that were never reset
			const u64 visibilityResultBufferSize = (u64)kVisibilityResultSlotCount * sizeof(u64);
			mVisibilityResultBuffer = mHeapAllocator->AllocateBuffer(visibilityResultBufferSize, MetalMemoryType::Shared, sharedAllocation, mVisibilityResultBufferAllocation);
			if (mVisibilityResultBuffer == nil)
				B3D_LOG(Fatal, LogRenderBackend, "Failed to create the visibility result buffer.");

			std::memset([mVisibilityResultBuffer contents], 0, (size_t)visibilityResultBufferSize);

			constexpr u32 kDummyArgumentBufferSize = 65536;
			mDummyArgumentBuffer = mHeapAllocator->AllocateBuffer(kDummyArgumentBufferSize, MetalMemoryType::Shared, sharedAllocation, mDummyArgumentBufferAllocation);
			if (mDummyArgumentBuffer == nil)
				B3D_LOG(Fatal, LogRenderBackend, "Failed to create the shared dummy argument buffer.");

			std::memset([mDummyArgumentBuffer contents], 0, kDummyArgumentBufferSize);

			// The resource heap is allocated at its maximum capacity and never grows, so slot updates patch it
			u32 resourceCapacity;
			u32 resourceMaximumCapacity;
			GetBindlessResourceCapacities(mCapabilities.MaximumBindlessResourceCount, resourceCapacity, resourceMaximumCapacity);

			GpuBindlessHeapsCreateInformation heapsCreateInformation;
			heapsCreateInformation.ResourceCapacity = resourceMaximumCapacity;
			heapsCreateInformation.ResourceMaximumCapacity = resourceMaximumCapacity;
			heapsCreateInformation.SamplerCapacity = std::min(gGpuBindlessSamplerCapacity.Get(), mCapabilities.MaximumBindlessSamplerCount);
			heapsCreateInformation.MaximumResourceHeapCount = 1;
			heapsCreateInformation.UpdateMethod = GpuBindlessUpdateMethod::Patch;

			if (!CreateBindlessHeaps(B3DMakeUnique<MetalBindlessHeaps>(*this, mFrameCompletionTracker, heapsCreateInformation)))
				B3D_LOG(Fatal, LogRenderBackend, "Failed to create the bindless heaps.");

			IGpuSubmitThreadBackend& submitThreadBackend = *this;
			mSubmitThread = B3DMakeUnique<GpuSubmitThread>(*this, submitThreadBackend);
			CreateTransferQueue();

			mIsInitialized = true;
			return true;
		}

		void MetalGpuDevice::InitializeCapabilities()
		{
			// Metal does not expose a driver version
			mCapabilities.DriverVersion.Major = 0;
			mCapabilities.DriverVersion.Minor = 0;
			mCapabilities.DriverVersion.Release = 0;
			mCapabilities.DriverVersion.Build = 0;

			NSString* deviceName = [mMetalDevice name];
			mCapabilities.DeviceName = deviceName ? String([deviceName UTF8String]) : String();
			mCapabilities.DeviceVendor = GPU_APPLE;
			mCapabilities.BackendName = "Metal";

			B3D_ASSERT([mMetalDevice supportsFamily:MTLGPUFamilyApple7] && [mMetalDevice supportsFamily:MTLGPUFamilyMetal4]);

			// Metal has no geometry shaders. Tessellation stays unadvertised so tessellation shaders are rejected by the engine
			// instead of failing Metal validation at pipeline creation.
			// TODO - Support tessellation (Metal runs it as a compute pre-pass feeding a post-tessellation vertex stage)
			mCapabilities.SetCapability(RSC_COMPUTE_PROGRAM);
			mCapabilities.SetCapability(RSC_LOAD_STORE);
			mCapabilities.SetCapability(RSC_LOAD_STORE_MSAA);

			if ([mMetalDevice supportsBCTextureCompression])
				mCapabilities.SetCapability(RSC_TEXTURE_COMPRESSION_BC);
			mCapabilities.SetCapability(RSC_TEXTURE_COMPRESSION_ETC2);
			mCapabilities.SetCapability(RSC_TEXTURE_COMPRESSION_ASTC);
			mCapabilities.SetCapability(RSC_BYTECODE_CACHING);
			mCapabilities.SetCapability(RSC_TEXTURE_VIEWS);
			mCapabilities.SetCapability(RSC_RENDER_TARGET_LAYERS);
			mCapabilities.SetCapability(RSC_MULTI_THREADED_CB);

			// Apple Silicon memory is unified, which Initialize() requires
			mCapabilities.SetCapability(RSC_UNIFIED_MEMORY);

			// Metal 4 writes timestamps at any point of a command buffer, inside or outside of encoders
			mTimestampFrequency = [mMetalDevice queryTimestampFrequency];
			if (mTimestampFrequency != 0)
				mCapabilities.SetCapability(RSC_TIMER_QUERIES);

			// Metal clip space is y-up like D3D, so the MSL compiler disables SPIRV-Cross's flip_vert_y
			mCapabilities.Conventions.NdcYAxis = GpuBackendConventions::Axis::Up;
			mCapabilities.Conventions.MatrixOrder = GpuBackendConventions::MatrixOrder::ColumnMajor;

			// Metal has 31 vertex-stage buffer slots: parameter-set argument buffers use 0..7 (the bindless resource heap 7),
			// dynamic-offset uniform buffers 8..15, vertex streams 16..28, the bindless sampler heap 29 and push constants 30
			static_assert(kMetalDynamicUniformBufferIndexBase + kMetalDynamicUniformBufferCount == kMetalVertexBufferSlotBase,
				"The Metal vertex-stream range must immediately follow the dynamic uniform-buffer range.");
			static_assert(kMetalVertexBufferSlotEnd == kMetalSamplerHeapBufferIndex && kMetalSamplerHeapBufferIndex + 1 == kMetalPushConstantBufferIndex,
				"The Metal sampler heap and push-constant buffers must immediately follow the vertex-stream range.");
			static_assert(kGpuBindlessParameterSet <= kMetalMaximumParameterSetIndex,
				"The bindless resource heap must bind at a parameter-set buffer index.");
			mCapabilities.VertexBufferCount = kMetalVertexBufferSlotEnd - kMetalVertexBufferSlotBase;
			mCapabilities.MaximumPushConstantSize = kMaxPushConstantSizeInBytes;
			mCapabilities.RenderTargetCount = 8;

			constexpr u16 resourcesPerStage = (kMetalMaximumParameterSetIndex + 1) * (kMetalMaximumArgumentBufferSlot + 1);
			const GpuProgramType supportedStages[] =
			{
				GPT_VERTEX_PROGRAM,
				GPT_FRAGMENT_PROGRAM,
				GPT_COMPUTE_PROGRAM
			};

			for (GpuProgramType stage : supportedStages)
			{
				mCapabilities.SampledTexturesPerStage[stage] = resourcesPerStage;
				mCapabilities.UniformBufferCountPerStage[stage] = resourcesPerStage;
				mCapabilities.StorageTexturesPerStage[stage] = resourcesPerStage;
			}

			mCapabilities.TotalSampledTexturesCount = resourcesPerStage * 3;
			mCapabilities.TotalUniformBuffersCount = resourcesPerStage * 3;
			mCapabilities.TotalStorageTexturesCount = resourcesPerStage * 3;

			// Parameter-set updates validate this same alignment before encoding buffer addresses
			mCapabilities.MinimumUniformBufferOffsetAlignment = 16;

			// Every sampler written to the sampler heap is an argument buffer sampler, which are limited per device
			mCapabilities.SetCapability(RSC_BINDLESS_RESOURCES);
			mCapabilities.MaximumBindlessResourceCount = kMetalMaximumTextureArgumentsPerStage;
			mCapabilities.MaximumBindlessSamplerCount = (u32)[mMetalDevice maxArgumentBufferSamplerCount];

			mCapabilities.AddShaderProfile(kGpuProgramLanguageName);

			// Rays are only traced inline. Metal has no ray tracing pipelines, and the backend doesn't emulate them. Inline tracing
			// must work from every program type, so devices that cannot trace from render stages support none of it.
			if (gGpuRayTracing.Get() && [mMetalDevice supportsRaytracing] && [mMetalDevice supportsRaytracingFromRender])
			{
				// Metal has no device query for these. The counts are the standard limits, for structures built without
				// MTLAccelerationStructureUsageExtendedLimits, from the table in Apple's documentation of that option:
				// https://developer.apple.com/documentation/metal/mtlaccelerationstructureusage/extendedlimits
				//
				// Neither that documentation, the build methods nor the Metal feature set tables state a scratch alignment. 256 bytes is
				// what D3D12 requires (D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT). It is a conservative choice, not a
				// documented Metal requirement, and costs only some padding between builds that share a scratch buffer.
				GpuRayTracingCapabilities& rayTracing = mCapabilities.RayTracing;
				rayTracing.ScratchOffsetAlignment = 256;
				rayTracing.InstanceSize = sizeof(MTLIndirectAccelerationStructureInstanceDescriptor);
				rayTracing.MaximumInstanceCount = 1ull << 24;
				rayTracing.MaximumGeometryCount = 1ull << 24;
				rayTracing.MaximumPrimitiveCount = 1ull << 28;
				rayTracing.SupportsBindlessAccelerationStructures = true;

				mCapabilities.SetCapability(RSC_ACCELERATION_STRUCTURES);
				mCapabilities.SetCapability(RSC_RAY_QUERY);
			}

			// Placement sparse support is reported from macOS 26.4 on. Metal documents no query for earlier versions, so virtual memory stays
			// off there.
			bool supportsPlacementSparse = false;
#if defined(__MAC_26_4) && __MAC_OS_X_VERSION_MAX_ALLOWED >= __MAC_26_4
			if (@available(macOS 26.4, *))
				supportsPlacementSparse = [mMetalDevice supportsPlacementSparse];
#endif

			// Pages of virtual buffers and textures map one to one to sparse tiles of 64 KiB sparse pages
			if (gGpuVirtualMemory.Get() && supportsPlacementSparse && [mMetalDevice sparseTileSizeInBytesForSparsePageSize:MTLSparsePageSize64] == kGpuPageSize)
			{
				GpuVirtualMemoryCapabilities& virtualMemory = mCapabilities.VirtualMemory;

				// Metal reports no limit on the address range sparse resources reserve. The longest buffer the device creates is the closest
				// documented limit.
				virtualMemory.MaximumVirtualSize = (u64)[mMetalDevice maxBufferLength];

				// Heap tiles may be mapped to several placement sparse buffers at once, as MTL4CommandQueue copies mappings between buffers
				virtualMemory.SupportsPageAliasing = true;
				virtualMemory.ReadsZeroFromUncommittedPages = true;

				mCapabilities.SetCapability(RSC_VIRTUAL_BUFFERS);

				// Views of virtual textures clamp their minimum level of detail to the resident mip level, which texture views can do from
				// macOS 27 on. Every array layer has a tail of its own.
#if defined(__MAC_27_0) && __MAC_OS_X_VERSION_MAX_ALLOWED >= __MAC_27_0
				if (@available(macOS 27.0, *))
				{
					virtualMemory.SupportsMipmappedTextureArrays = true;
					mCapabilities.SetCapability(RSC_VIRTUAL_TEXTURES);
				}
#endif
			}
		}

		bool MetalGpuDevice::GetAccelerationStructureSizes(const GpuAccelerationStructureInputs& inputs, GpuAccelerationStructureSizes& outSizes) const
		{
			if (!GpuDevice::GetAccelerationStructureSizes(inputs, outSizes))
				return false;

			MTL4AccelerationStructureDescriptor* descriptor = MetalUtility::GetAccelerationStructureDescriptor(inputs, GetDummyArgumentBuffer());
			if (descriptor == nil)
				return false;

			const MTLAccelerationStructureSizes sizes = [mMetalDevice accelerationStructureSizesWithDescriptor:descriptor];

			// Buffer sizes are 32-bit
			static constexpr NSUInteger kMaximumSize = std::numeric_limits<u32>::max();
			if (sizes.accelerationStructureSize > kMaximumSize || sizes.buildScratchBufferSize > kMaximumSize || sizes.refitScratchBufferSize > kMaximumSize)
			{
				B3D_LOG(Error, LogRenderBackend, "An acceleration structure needs {0} bytes, its build {1} bytes of scratch memory and its refit {2}. None can exceed 4 GiB.",
					(u64)sizes.accelerationStructureSize, (u64)sizes.buildScratchBufferSize, (u64)sizes.refitScratchBufferSize);
				return false;
			}

			// Without the flag the size of a refit is meaningless, as refits aren't allowed
			const u32 refitScratchSize = inputs.Flags.IsSet(GpuAccelerationStructureBuildFlag::AllowRefit) ? (u32)sizes.refitScratchBufferSize : 0;
			outSizes = GpuAccelerationStructureSizes((u32)sizes.accelerationStructureSize, (u32)sizes.buildScratchBufferSize, refitScratchSize);
			return true;
		}

		bool MetalGpuDevice::WriteRayTracingInstances(TArrayView<const GpuRayTracingInstance> instances, void* destination) const
		{
			if (!GpuDevice::WriteRayTracingInstances(instances, destination))
				return false;

			// Shaders write the same layout through RayTracingInstances.bslinc
			static_assert(sizeof(MTLIndirectAccelerationStructureInstanceDescriptor) == 72, "RayTracingInstances.bslinc writes 72-byte instances.");
			static_assert(offsetof(MTLIndirectAccelerationStructureInstanceDescriptor, accelerationStructureID) == 64, "The structure comes last.");

			auto* const output = static_cast<MTLIndirectAccelerationStructureInstanceDescriptor*>(destination);
			for (u32 instanceIndex = 0; instanceIndex < (u32)instances.size(); instanceIndex++)
			{
				const GpuRayTracingInstance& instance = instances[instanceIndex];

				MTLAccelerationStructureInstanceOptions options = MTLAccelerationStructureInstanceOptionNone;
				if (instance.Flags.IsSet(GpuRayTracingInstanceFlag::DisableTriangleCulling))
					options |= MTLAccelerationStructureInstanceOptionDisableTriangleCulling;

				// Metal's front face is clockwise in a left-handed system. The engine's world is right-handed, so the face rasterization
				// considers the front face looks the other way, unless the instance flips it.
				if (!instance.Flags.IsSet(GpuRayTracingInstanceFlag::FlipTriangleFacing))
					options |= MTLAccelerationStructureInstanceOptionTriangleFrontFacingWindingCounterClockwise;

				if (instance.Flags.IsSet(GpuRayTracingInstanceFlag::ForceOpaque))
					options |= MTLAccelerationStructureInstanceOptionOpaque;

				if (instance.Flags.IsSet(GpuRayTracingInstanceFlag::ForceNonOpaque))
					options |= MTLAccelerationStructureInstanceOptionNonOpaque;

				MTLIndirectAccelerationStructureInstanceDescriptor nativeInstance;
				for (u32 column = 0; column < 4; column++)
				{
					nativeInstance.transformationMatrix.columns[column] =
						MTLPackedFloat3Make(instance.Transform[0][column], instance.Transform[1][column], instance.Transform[2][column]);
				}

				nativeInstance.options = options;
				nativeInstance.mask = instance.Mask;
				nativeInstance.intersectionFunctionTableOffset = instance.HitGroupIndexOffset;
				nativeInstance.userID = instance.InstanceId;

				// A structure never changes its native object, so its resource ID stays valid. Metal has no inactive instances, so an
				// empty instance gets a mask that no ray has a bit in common with.
				if (instance.BottomLevel != nullptr)
				{
					nativeInstance.accelerationStructureID =
						static_cast<const MetalGpuAccelerationStructure&>(*instance.BottomLevel).GetMetalResource()->GetMetalHandle().gpuResourceID;
				}
				else
				{
					nativeInstance.accelerationStructureID = MTLResourceID{ 0 };
					nativeInstance.mask = 0;
				}

				// The destination may be write-combined memory, so each instance is written once and never read
				std::memcpy(&output[instanceIndex], &nativeInstance, sizeof(nativeInstance));
			}

			return true;
		}

		bool MetalGpuDevice::WriteAccelerationStructureReferences(TArrayView<const GpuAccelerationStructure* const> bottomLevels, void* destination) const
		{
			if (!GpuDevice::WriteAccelerationStructureReferences(bottomLevels, destination))
				return false;

			// The reference is the resource ID WriteRayTracingInstances() writes, which stays valid as a structure never changes its native
			// object
			static_assert(sizeof(MTLResourceID) == 8, "References are 8 bytes.");
			auto* const output = static_cast<u8*>(destination);
			for (u32 structureIndex = 0; structureIndex < (u32)bottomLevels.size(); structureIndex++)
			{
				MTLResourceID resourceId = MTLResourceID{ 0 };
				if (bottomLevels[structureIndex] != nullptr)
					resourceId = static_cast<const MetalGpuAccelerationStructure&>(*bottomLevels[structureIndex]).GetMetalResource()->GetMetalHandle().gpuResourceID;

				std::memcpy(output + structureIndex * sizeof(resourceId), &resourceId, sizeof(resourceId));
			}

			return true;
		}

		TShared<GpuAccelerationStructure> MetalGpuDevice::CreateGpuAccelerationStructureInternal(const GpuAccelerationStructureCreateInformation& createInformation)
		{
			GpuAllocation allocation;
			id<MTLAccelerationStructure> nativeAccelerationStructure = mHeapAllocator->AllocateAccelerationStructure(createInformation.Size, allocation);
			if (nativeAccelerationStructure == nil)
			{
				B3D_LOG(Error, LogRenderBackend, "Failed to create Metal acceleration structure '{0}' of {1} bytes.", createInformation.Name, createInformation.Size);
				return nullptr;
			}

			MetalAccelerationStructure* const accelerationStructure = mResourceManager->Create<MetalAccelerationStructure>(nativeAccelerationStructure, allocation, createInformation.Name);
			return B3DMakeShared<MetalGpuAccelerationStructure>(*this, createInformation, *accelerationStructure);
		}

		u32 MetalGpuDevice::GetQueueCount(GpuQueueType type) const
		{
			return (u32)mQueueInfos[(u32)type].Queues.size();
		}

		TShared<GpuQueue> MetalGpuDevice::GetQueue(GpuQueueType type, u32 index) const
		{
			if (index < mQueueInfos[(u32)type].Queues.size())
				return mQueueInfos[(u32)type].Queues[index];

			return nullptr;
		}

		TShared<render::GpuCommandBufferPool> MetalGpuDevice::CreateGpuCommandBufferPool(const render::GpuCommandBufferPoolCreateInformation& createInformation)
		{
			return B3DMakeSharedFromExisting(new(B3DAllocate<MetalGpuCommandBufferPool>()) MetalGpuCommandBufferPool(*this, createInformation));
		}

		GpuMemoryRequirements MetalGpuDevice::GetMemoryRequirements(const TextureCreateInformation& createInformation) const
		{
			MTLTextureDescriptor* descriptor = MetalTexture::CreateDescriptor(GetMetalDevice(), TextureProperties(createInformation));
			if (descriptor == nil)
			{
				GpuMemoryRequirements output;
				output.MemoryType = GpuMemoryRequirements::kUnsupportedMemoryType;
				return output;
			}

			if (createInformation.Usage.IsSet(TextureUsageFlag::Virtual))
			{
				GpuMemoryRequirements output;
				output.MemoryType = (u32)MetalMemoryType::Private;
				return output;
			}

			const GpuMemoryRequirements output = mHeapAllocator->GetTextureMemoryRequirements(descriptor);
			return output;
		}

		GpuMemoryRequirements MetalGpuDevice::GetMemoryRequirements(const GpuBufferCreateInformation& createInformation) const
		{
			// Metal disallows zero-length buffers; clamp to a small minimum
			u64 size = b3d::GpuBuffer::CalculateTotalBufferSize(createInformation, *this);
			if (size == 0)
				size = 64;

			return mHeapAllocator->GetBufferMemoryRequirements(size, MetalHeapAllocator::GetBufferMemoryType(createInformation));
		}

		IGpuAllocator& MetalGpuDevice::GetPersistentAllocator(u32 memoryType)
		{
			return mHeapAllocator->GetGpuMemoryAllocator((MetalMemoryType)memoryType);
		}

		void MetalGpuDevice::GetPersistentAllocators(TArray<IGpuAllocator*>& outAllocators)
		{
			for (u32 memoryTypeIndex = 0; memoryTypeIndex < (u32)MetalMemoryType::Count; memoryTypeIndex++)
				outAllocators.Add(&mHeapAllocator->GetGpuMemoryAllocator((MetalMemoryType)memoryTypeIndex));
		}

		TShared<Texture> MetalGpuDevice::CreateTextureInternal(const TextureCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags)
		{
			MetalTexture* rawTexture = new(B3DAllocate<MetalTexture>()) MetalTexture(*this, createInformation, allocation, flags);

			TShared<MetalTexture> texture = flags.IsSet(GpuObjectCreateFlag::RenderThreadDestroy)
				? B3DMakeSharedFromExisting(rawTexture)
				: MakeSharedStandalone<MetalTexture>(rawTexture);

			texture->SetShared(texture);

			if (!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
				texture->Initialize();

			return texture;
		}

		TShared<GpuBuffer> MetalGpuDevice::CreateGpuBufferInternal(const GpuBufferCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags)
		{
			MetalGpuBuffer* rawBuffer = new(B3DAllocate<MetalGpuBuffer>()) MetalGpuBuffer(*this, createInformation, allocation);

			TShared<MetalGpuBuffer> buffer = flags.IsSet(GpuObjectCreateFlag::RenderThreadDestroy)
				? B3DMakeSharedFromExisting(rawBuffer)
				: MakeSharedStandalone<MetalGpuBuffer>(rawBuffer);

			buffer->SetShared(buffer);

			if (!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
				buffer->Initialize();

			return buffer;
		}

		GpuVertexInput* MetalGpuDevice::CreateVertexInput(u32 id, const GpuVertexInputLayout& layout)
		{
			// Validate that the resolved layout is expressible on Metal before allocating anything.
			if (kMetalVertexBufferSlotBase + layout.StreamCount > kMetalVertexBufferSlotEnd)
			{
				B3D_LOG(Error, LogRenderBackend, "Vertex input requires {0} streams, exceeding the {1} vertex-stage buffer slots available on Metal.",
					layout.StreamCount, kMetalVertexBufferSlotEnd - kMetalVertexBufferSlotBase);
				return nullptr;
			}

			for (const GpuVertexInputAttribute& attribute : layout.Attributes)
			{
				const VertexElementType elementType = attribute.BufferElement != nullptr
					? attribute.BufferElement->GetType()
					: attribute.ShaderInput->GetType();
				if (MetalUtility::GetVertexFormat(elementType) == MTLVertexFormatInvalid)
				{
					B3D_LOG(Error, LogRenderBackend, "Unsupported vertex element type {0} on the Metal backend.", (u32)elementType);
					return nullptr;
				}

				if (attribute.ShaderInput->GetOffset() > kMetalMaxVertexAttributeIndex)
				{
					B3D_LOG(Error, LogRenderBackend, "Vertex shader input location {0} exceeds Metal's maximum attribute index {1}.",
						attribute.ShaderInput->GetOffset(), kMetalMaxVertexAttributeIndex);
					return nullptr;
				}
			}

			return GetResourceManager().Create<MetalVertexInput>(id, layout);
		}

		TUnique<IGpuAllocator> MetalGpuDevice::CreateScratchAllocator(u32 memoryType,
			IGpuCompletionTracker& completionTracker, GpuScratchAllocatorFlags flags)
		{
			if (mHeapAllocator == nullptr || memoryType >= (u32)MetalMemoryType::Count)
				return nullptr;

			return mHeapAllocator->CreateScratchAllocator((MetalMemoryType)memoryType, completionTracker, flags);
		}

		IGpuTransientHeapPool* MetalGpuDevice::GetTransientHeapPool(u32 memoryType)
		{
			return memoryType == (u32)MetalMemoryType::Private ? mTransientHeapPool : nullptr;
		}

		IGpuPagePool* MetalGpuDevice::GetPagePool(u32 memoryType)
		{
			return memoryType == (u32)MetalMemoryType::Private ? mPagePool : nullptr;
		}

		bool MetalGpuDevice::TryGetSparseTextureLayout(id<MTLTexture> texture, GpuVirtualTextureLayout& outLayout) const
		{
			const MTLTextureType textureType = [texture textureType];
			const bool isCube = textureType == MTLTextureTypeCube || textureType == MTLTextureTypeCubeArray;
			if (textureType != MTLTextureType2D && textureType != MTLTextureType2DArray && !isCube)
				return false;

			// Sparse tiles are pages, see RSC_VIRTUAL_BUFFERS
			const MTLSize tileSize = [mMetalDevice sparseTileSizeWithTextureType:textureType pixelFormat:[texture pixelFormat] sampleCount:[texture sampleCount] sparsePageSize:MTLSparsePageSize64];
			if (tileSize.width == 0 || tileSize.height == 0 || tileSize.depth != 1)
				return false;

			GpuVirtualTextureLayout layout;
			layout.Size = Vector3I((i32)[texture width], (i32)[texture height], 1);
			layout.MipLevelCount = (u32)[texture mipmapLevelCount];
			layout.TileSize = Vector3I((i32)tileSize.width, (i32)tileSize.height, 1);
			layout.FirstTailMipLevel = std::min((u32)[texture firstMipmapInTail], layout.MipLevelCount);

			if (layout.FirstTailMipLevel < layout.MipLevelCount)
			{
				const u64 tailSize = (u64)[texture tailSizeInBytes];
				if (tailSize == 0)
					return false;

				layout.TailPageCount = GetGpuPageCount(tailSize);
			}

			layout.UpdatePageCounts((u32)[texture arrayLength] * (isCube ? 6 : 1));
			outLayout = layout;
			return true;
		}

		TShared<GpuQueryPool> MetalGpuDevice::CreateQueryPool(const GpuQueryPoolCreateInformation& createInformation)
		{
			// Without timer queries the device cannot write timestamps at arbitrary points of a command buffer
			if (createInformation.Type == GpuQueryType::Timestamp && !mCapabilities.HasCapability(RSC_TIMER_QUERIES))
				return nullptr;

			if (createInformation.Type == GpuQueryType::AccelerationStructureSerializedSize)
			{
				B3D_LOG(Error, LogRenderBackend, "Cannot create a pool of serialized acceleration structure size queries, the GPU device doesn't support serialization.");
				return nullptr;
			}

			if (createInformation.Type == GpuQueryType::AccelerationStructureCompactedSize && !mCapabilities.HasCapability(RSC_ACCELERATION_STRUCTURES))
			{
				B3D_LOG(Error, LogRenderBackend, "Cannot create a pool of acceleration structure queries, the GPU device doesn't support acceleration structures.");
				return nullptr;
			}

			TShared<MetalGpuQueryPool> queryPool = B3DMakeShared<MetalGpuQueryPool>(*this, createInformation);

			// Visibility results and timestamps are written to slots shared with the device's other pools, which are limited
			if (createInformation.Type == GpuQueryType::Occlusion && queryPool->GetVisibilityResultRange().length == 0)
				return nullptr;

			if (createInformation.Type == GpuQueryType::Timestamp && queryPool->GetCounterHeap() == nil)
				return nullptr;

			if (createInformation.Type == GpuQueryType::AccelerationStructureCompactedSize && queryPool->GetAccelerationStructureResultBuffer() == nil)
				return nullptr;

			return queryPool;
		}

		TShared<EventQuery> MetalGpuDevice::CreateEventQuery()
		{
			return B3DMakeShared<MetalEventQuery>(*this);
		}

		TShared<GpuProgram> MetalGpuDevice::CreateGpuProgram(const GpuProgramCreateInformation& createInformation, GpuObjectCreateFlags flags)
		{
			TShared<MetalGpuProgram> program = B3DMakeShared<MetalGpuProgram>(*this, createInformation);

			if (!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
				program->Initialize();

			return program;
		}

		TShared<GpuGraphicsPipelineState> MetalGpuDevice::CreateGpuGraphicsPipelineState(const GpuGraphicsPipelineStateCreateInformation& createInformation, GpuObjectCreateFlags flags)
		{
			TShared<MetalGpuGraphicsPipelineState> pipelineState = B3DMakeShared<MetalGpuGraphicsPipelineState>(*this, createInformation);

			if (!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
				pipelineState->Initialize();

			return pipelineState;
		}

		TShared<GpuComputePipelineState> MetalGpuDevice::CreateGpuComputePipelineState(const GpuComputePipelineStateCreateInformation& createInformation, GpuObjectCreateFlags flags)
		{
			TShared<MetalGpuComputePipelineState> pipelineState = B3DMakeShared<MetalGpuComputePipelineState>(*this, createInformation);

			if (!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
				pipelineState->Initialize();

			return pipelineState;
		}

		TShared<GpuPipelineParameterLayout> MetalGpuDevice::CreateGpuPipelineParameterLayout(const GpuPipelineParameterLayoutCreateInformation& createInformation)
		{
			return B3DMakeShared<MetalGpuPipelineParameterLayout>(*this, createInformation);
		}

		TShared<GpuPipelineParameterSetLayout> MetalGpuDevice::CreateGpuPipelineParameterSetLayout(const GpuProgramParameterDescription& parameterDescription, const TShared<GpuResourceTableLayout>& resourceTableLayout, u32 tableIndex)
		{
			return B3DMakeShared<MetalGpuPipelineParameterSetLayout>(parameterDescription, resourceTableLayout,
				tableIndex);
		}

		TUnique<GpuParameterSetPool> MetalGpuDevice::CreateParameterSetPool(const GpuParameterSetPoolCreateInformation& createInformation)
		{
			return B3DMakeUnique<MetalGpuParameterSetPool>(*this, createInformation);
		}

		TShared<GpuTimelineFence> MetalGpuDevice::CreateTimelineFence()
		{
			return B3DMakeShared<MetalGpuTimelineFence>(*this);
		}

		void MetalGpuDevice::ConvertProjectionMatrix(const Matrix4& input, Matrix4& output)
		{
			// Metal clip space matches D3D (y-up, z in [0, 1])
			output = input;
		}

		GpuUniformBufferInformation MetalGpuDevice::GenerateUniformBufferInformation(const String& name, TArray<GpuUniformBufferMemberInformation>& inOutUniforms)
		{
			// MSL is generated from SPIR-V with std140 uniform layout, so packing matches VulkanGpuDevice
			GpuUniformBufferInformation bufferInformation;
			bufferInformation.Size = 0;
			bufferInformation.IsShareable = true;
			bufferInformation.Name = name;
			bufferInformation.Slot = 0;
			bufferInformation.Set = 0;

			for (auto& member : inOutUniforms)
			{
				u32 size;
				if (member.Type == GPDT_STRUCT)
				{
					// std140 aligns structs to 16 bytes and pads their size to a multiple of 16
					size = Math::DivideAndRoundUp(member.ElementSize, 16u) * 4;
					bufferInformation.Size = Math::DivideAndRoundUp(bufferInformation.Size, 4u) * 4;
				}
				else
					size = GpuBackendUtility::CalcStd140MemberSizeAndOffset(member.Type, member.ArraySize, bufferInformation.Size);

				member.ElementSize = size;
				member.ArrayElementStride = size;
				member.CpuOffset = bufferInformation.Size;
				member.GpuOffset = 0;
				bufferInformation.Size += size * member.ArraySize;
				member.ParentUniformBufferSlot = 0;
				member.ParentUniformBufferSet = 0;
			}

			if (bufferInformation.Size % 4 != 0)
				bufferInformation.Size += (4 - (bufferInformation.Size % 4));

			return bufferInformation;
		}

		float MetalGpuDevice::ConvertTimestampToMilliseconds(u64 timestamp)
		{
			if (mTimestampFrequency == 0)
				return 0.0f;

			return (float)((double)timestamp * 1000.0 / (double)mTimestampFrequency);
		}

		void MetalGpuDevice::WaitUntilIdle()
		{
			// The submit thread only exists from the end of Initialize() to the start of destruction
			if (mSubmitThread == nullptr)
			{
				ExecuteWaitUntilIdle();
				return;
			}

			GetSubmitThread().WaitUntilIdle();
		}

		void MetalGpuDevice::ExecuteSubmit(GpuQueue& queue, const TShared<GpuCommandBuffer>& commandBuffer, const GpuQueueFenceValues& queueWaits,
			TArrayView<const GpuTimelineFenceAndValue> waitFences, TArrayView<const GpuTimelineFenceAndValue> signalFences)
		{
			MetalGpuQueue& metalQueue = static_cast<MetalGpuQueue&>(queue);
			MetalGpuCommandBuffer& metalCommandBuffer = static_cast<MetalGpuCommandBuffer&>(*commandBuffer);
			metalCommandBuffer.ExecuteSubmitOnSubmitThread(metalQueue, queueWaits, waitFences, signalFences);
		}

		void MetalGpuDevice::ExecutePageMappings(TArrayView<const GpuPageMapping> mappings, const GpuTimelineFenceAndValue& signalFence)
		{
			// Without RSC_VIRTUAL_BUFFERS no page table makes mappings
			if (!B3D_ENSURE_LOG(mPageMappingCommandQueue != nil, "The Metal device doesn't support page mappings."))
				return;

			id<MTLSharedEvent> signalEvent = signalFence.Fence != nullptr ? static_cast<MetalGpuTimelineFence&>(*signalFence.Fence).GetSharedEvent() : nil;
			if (!B3D_ENSURE_LOG(signalEvent != nil, "Cannot execute page mappings without an event to signal."))
				return;

			FrameAllocatorScope frameScope;
			FrameVector<MTL4UpdateSparseBufferMappingOperation> bufferOperations;
			FrameVector<MTL4UpdateSparseTextureMappingOperation> textureOperations;
			bufferOperations.reserve(mappings.size());
			textureOperations.reserve(mappings.size());

			// Commits the residency of page heaps created since the last submission, before the mappings refer to them
			mHeapAllocator->GetResidencySet().Commit([this, mappings, signalEvent, &signalFence, &bufferOperations, &textureOperations]()
			{
				// Consecutive mappings of one resource to one heap are one update. Mappings are only grouped while consecutive, so they execute
				// in the order they were made.
				bool hasTextureMappings = false;
				for (u32 mappingIndex = 0; mappingIndex < (u32)mappings.size(); mappingIndex++)
				{
					const GpuPageMapping& mapping = mappings[mappingIndex];

					IGpuImageResource* const imageResource = mapping.Resource->AsImage();
					MetalImage* const image = static_cast<MetalImage*>(imageResource);
					if (image != nullptr)
					{
						if (B3D_ENSURE(image->IsSparse()))
							AddTextureMappingOperations(mapping, static_cast<MetalSparseImage*>(image)->GetPageLayout(), textureOperations);
					}
					else
					{
						// Sparse tiles are pages, see RSC_VIRTUAL_BUFFERS
						MTL4UpdateSparseBufferMappingOperation operation;
						operation.mode = mapping.Heap != nullptr ? MTLSparseTextureMappingModeMap : MTLSparseTextureMappingModeUnmap;
						operation.bufferRange = NSMakeRange(mapping.Pages.FirstPageIndex, mapping.Pages.PageCount);
						operation.heapOffset = mapping.Heap != nullptr ? mapping.FirstHeapPageIndex : 0;

						bufferOperations.push_back(operation);
					}

					const bool isLastOfGroup = mappingIndex + 1 == (u32)mappings.size() || mappings[mappingIndex + 1].Resource != mapping.Resource || mappings[mappingIndex + 1].Heap != mapping.Heap;
					if (!isLastOfGroup)
						continue;

					// Unmapping takes no heap
					id<MTLHeap> heap = mapping.Heap != nullptr ? ToMetalGpuHeap(mapping.Heap).Heap : nil;
					if (image != nullptr)
					{
						if (!textureOperations.empty())
						{
							[mPageMappingCommandQueue updateTextureMappings:image->GetMetalHandle() heap:heap operations:textureOperations.data() count:textureOperations.size()];
							hasTextureMappings = true;
						}

						textureOperations.clear();
					}
					else
					{
						id<MTLBuffer> buffer = static_cast<MetalBuffer*>(mapping.Resource->AsBuffer())->GetMetalHandle();
						[mPageMappingCommandQueue updateBufferMappings:buffer heap:heap operations:bufferOperations.data() count:bufferOperations.size()];
						bufferOperations.clear();
					}
				}

				// Metal documents a barrier against MTLStageResourceState only for texture mappings, so buffer mappings are ordered by the
				// event alone
				if (hasTextureMappings)
					EncodePageMappingBarrier(signalFence);

				// Submissions that access the changed pages wait for the event on their own queue
				[mPageMappingCommandQueue signalEvent:signalEvent value:signalFence.Value];
			});

			mLastPageMappingSignal = signalFence;
		}

		void MetalGpuDevice::EncodePageMappingBarrier(const GpuTimelineFenceAndValue& signalFence)
		{
			// TODO - Risk: Whether this barrier orders anything is unverified. The encoder has no dispatches, and the work that reads the mapped
			// textures runs on other queues, which only wait for the event. Apple's "issue a barrier against MTLStageResourceState" may mean a
			// barrier in the consuming encoders instead, which would mean emitting it when a texture is first used after mappings (for example
			// through the transition waits on the page mapping fence). Confirm on darwin CI with validation enabled before relying on it.

			// The memory of an allocator can be reused once the GPU finished the barrier recorded with it
			const u64 completedFenceValue = signalFence.Fence->GetCompletedValue();
			PageMappingBarrierAllocator* barrierAllocator = nullptr;
			for (PageMappingBarrierAllocator& entry : mPageMappingBarrierAllocators)
			{
				if (entry.FenceValue <= completedFenceValue)
				{
					[entry.Allocator reset];
					barrierAllocator = &entry;
					break;
				}
			}

			if (barrierAllocator == nullptr)
			{
				PageMappingBarrierAllocator newAllocator;
				newAllocator.Allocator = [mMetalDevice newCommandAllocator];
				if (newAllocator.Allocator == nil)
				{
					B3D_LOG(Fatal, LogRenderBackend, "Failed to create a Metal command allocator for page mappings.");
					return;
				}

				mPageMappingBarrierAllocators.Add(newAllocator);
				barrierAllocator = &mPageMappingBarrierAllocators.Back();
			}

			barrierAllocator->FenceValue = signalFence.Value;

			// Work committed to the queue after the barrier, the signal of the page mapping fence included, waits for the mappings
			[mPageMappingBarrierCommandBuffer beginCommandBufferWithAllocator:barrierAllocator->Allocator];
			id<MTL4ComputeCommandEncoder> encoder = [mPageMappingBarrierCommandBuffer computeCommandEncoder];
			[encoder barrierAfterQueueStages:MTLStageResourceState beforeStages:MTLStageDispatch visibilityOptions:MTL4VisibilityOptionDevice];
			[encoder endEncoding];
			[mPageMappingBarrierCommandBuffer endCommandBuffer];

			id<MTL4CommandBuffer> commandBuffers[1] = { mPageMappingBarrierCommandBuffer };
			[mPageMappingCommandQueue commit:commandBuffers count:1];
		}

		void MetalGpuDevice::RefreshCompletionState(GpuQueue& queue, bool forceWait, u64 lastFenceValue)
		{
			static_cast<MetalGpuQueue&>(queue).RefreshCompletionState(forceWait, lastFenceValue);
		}

		u64 MetalGpuDevice::GetLastSubmittedFenceValue(const GpuQueue& queue) const
		{
			return static_cast<const MetalGpuQueue&>(queue).GetLastCommittedEventValue();
		}

		u64 MetalGpuDevice::GetNextSubmitFenceValue(const GpuQueue& queue) const
		{
			return static_cast<const MetalGpuQueue&>(queue).GetNextSubmissionEventValue();
		}

		void MetalGpuDevice::ExecuteWaitUntilIdle()
		{
			for (u32 typeIndex = 0; typeIndex < GQT_COUNT; typeIndex++)
			{
				const GpuQueueType queueType = (GpuQueueType)typeIndex;
				const u32 queueCount = GetQueueCount(queueType);
				for (u32 queueIndex = 0; queueIndex < queueCount; queueIndex++)
				{
					TShared<GpuQueue> queue = GetQueue(queueType, queueIndex);
					if (queue)
						static_cast<MetalGpuQueue&>(*queue).ExecuteWaitUntilIdle();
				}
			}

			// Page mappings execute on a queue of their own
			if (mLastPageMappingSignal.Fence != nullptr)
				mLastPageMappingSignal.Fence->Wait(mLastPageMappingSignal.Value);
		}

		void MetalGpuDevice::ExecuteWaitUntilIdle(GpuQueue& queue)
		{
			static_cast<MetalGpuQueue&>(queue).ExecuteWaitUntilIdle();
		}

		u32 MetalGpuDevice::AllocateVisibilityResultSlots(u32 count)
		{
			Lock lock(mQueryAllocationMutex);
			return mVisibilityResultSlots.Allocate(count);
		}

		void MetalGpuDevice::FreeVisibilityResultSlots(u32 firstSlot, u32 count)
		{
			Lock lock(mQueryAllocationMutex);
			mVisibilityResultSlots.Free(firstSlot, count);
		}

		u32 MetalGpuDevice::AllocateCounterHeapSlots(u32 count, __strong id<MTL4CounterHeap>& outCounterHeap)
		{
			if (!B3D_ENSURE_LOG(count > 0 && count <= kCounterHeapSlotCount, "Cannot reserve {0} timestamp counter heap slots, a heap holds at most {1}.", count, kCounterHeapSlotCount))
				return RangeAllocator::kInvalidIndex;

			Lock lock(mQueryAllocationMutex);
			for (CounterHeap& counterHeap : mCounterHeaps)
			{
				const u32 firstSlot = counterHeap.Slots.Allocate(count);
				if (firstSlot != RangeAllocator::kInvalidIndex)
				{
					outCounterHeap = counterHeap.Heap;
					return firstSlot;
				}
			}

			MTL4CounterHeapDescriptor* descriptor = [[MTL4CounterHeapDescriptor alloc] init];
			descriptor.type = MTL4CounterHeapTypeTimestamp;
			descriptor.count = kCounterHeapSlotCount;

			NSError* error = nil;
			id<MTL4CounterHeap> heap = [mMetalDevice newCounterHeapWithDescriptor:descriptor error:&error];
			if (heap == nil)
			{
				B3D_LOG(Error, LogRenderBackend, "Failed to create a timestamp counter heap: {0}",
					error ? String([[error localizedDescription] UTF8String]) : String("No error details were provided."));
				return RangeAllocator::kInvalidIndex;
			}

			mCounterHeaps.Add(CounterHeap());
			CounterHeap& counterHeap = mCounterHeaps.Back();
			counterHeap.Heap = heap;

			outCounterHeap = heap;
			return counterHeap.Slots.Allocate(count);
		}

		void MetalGpuDevice::FreeCounterHeapSlots(id<MTL4CounterHeap> counterHeap, u32 firstSlot, u32 count)
		{
			Lock lock(mQueryAllocationMutex);

			auto iterator = std::find_if(mCounterHeaps.Begin(), mCounterHeaps.End(), [counterHeap](const CounterHeap& entry) { return entry.Heap == counterHeap; });
			if (!B3D_ENSURE(iterator != mCounterHeaps.End()))
				return;

			iterator->Slots.Free(firstSlot, count);
		}

		TShared<SamplerState> MetalGpuDevice::CreateSamplerState(const SamplerStateCreateInformation& createInformation, GpuObjectCreateFlags flags)
		{
			TShared<MetalSamplerState> samplerState = B3DMakeShared<MetalSamplerState>(*this, createInformation);

			if (!flags.IsSet(GpuObjectCreateFlag::DeferredInitialize))
				samplerState->Initialize();

			return samplerState;
		}
	} // namespace render
} // namespace b3d
