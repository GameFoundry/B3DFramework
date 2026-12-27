//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "B3DGpuBarriers.h"
#include "B3DGpuParameterSetPool.h"
#include "B3DGpuQueries.h"
#include "B3DGpuTimelineFence.h"
#include "B3DPrerequisites.h"
#include "B3DSamplerState.h"
#include "B3DGpuCompletionTracker.h"
#include "B3DGpuQueue.h"
#include "B3DGpuSubmitThread.h"
#include "B3DGpuWorkContext.h"

#include "B3DGpuSplitBarrier.h"
#include "B3DGpuMemoryDefragmenter.h"
#include "B3DGpuMemoryManager.h"

namespace b3d::render
{
	class GpuQueryPool;
	class GpuCommandBufferPoolRing;
	class GpuBuffer;
	class Texture;
}

namespace b3d
{
	class GpuPipelineParameterSetLayout;
	class GpuCommandCapture;
	class GpuTransferQueue;
	class GpuAsyncUploader;
	class IGpuLoader;
	class GpuPageMappingQueue;
	struct GpuPageMapping;
	struct GpuMemoryRequirements;
	struct GpuAllocation;
	struct SamplerStateCreateInformation;
	struct TextureCreateInformation;
	struct TextureCopyInformation;
	struct TextureBlitInformation;

	namespace render
	{
		struct GpuCommandBufferPoolCreateInformation;
		class GpuCommandBufferPool;
		class GpuVertexInput;
		class GpuVertexInputManager;
		struct GpuVertexInputLayout;
		class GpuAccelerationStructure;
		class GpuShaderBindingTable;
	}

	struct GpuPipelineParameterLayoutCreateInformation;
	struct GpuResourceTableLayout;
	struct GpuProgramBytecode;
	struct GpuBufferCreateInformation;
	struct GpuProgramCreateInformation;
	struct GpuComputePipelineStateCreateInformation;
	struct GpuGraphicsPipelineStateCreateInformation;
	struct GpuRayTracingPipelineStateCreateInformation;
	struct GpuShaderBindingTableCreateInformation;
	struct GpuAccelerationStructureSizes;
	struct GpuAccelerationStructureCreateInformation;
	struct GpuAccelerationStructureInputs;
	struct GpuRayTracingInstance;
	struct GpuSerializedAccelerationStructureInformation;

	/** @addtogroup GpuBackend
	 *  @{
	 */

	/**
	 * Provides access to a particular GPU device.
	 *
	 * @note	Thread safe.
	 */
	class GpuDevice
	{
	public:
		B3D_EXPORT virtual ~GpuDevice();

		/** Initializes the GpuDevice. Should be called after construction but before any other operations. */
		virtual bool Initialize() = 0;

		/** Returns true if Initialize() has been called. */
		virtual bool IsInitialized() const = 0;

		virtual const GpuDeviceCapabilities& GetCapabilities() const = 0;

		/**
		 * Returns the stages the device has: every stage except the ray tracing shader stages without RSC_RAY_TRACING_PIPELINE, rays
		 * traced in the vertex, fragment and compute shader stages without RSC_RAY_QUERY, and the acceleration structure build stages
		 * without RSC_ACCELERATION_STRUCTURES.
		 */
		B3D_EXPORT render::GpuStageFlags GetSupportedStageFlags() const;

		/** Returns information about available output devices and their video modes. */
		virtual const VideoModeInfo& GetVideoModeInfo() const = 0;

		/** Query if a GPU program language is supported (for example "hlsl", "glsl"). Thread safe. */
		virtual bool IsGpuProgramLanguageSupported(const StringView& language) const = 0;

		/** Returns the number of queues supported for the specific usage. */
		virtual u32 GetQueueCount(GpuQueueType type) const = 0;

		/** Retrieves a queue with the specified usage and index. */
		virtual TShared<GpuQueue> GetQueue(GpuQueueType type, u32 index) const = 0;

		/** Invokes the callback for every queue on the device, across all queue types. */
		B3D_EXPORT void DoForEachQueue(const std::function<void(GpuQueue&)>&& callback) const;

		/**
		 * Presents the back-buffer image from the provided window onto the window, on the first graphics queue. See
		 * GpuQueue::PresentRenderWindow().
		 *
		 * @param	renderWindow		Window whose back-buffer to present.
		 * @param	syncMask			Optional synchronization mask that determines if the present operation
		 *								depends on command buffers submitted on other queues.
		 *
		 * @note	Render thread only.
		 */
		B3D_EXPORT void PresentRenderWindow(const TShared<render::RenderWindow>& renderWindow, GpuQueueMask syncMask = GpuQueueMask::kAll);

		/** Blocks the calling thread until all operations on the device finish. */
		virtual void WaitUntilIdle() = 0;

		/**
		 * Returns the submit thread responsible for executing queue submit and present operations for this device.
		 * Only valid once the device has started up, and until it shuts down.
		 */
		render::GpuSubmitThread& GetSubmitThread() const
		{
			B3D_ASSERT(mSubmitThread != nullptr);
			return *mSubmitThread;
		}

		/** Returns true if the submit thread is running. It doesn't run during device startup and shutdown. */
		bool HasSubmitThread() const { return mSubmitThread != nullptr; }

		/**
		 * Returns the queue that uploads CPU data to buffers and textures. Like the submit thread, only valid once the device has started
		 * up, and until it shuts down. Thread safe.
		 */
		GpuTransferQueue& GetTransferQueue() const
		{
			B3D_ASSERT(mTransferQueue != nullptr);
			return *mTransferQueue;
		}

		/** Uploads to idle buffer ranges and texture mip levels. Render thread only, while the device is running. */
		GpuAsyncUploader& GetAsyncUploader() const
		{
			B3D_ASSERT(mAsyncUploader != nullptr);
			return *mAsyncUploader;
		}

		/**
		 * Returns the queue that maps and unmaps the pages of virtual buffers and textures on this device (see GpuPageTable). Thread safe.
		 */
		GpuPageMappingQueue& GetPageMappingQueue() const
		{
			B3D_ASSERT(mPageMappingQueue != nullptr);
			return *mPageMappingQueue;
		}

		/**
		 * Starts a new frame. Call before recording the frame's GPU work and pair with EndFrame(). Render thread only.
		 * Backend overrides must call the base implementation.
		 */
		B3D_EXPORT virtual void BeginFrame();

		/**
		 * Ends the frame started by BeginFrame(). Call once all command buffers for the frame are queued for submission, including those
		 * other threads recorded in the frame if they access the bindless heaps (see GpuBindlessHeaps).
		 * May block until the GPU finishes the previous frame. Flushes virtual memory mappings, transfer operations and async uploads. 
		 * Textures and buffers may move due to defragmentation unless protected by a GpuRelocationLock. Render thread only.
		 */
		B3D_EXPORT void EndFrame();

		/** Returns the subsystem that moves textures and buffers in persistent GPU memory. */
		GpuMemoryDefragmenter& GetMemoryDefragmenter() { return mMemoryDefragmenter; }

		/** Returns the manager that owns the device's GPU memory and decides which memory type each resource is placed in. Thread safe. */
		GpuMemoryManager& GetMemoryManager() const { return *mMemoryManager; }

		/************************************************************************/
		/* 								CREATION METHODS                   		*/
		/************************************************************************/

		/**
		 * Compiles the GPU program to an intermediate bytecode format. The bytecode can be cached and used for
		 * quicker compilation/creation of GPU programs. 
		 */
		B3D_EXPORT virtual TShared<GpuProgramBytecode> CompileGpuProgramBytecode(const GpuProgramCreateInformation& createInformation) const;

		/** Creates a command buffer pool that may be used for allocating command buffers. */
		virtual TShared<render::GpuCommandBufferPool> CreateGpuCommandBufferPool(const render::GpuCommandBufferPoolCreateInformation& createInformation) = 0;

		/**
		 * Creates a new GPU texture whose memory comes from the device's persistent allocator for its memory type.
		 *
		 * @param	createInformation	Object describing the texture to create.
		 * @param	flags				Creation flags. @see GpuObjectCreateFlag
		 */
		B3D_EXPORT TShared<render::Texture> CreateTexture(const TextureCreateInformation& createInformation, GpuObjectCreateFlags flags = GpuObjectCreateFlag::None);

		/**
		 * Creates a new GPU texture at the provided allocation.
		 *
		 * A pending allocation allocates from its allocator, including whenever the texture recreates its native resource.
		 * An allocation with memory fixes the texture to that memory, which must satisfy GpuMemoryManager::GetMemoryRequirements() for
		 * @p createInformation.
		 *
		 * @param	createInformation	Object describing the texture to create.
		 * @param	allocation			Memory the texture is created at. Must not be empty.
		 * @param	flags				Creation flags. @see GpuObjectCreateFlag
		 * @return						Created texture, or null if @p allocation is not valid for @p createInformation.
		 */
		B3D_EXPORT TShared<render::Texture> CreateTexture(const TextureCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags = GpuObjectCreateFlag::None);

		/**
		 * Creates a new GPU buffer whose memory comes from the device's persistent allocator for its memory type. Use
		 * GpuWorkContext::CreateScratchGpuBuffer for short-lived buffers backed by a context's scratch allocator.
		 *
		 * @param	createInformation	Object describing the buffer to create.
		 * @param	flags				Creation flags. @see GpuObjectCreateFlag
		 */
		B3D_EXPORT TShared<render::GpuBuffer> CreateGpuBuffer(const GpuBufferCreateInformation& createInformation, GpuObjectCreateFlags flags = GpuObjectCreateFlag::None);

		/**
		 * Creates a new GPU buffer at the provided allocation. Allocation rules match
		 * CreateTexture(const TextureCreateInformation&, const GpuAllocation&, GpuObjectCreateFlags).
		 *
		 * @param	createInformation	Object describing the buffer to create.
		 * @param	allocation			Memory the buffer is created at. Must not be empty.
		 * @param	flags				Creation flags. @see GpuObjectCreateFlag
		 * @return						Created buffer, or null if @p allocation is not valid for @p createInformation.
		 */
		B3D_EXPORT TShared<render::GpuBuffer> CreateGpuBuffer(const GpuBufferCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags = GpuObjectCreateFlag::None);

		/**
		 * Creates an acceleration structure whose memory comes from the device's persistent allocator. Build it with
		 * render::GpuCommandBuffer::BuildAccelerationStructures().
		 *
		 * @param	createInformation	Object describing the structure to create.
		 * @return						Created structure, or null, with the reason logged, if the device doesn't support acceleration
		 *								structures or @p createInformation is invalid.
		 */
		B3D_EXPORT TShared<render::GpuAccelerationStructure> CreateGpuAccelerationStructure(const GpuAccelerationStructureCreateInformation& createInformation);

		/**
		 * Returns the memory an acceleration structure with @p inputs needs, and the scratch memory its build needs. Thread safe.
		 *
		 * @param	inputs		Contents of the acceleration structure. Buffers are only inspected, not read.
		 * @param	outSizes	Receives the sizes. Zero if the call fails.
		 * @return				False, with the reason logged, if the device doesn't support acceleration structures or the inputs are invalid.
		 */
		B3D_EXPORT virtual bool GetAccelerationStructureSizes(const GpuAccelerationStructureInputs& inputs, GpuAccelerationStructureSizes& outSizes) const;

		/**
		 * Reads the description of serialized acceleration structure data (see render::GpuCommandBuffer::SerializeAccelerationStructure()),
		 * and checks that this device can deserialize it. Data serialized on another GPU, or with another driver version, usually can't
		 * be deserialized. Thread safe.
		 *
		 * @param	data			Serialized data.
		 * @param	outInformation	Receives the description of the data. Zero if the call fails.
		 * @return					True if this device can deserialize the data. False if it can't, and False, with the reason logged, if the
		 *							device doesn't support serialization or @p data is smaller than its header reports.
		 */
		B3D_EXPORT virtual bool GetSerializedAccelerationStructureInformation(TArrayView<const u8> data, GpuSerializedAccelerationStructureInformation& outInformation) const;

		/**
		 * Converts @p instances to the layout top level acceleration structure builds read, see GpuAccelerationStructureInputs::InstanceBuffer.
		 * Thread safe.
		 *
		 * @param	instances		Instances to convert. Their bottom level structures, if any, must stay alive while the call runs.
		 * @param	destination		Memory that receives the instances, GpuRayTracingCapabilities::InstanceSize bytes each.
		 * @return					False, with the reason logged, if the device doesn't support acceleration structures or an instance is
		 *							invalid. Nothing is written then.
		 */
		B3D_EXPORT virtual bool WriteRayTracingInstances(TArrayView<const GpuRayTracingInstance> instances, void* destination) const;

		/**
		 * Writes the native reference of each structure in @p bottomLevels to @p destination, 8 bytes each, in order. A shader passes a
		 * reference to WriteRayTracingInstance() (RayTracingInstances.bslinc) to place the structure in a top level structure. A null entry
		 * writes the reference of no structure, which makes the instance empty. A reference stays valid for as long as the structure exists.
		 * Thread safe.
		 *
		 * @param	bottomLevels	Bottom level structures. Must stay alive while the call runs.
		 * @param	destination		Memory that receives the references, at least 8 bytes per structure. May be write-combined.
		 * @return					False, with the reason logged, if the device doesn't support acceleration structures or a structure is
		 *							not a bottom level structure. Nothing is written then.
		 */
		B3D_EXPORT virtual bool WriteAccelerationStructureReferences(TArrayView<const render::GpuAccelerationStructure* const> bottomLevels, void* destination) const;

		/**
		 * Creates a new sampler state, or returns an existing one if one with the same create information was already created.
		 *
		 * @param	createInformation		Object describing the sampler state to create.
		 */
		B3D_EXPORT virtual TShared<SamplerState> FindOrCreateSamplerState(const SamplerStateCreateInformation& createInformation);

		/** Returns the cache of the vertex input objects created on this device. */
		render::GpuVertexInputManager& GetVertexInputManager() const { return *mVertexInputManager; }

		/**
		 *  Creates a sampler state.
		 *
		 * @param	createInformation		Object describing the sampler state to create.
		 * @param	flags					Creation flags. @see GpuObjectCreateFlag
		 */
		virtual TShared<SamplerState> CreateSamplerState(const SamplerStateCreateInformation& createInformation, GpuObjectCreateFlags flags = GpuObjectCreateFlag::None) = 0;

		/**
		 * Creates a new query pool. Returns null if the device does not support queries of the requested type, or cannot create the pool.
		 *
		 * @param	createInformation		Object describing the query pool to create.
		 */
		virtual TShared<render::GpuQueryPool> CreateQueryPool(const render::GpuQueryPoolCreateInformation& createInformation) = 0;

		/** Create a new event query. */
		virtual TShared<render::EventQuery> CreateEventQuery() = 0;

		/**
		 * Creates a new GPU program using the provided source code. If compilation fails or program is not supported
		 * GpuProgram::IsCompiled() will return false, and you will be able to retrieve the error message via GpuProgram::GetCompileErrorMessage().
		 *
		 * @param	createInformation		Object describing the program to create.
		 * @param	flags					Creation flags. @see GpuObjectCreateFlag
		 */
		virtual TShared<GpuProgram> CreateGpuProgram(const GpuProgramCreateInformation& createInformation, GpuObjectCreateFlags flags = GpuObjectCreateFlag::None) = 0;

		/**
		 * Creates a graphics pipeline.
		 *
		 * @param	createInformation		Object describing the pipeline to create.
		 * @param	flags					Creation flags. @see GpuObjectCreateFlag
		 */
		virtual TShared<GpuGraphicsPipelineState> CreateGpuGraphicsPipelineState(const GpuGraphicsPipelineStateCreateInformation& createInformation, GpuObjectCreateFlags flags = GpuObjectCreateFlag::None) = 0;

		/**
		 * Creates a compute pipeline.
		 *
		 * @param	createInformation		Object describing the pipeline to create.
		 * @param	flags					Creation flags. @see GpuObjectCreateFlag
		 */
		virtual TShared<GpuComputePipelineState> CreateGpuComputePipelineState(const GpuComputePipelineStateCreateInformation& createInformation, GpuObjectCreateFlags flags = GpuObjectCreateFlag::None) = 0;

		/**
		 * Creates a ray tracing pipeline. Thread safe.
		 *
		 * @param	createInformation		Object describing the pipeline to create.
		 * @param	flags					Creation flags. @see GpuObjectCreateFlag
		 * @return							Created pipeline, or null, with the reason logged, if the device doesn't support ray tracing
		 *									pipelines or @p createInformation is invalid.
		 */
		B3D_EXPORT TShared<GpuRayTracingPipelineState> CreateGpuRayTracingPipelineState(const GpuRayTracingPipelineStateCreateInformation& createInformation, GpuObjectCreateFlags flags = GpuObjectCreateFlag::None);

		/**
		 * Creates a shader binding table, the records that pick the programs of a ray tracing pipeline that run for each ray. Run it with
		 * render::GpuCommandBuffer::DispatchRays(). Thread safe.
		 *
		 * @param	createInformation		Object describing the table to create.
		 * @return							Created table, or null, with the reason logged, if the device doesn't support ray tracing pipelines
		 *									or @p createInformation is invalid.
		 */
		B3D_EXPORT TShared<render::GpuShaderBindingTable> CreateGpuShaderBindingTable(const GpuShaderBindingTableCreateInformation& createInformation);

		/**
		 * Creates a pipeline layout from a set of GPU program parameter descriptions.
		 *
		 * @param	createInformation		Object describing the layout to create.
		 */
		virtual TShared<GpuPipelineParameterLayout> CreateGpuPipelineParameterLayout(const GpuPipelineParameterLayoutCreateInformation& createInformation) = 0;

		/**
		 * Creates a single GPU pipeline parameter set layout from a parameter description.
		 *
		 * @param	parameterDescription	Description of parameters in the set.
		 * @param	resourceTableLayout		Optional reflected resource-table layout from a compiled program that backs
		 *									the set. Backends that pack descriptors at compiler-chosen offsets consume it
		 *									together with @p tableIndex - to place descriptors exactly where the shader 
		 *									reads them; other backends ignore it. Null when no compiled program backs the 
		 *									set (engine-authored layouts).
		 * @param	tableIndex				Index of the child descriptor table backing the set within
		 *									@p resourceTableLayout (an index into GpuResourceTableLayout::Tables). Only
		 *									meaningful when @p resourceTableLayout is non-null; ~0u otherwise.
		 * @return							The created set layout.
		 */
		virtual TShared<GpuPipelineParameterSetLayout> CreateGpuPipelineParameterSetLayout(const GpuProgramParameterDescription& parameterDescription, const TShared<GpuResourceTableLayout>& resourceTableLayout = nullptr, u32 tableIndex = ~0u) = 0;

		/**
		 * Maps a shader register to the parameter slot value this backend uses in parameter descriptions and set
		 * layouts. Engine-authored parameter descriptions must assign slots through this mapping to remain
		 * slot-compatible with shader-reflected layouts, which may encode more than the register index into the slot
		 * value (e.g. the register class).
		 *
		 * Backends that don't encode the class use the register index as the slot, so register indices within one set
		 * must be unique across all register classes.
		 */
		virtual u32 GetParameterSlot(ShaderRegisterClass registerClass, u32 registerIndex) const { return registerIndex; }

		/**
		 * Creates a parameter set pool for allocating GPU parameter sets.
		 *
		 * @param	createInformation	Pool configuration including mode and capacity limits.
		 * @return						Created parameter set pool.
		 */
		virtual TUnique<GpuParameterSetPool> CreateParameterSetPool(const GpuParameterSetPoolCreateInformation& createInformation) = 0;

		/** Creates a timeline fence that can be signaled when command buffer execution finishes. */
		virtual TShared<GpuTimelineFence> CreateTimelineFence() = 0;

		/**
		 * Creates an object that connects the release of a split barrier with its acquire. See
		 * render::GpuCommandBuffer::ReleaseBarriers(). Thread safe.
		 *
		 * @param	releaseQueue	Type of the queue the release is recorded for. Empty if it matches @p acquireQueue.
		 * @param	acquireQueue	Type of the queue the acquire is recorded for. Empty if it matches @p releaseQueue. If both are
		 *							empty, the halves are recorded for one queue of any type, which is the common case.
		 */
		B3D_EXPORT virtual TShared<render::GpuSplitBarrier> CreateSplitBarrier(TOptional<GpuQueueType> releaseQueue = {}, TOptional<GpuQueueType> acquireQueue = {});

		/** Returns the index of the current frame, as advanced by EndFrame(). Thread safe. */
		u64 GetFrameIndex() const { return mFrameCompletionTracker.GetCurrentMarker(); }

		/** Returns the bindless heaps of the device, or null if the device doesn't support bindless resources. Thread safe. */
		GpuBindlessHeaps* GetBindlessHeaps() const { return mBindlessHeaps.get(); }

		/**
		 * Keeps @p resource alive until a matching UnpinResource() completes, even if it is destroyed. For native resources that GPU
		 * reads without command buffers tracking them, (e.g. through a bindless heap). Thread safe.
		 */
		B3D_EXPORT void PinResource(IGpuResource& resource);

		/** Releases a pin taken by PinResource(), once the current frame completes on the GPU. Thread safe. */
		B3D_EXPORT void UnpinResource(IGpuResource& resource);

		/************************************************************************/
		/* 								UTILITY METHODS                    		*/
		/************************************************************************/

		/** Contains a default matrix into a matrix suitable for use by this specific render system. */
		virtual void ConvertProjectionMatrix(const Matrix4& input, Matrix4& output) = 0;

		/**
		 * Generates a uniform buffer description and calculates per-uniform offsets for the provided buffer members.
		 * The generated offsets are GPU backend specific.
		 *
		 * @param	name			Name to assign the uniform block.
		 * @param	inOutUniforms	List of members in the uniform buffer. Only name, type and array size fields need to be
		 * 							populated, the rest will be populated when the method returns. If a parameter is a struct
		 * 							then the elementSize field needs to be populated with the size of the struct in bytes.
		 * @return					Descriptor for the uniform buffer holding the provided parameters as laid out by the
		 *							active GPU backend's layout.
		 */
		virtual GpuUniformBufferInformation GenerateUniformBufferInformation(const String& name, TArray<GpuUniformBufferMemberInformation>& inOutUniforms) = 0;

		/**
		 * Converts a GPU timestamp into a time in milliseconds.

		 * @param timestamp		Timestamp as the one retrieved from timestamp GPU query.
		 * @return				Time in milliseconds.
		 */
		virtual float ConvertTimestampToMilliseconds(u64 timestamp) = 0;

#if B3D_PROFILING_ENABLED
		/** Returns a clock reading for timestamps from the given queue type, or no value if calibration is unavailable. */
		virtual TOptional<GpuClockCalibration> GetClockCalibration(GpuQueueType queueType) const { return std::nullopt; }
#endif

		/**
		 * Explicit deleter for objects that derive from RenderProxy. By default render proxy objects provide a custom deleter that
		 * ensure they always get deleted on the render thread. But this behaviour is not always wanted (i.e. if creating a GPU object
		 * on a worker thread), in which case this deleter will be used.
		 */
		template <typename Type, typename MainAllocatorTag = DefaultAllocatorTag, typename PointerDataAllocatorTag = DefaultAllocatorTag>
		static TShared<Type> MakeSharedStandalone(Type* data)
		{
			auto fnStandaloneDeleter = [](render::RenderProxy* object)
			{
				if(!object->IsDestroyed())
					object->Destroy();

				B3DDelete<Type, MainAllocatorTag>((Type*)object);
			};

			return TShared<Type>(data, fnStandaloneDeleter, StdAlloc<Type, PointerDataAllocatorTag>());
		}

		/**
		 * @name Internal
		 * @{
		 */

		/**
		 * Serializes acquisition of relocation locks with native resource moves and replacements on this device.
		 * Hold the mutex from the lock count check through the exchange. If the transfer queue mutex is also
		 * needed, acquire it first. Never hold this mutex while waiting for a GPU copy.
		 */
		[[nodiscard]] Lock AcquireRelocationMutex() { return Lock(mRelocationMutex); }

		/**
		 * Releases the pins whose UnpinResource() frame completed on the GPU. EndFrame() does this every frame. Thread safe.
		 *
		 * @param	isGpuIdle	If true, releases every pin passed to UnpinResource(), whichever frame that was in. The GPU must be idle.
		 *						Backends pass true during destruction, once the bindless heaps are destroyed and while their resource
		 *						manager is still alive.
		 */
		B3D_EXPORT void ReleaseUnpinnedResources(bool isGpuIdle);

		/** @} */

	protected:
		friend class render::GpuVertexInputManager;

		B3D_EXPORT GpuDevice();

		/** Creates the transfer queue and async uploader. Call after creating the submit thread. */
		B3D_EXPORT void CreateTransferQueue();

		/**
		 * Shuts down the async uploader and discards transfers still queued on the transfer queue. Call once the device is idle,
		 * before destroying the submit thread.
		 */
		B3D_EXPORT void DestroyTransferQueue();

		/**
		 * Creates the loader that the async uploader offers each upload to before the generic loader. Null, the default, if the backend has
		 * none.
		 */
		B3D_EXPORT virtual TUnique<IGpuLoader> CreateNativeLoader();

		/**
		 * Creates a new GPU texture at @p allocation, which is pending or has memory that satisfies the texture's memory
		 * requirements. See CreateTexture(const TextureCreateInformation&, const GpuAllocation&, GpuObjectCreateFlags).
		 */
		virtual TShared<render::Texture> CreateTextureInternal(const TextureCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags) = 0;

		/**
		 * Creates a new GPU buffer at @p allocation, which is pending or has memory that satisfies the buffer's memory
		 * requirements. See CreateGpuBuffer(const GpuBufferCreateInformation&, const GpuAllocation&, GpuObjectCreateFlags).
		 */
		virtual TShared<render::GpuBuffer> CreateGpuBufferInternal(const GpuBufferCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags) = 0;

		/**
		 * Creates an acceleration structure described by @p createInformation, which is valid for the device. See
		 * CreateGpuAccelerationStructure(). Returns null by default: backends with RSC_ACCELERATION_STRUCTURES override it.
		 */
		B3D_EXPORT virtual TShared<render::GpuAccelerationStructure> CreateGpuAccelerationStructureInternal(const GpuAccelerationStructureCreateInformation& createInformation);

		/**
		 * Creates a ray tracing pipeline described by @p createInformation, which is valid for the device. See
		 * CreateGpuRayTracingPipelineState(). Returns null by default: backends with RSC_RAY_TRACING_PIPELINE override it.
		 */
		B3D_EXPORT virtual TShared<GpuRayTracingPipelineState> CreateGpuRayTracingPipelineStateInternal(const GpuRayTracingPipelineStateCreateInformation& createInformation, GpuObjectCreateFlags flags);

		/**
		 * Creates a shader binding table described by @p createInformation, which is valid for the device. See
		 * CreateGpuShaderBindingTable(). Returns null by default: backends with RSC_RAY_TRACING_PIPELINE override it.
		 */
		B3D_EXPORT virtual TShared<render::GpuShaderBindingTable> CreateGpuShaderBindingTableInternal(const GpuShaderBindingTableCreateInformation& createInformation);

		/**
		 * Creates the object mapping the vertex buffer elements of @p layout onto the inputs of a vertex shader, identified by @p id.
		 * Returns null if the backend cannot express the layout. Called by the vertex input manager, which caches the result.
		 */
		virtual render::GpuVertexInput* CreateVertexInput(u32 id, const render::GpuVertexInputLayout& layout) = 0;

		/**
		 * Takes ownership of the backend's bindless heaps and initializes them, creating the first native resource heap and the global
		 * samplers. Must be called once during device initialization, after the device can create sampler states. Returns false and
		 * destroys the heaps if initialization fails.
		 */
		B3D_EXPORT bool CreateBindlessHeaps(TUnique<GpuBindlessHeaps> heaps);

		/**
		 * Returns the initial and maximum resource heap capacities the backend should create the bindless heaps with, from the
		 * configuration and @p deviceMaximumCapacity, the most the device supports.
		 */
		B3D_EXPORT static void GetBindlessResourceCapacities(u32 deviceMaximumCapacity, u32& outCapacity, u32& outMaximumCapacity);

		/** Removes cached sampler states that nothing outside the cache references. Returns the number of removed sampler states. */
		B3D_EXPORT u32 EvictUnusedSamplerStates();

		friend class GpuBindlessHeaps;

		mutable UnorderedMap<SamplerStateCreateInformation, TShared<SamplerState>> mCachedSamplerStates;
		mutable Mutex mSamplerStateMutex;

		/** Cache of the vertex input objects created on this device. Backends destroy it before their resource manager. */
		TUnique<render::GpuVertexInputManager> mVertexInputManager;

		/** Thread responsible for executing queue submit and present operations. Constructed by backends that use one. */
		TUnique<render::GpuSubmitThread> mSubmitThread;

		/** See GetTransferQueue(). Created and destroyed through CreateTransferQueue() and DestroyTransferQueue(). */
		TUnique<GpuTransferQueue> mTransferQueue;
		TUnique<GpuAsyncUploader> mAsyncUploader;

		/**
		 * See GetPageMappingQueue(). Backends create their implementation during initialization. They clear it once the device is idle,
		 * before their resource manager is destroyed, and destroy it before their native device.
		 */
		TUnique<GpuPageMappingQueue> mPageMappingQueue;

		/**
		 * See GetMemoryManager(). Backends create their implementation during construction, before any resource is created. They destroy it
		 * once the GPU is idle and every resource placed in its memory is destroyed, after their resource manager and bindless heaps.
		 */
		TUnique<GpuMemoryManager> mMemoryManager;

		/**
		 * Completion tracker whose marker is the frame index, advanced by EndFrame(). Transient heap pools defer the destruction
		 * of released heaps against it.
		 */
		GpuFrameCompletionTracker mFrameCompletionTracker;

		/**
		 * Bindless heaps, created by backends that support bindless resources. Backends destroy them once the GPU is idle and the sampler
		 * state cache is cleared, before their native heaps and resource manager.
		 */
		TUnique<GpuBindlessHeaps> mBindlessHeaps;

	private:
		/** Pin waiting for the GPU to finish the frame it was released in. */
		struct PendingUnpin
		{
			PendingUnpin() = default;
			PendingUnpin(u64 frameIndex, IGpuResource* resource)
				: FrameIndex(frameIndex), Resource(resource)
			{ }

			u64 FrameIndex = 0; /**< Frame UnpinResource() was called in. */
			IGpuResource* Resource = nullptr;
		};

		GpuMemoryDefragmenter mMemoryDefragmenter;
		Mutex mRelocationMutex;

		TArray<PendingUnpin> mPendingUnpins; /**< In release order, so frame indices ascend. */
		Mutex mPendingUnpinMutex;
	};

	/** @} */

} // namespace b3d
