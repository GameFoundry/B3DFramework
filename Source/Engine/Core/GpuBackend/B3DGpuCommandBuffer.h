//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "B3DGpuDevice.h"
#include "B3DGpuBarriers.h"
#include "B3DGpuQueries.h"
#include "Image/B3DColor.h"
#include "Image/B3DTexture.h"
#include "Math/B3DArea2.h"
#include "Threading/B3DSingleConsumerQueue.h"
#include "Utility/B3DConfigVariable.h"

#include "B3DGpuSplitBarrier.h"
#include "B3DGpuResourceTracker.h"

namespace b3d
{
	class GpuCommandBufferProfiler;
	struct GpuAccelerationStructureBuild;
	struct GpuAccelerationStructureCopy;

	namespace render
	{
		class GpuBarrierValidator;
		class RenderWindow;
	}

	/**
	 * If enabled, development builds check the accesses of resources that a command buffer neither declared nor barriered against the
	 * resources' resting state (see GpuBackendUtility::GetRestingState()). Enable when every resource outside of the recorded work is
	 * kept at rest.
	 */
	extern B3D_EXPORT TConfigVariable<bool> gGpuValidateRestingStates;

	/**
	 * If enabled, development builds clear every render target surface that a render pass neither loads nor clears, to a value that
	 * stands out (see GpuBackendUtility::GetRenderPassClears()). A pass that relies on contents it did not load then shows them, instead
	 * of working only on GPUs that happen to keep them. Enabled by default in debug builds.
	 */
	extern B3D_EXPORT TConfigVariable<bool> gGpuPoisonUnloadedAttachments;
}

namespace b3d
{
	namespace render
	{
		/** @addtogroup GpuBackend
		 *  @{
		 */

		/** Possible states that a command buffer can be in. The transitions generally happen in the order they are listed. */
		enum class GpuCommandBufferState
		{
			/** Command buffer is ready to start recording new commands. */
			Ready,

			/** Commands can be recorded to the buffer. This state is entered after calling Begin() on the command buffer. */
			Recording,

			/** Command buffer is currently recording and is within render pass. This state is entered when calling BeginRenderPass(), and exited after calling EndRenderPass(). */
			RecordingRenderPass,

			/** Command buffer is done recording but hasn't been submitted. This state is entered after calling End(). */
			RecordingDone,

			/** Command buffer has been submitted for execution on the GPU, but still hasn't finished executing. */
			Executing,

			/** Command buffer has finished executing on the GPU, but has not yet been reset. After reset the command buffer will go back to ready state. */
			Done
		};

		/** Bits that represent different ways a GPU resource can be used. */
		enum class GpuResourceUseFlag
		{
			Undefined = 0,
			ShaderAccess = 1 << 0, /**< Sampled or unordered access in any shader stage. Shader stage must be provided explicitly via one or multiple Stage* values. */
			IndexBuffer = 1 << 1, /**< Index buffer (read only). */
			VertexBuffer = 1 << 2, /**< Vertex buffer (read only). */
			UniformBuffer = 1 << 3, /**< Uniform buffer (read only) used in any shader stage. Shader stage must be provided explicitly via one or multiple Stage* values. */
			Transfer = 1 << 4, /**< Transfer source or destination. */
			ColorAttachment = 1 << 5, /**< Color attachment. */
			DepthStencilAttachment = 1 << 6, /**< Depth/stencil attachment. */
			Host = 1 << 7, /**< Access by the host (CPU). */
			Resolve = 1 << 11, /**< Multisample resolve source or destination. */

			/** Rays traced against an acceleration structure (read only) in any shader stage. Shader stage must be provided explicitly via one or multiple Stage* values. */
			AccelerationStructure = 1 << 13,

			// Stage flags can be combined with ShaderAccess, UniformBuffer or AccelerationStructure usages, to clearly define at which stage the use is happening.
			// If not provided system usually assumes potential use in all shader stages.
			StageVertexShader = 1 << 8, /**< Access in vertex shader. */
			StageFragmentShader = 1 << 9, /**< Access in fragment shader. */
			StageComputeShader = 1 << 10, /**< Access in compute shader. */
			StageRayTracingShader = 1 << 12, /**< Access in any ray tracing program. */

			AnyStage = StageVertexShader | StageFragmentShader | StageComputeShader | StageRayTracingShader
		};

		typedef Flags<GpuResourceUseFlag> GpuResourceUseFlags;
		B3D_FLAGS_OPERATORS(GpuResourceUseFlag)

		/** Object describing a GpuCommandBufferPool. */
		struct GpuCommandBufferPoolInformation
		{
			GpuQueueType Type = GQT_GRAPHICS; /**< Determines which commands may be executed on the command buffer. Queue on which the command buffer is submitted must match this usage. */
			ThreadId Thread; /**< Thread that owns the pool and its command buffers at first, and processes the messages of the pool. See GpuCommandBufferPool::SetThisAsOwnerThread(). */
			bool UsePoolReset = false; /**< When true, command buffers are reset as a group via pool-level reset instead of individually. */
		};

		/** Descriptor structure used for initialization of a GpuCommandBufferPool. */
		struct GpuCommandBufferPoolCreateInformation : GpuCommandBufferPoolInformation
		{
			GpuCommandBufferPoolCreateInformation() = default;
			GpuCommandBufferPoolCreateInformation(const GpuCommandBufferPoolInformation& other)
				:GpuCommandBufferPoolInformation(other)
			{ }

			/** Allocates a create information for a command buffer pool owned by the calling thread. */
			static GpuCommandBufferPoolCreateInformation CreateForThisThread(GpuQueueType type = GQT_GRAPHICS)
			{
				GpuCommandBufferPoolCreateInformation createInformation;
				createInformation.Thread = B3D_CURRENT_THREAD_ID;
				createInformation.Type = type;

				return createInformation;
			}
		};

		/** Object describing a GpuCommandBuffer. */
		struct GpuCommandBufferInformation
		{
			String Name; /**< Name of the command buffer */
		};

		/** Descriptor structure used for initialization of a GpuCommandBufferPool. */
		struct GpuCommandBufferCreateInformation : GpuCommandBufferInformation 
		{
			GpuCommandBufferCreateInformation() = default;
			GpuCommandBufferCreateInformation(const GpuCommandBufferInformation& other)
				:GpuCommandBufferInformation(other)
			{ }

			/** Allocates a create information for a command buffer with the specified name. */
			static GpuCommandBufferCreateInformation Create(const StringView& name = "")
			{
				GpuCommandBufferCreateInformation createInformation;
				createInformation.Name = name;

				return createInformation;
			}
		};

		/**
		 * Allows creation of command buffers.
		 *
		 * All allocated command buffers may only be used on the GPU queues that have the subset of usage flags provided by this pool.
		 * The pool and its command buffers may only be used on the thread that owns the pool: the thread it was created for, unless
		 * SetThisAsOwnerThread() handed it to another. Command buffers may only be used on another thread as part of command buffer
		 * submission.
		 */
		class GpuCommandBufferPool
		{
		public:
			virtual ~GpuCommandBufferPool() = default;

			/** Returns true if the pool uses pool-level reset instead of individual command buffer reset. */
			bool GetUsePoolReset() const { return mInformation.UsePoolReset; }

			/** Creates a new command buffer. */
			virtual TShared<GpuCommandBuffer> Create(const GpuCommandBufferCreateInformation& createInformation) = 0;

			/** Attempts to find a free command buffer from the pool, or creates a new one if it cannot be found. */
			virtual TShared<GpuCommandBuffer> FindOrCreate(const GpuCommandBufferCreateInformation& createInformation) = 0;

			/** Resets the command buffer pool, allowing all previously allocated command buffers to be re-used. Must be called only after all previously allocated command buffers have completed executing. */
			virtual void Reset() = 0;

			/** Destroys the pool. Will be called automatically on destruction, but may be called earlier if desired. */
			B3D_EXPORT virtual void Destroy();

			/**
			 * Makes the calling thread the owner of the pool and its command buffers. The caller guarantees that the previous owner no longer
			 * uses them, such as by handing the pool over through a task and waiting for the task. Messages to the pool, such as command
			 * buffer completions, are held while a thread other than the one the pool was created for owns it, and run once that thread
			 * owns it again.
			 */
			B3D_EXPORT void SetThisAsOwnerThread();

			/** Returns the thread that owns the pool and its command buffers. */
			ThreadId GetOwnerThread() const { return mOwnerThread.load(std::memory_order_acquire); }

			/**
			 * @name Internal
			 * @{
			 */

			/**
			 * Posts @p callback to run on the thread the pool was created for, once that thread owns the pool. Used for messages that touch the
			 * pool or its command buffers, such as command buffer completion. Thread safe.
			 *
			 * @param	callback			Function to run.
			 * @param	debugName			Name of the message, for debugging.
			 * @param	waitUntilComplete	If true, blocks until the message was processed. A held message counts as processed.
			 */
			B3D_EXPORT void PostCommand(Function<void()>&& callback, const char* debugName = nullptr, bool waitUntilComplete = false);

			/** @} */

		protected:
			friend class b3d::GpuDevice;

			B3D_EXPORT GpuCommandBufferPool(GpuDevice& gpuDevice, const GpuCommandBufferPoolCreateInformation& createInformation);

			/** Returns the queue the messages of the pool are processed on, by the thread the pool was created for. */
			SingleConsumerQueue& GetMessageQueue() { return mMessageQueue; }

			/** Reports an error if the current thread does not own the pool. */
			void EnsureValidThread() const { B3D_DEBUG_ONLY(B3D_ENSURE(B3D_CURRENT_THREAD_ID == GetOwnerThread())); }

			GpuDevice& mGpuDevice;
			const GpuCommandBufferPoolInformation mInformation;
			SingleConsumerQueue mMessageQueue;
			bool mIsDestroyed = false;

			std::atomic<ThreadId> mOwnerThread;
			Mutex mOwnershipMutex; /**< Held while a message runs and while the owner changes, so the owner never changes during a message. */
			Vector<Function<void()>> mHeldMessages; /**< Messages that arrived while another thread owned the pool, in arrival order. */
		};

		/**
		 * Describes how compression metadata of an image may encode its contents, on GPUs that compress images. Lets a barrier skip
		 * decompression the image does not need. Ignored by backends that manage compression themselves.
		 */
		enum class GpuCompressionHint : u8
		{
			Unknown, /**< Assume the most expensive encoding the layout allows. Always correct. */
			Uncompressed, /**< The image data is complete, such as after a transfer write or a full decompression. */
			Compressed, /**< The image may be compressed, but has no fast-clear markers. */
			FastCleared /**< The image may contain fast-clear markers, such as after a clear while it was an attachment. */
		};

		/** One side of a barrier: how a resource is accessed before (source) or after (destination) the barrier. */
		struct GpuAccessState
		{
			GpuAccessState() = default;
			GpuAccessState(GpuStageFlags stages, GpuAccessFlags access, GpuImageLayout layout = GpuImageLayout::Undefined, GpuCompressionHint compression = GpuCompressionHint::Unknown)
				: Stages(stages), Access(access), Layout(layout), Compression(compression)
			{ }

			/** Returns a hash value for the access state. */
			u64 GenerateHash() const
			{
				size_t hash = 0;
				B3DCombineHash(hash, (u32)Stages);
				B3DCombineHash(hash, (u32)Access);
				B3DCombineHash(hash, Layout);
				B3DCombineHash(hash, Compression);
				B3DCombineHash(hash, Queues.Mask);

				return hash;
			}

			GpuStageFlags Stages = GpuStageFlag::None; /**< Stages accessing the resource. None in the source if nothing accessed it yet. */
			GpuAccessFlags Access = GpuAccessFlag::None; /**< Whether the stages read or write the resource. */

			/** Layout of the image. Ignored for buffers. A source in GpuImageLayout::Undefined discards the image contents. */
			GpuImageLayout Layout = GpuImageLayout::Undefined;

			/** How compression may encode the image contents. Only read from the source of an image barrier. */
			GpuCompressionHint Compression = GpuCompressionHint::Unknown;

			/**
			 * Queues that access the resource in this state, if more than the queue that records the barrier half. Backends whose image
			 * layouts depend on the queue then pick a layout every one of these queues can use. Only resources that more than one queue can
			 * access at once may name other queues: buffers, and textures that GpuBackendUtility::IsConcurrentlyReadable() allows. Both
			 * barriers around a state must name the same queues.
			 */
			GpuQueueMask Queues;
		};

		/**
		 * Describes common fields of buffer, texture, render target and acceleration structure barriers. The caller provides the source as well as the destination, and
		 * the command buffer derives nothing from earlier use of the resource. See GpuCommandBuffer::IssueBarriers().
		 */
		struct GpuBarrier
		{
			GpuBarrier(const GpuAccessState& source, const GpuAccessState& destination, GpuBarrierFlags flags = GpuBarrierFlag::None)
				: Source(source), Destination(destination), Flags(flags)
			{ }

			/** Returns a hash value for the fields common to all barriers. */
			u64 GenerateHash() const
			{
				size_t hash = 0;
				B3DCombineHash(hash, Source.GenerateHash());
				B3DCombineHash(hash, Destination.GenerateHash());
				B3DCombineHash(hash, (u32)Flags);

				return hash;
			}

			GpuAccessState Source; /**< Accesses before the barrier. The barrier makes their writes visible to the destination. */
			GpuAccessState Destination; /**< Accesses after the barrier. */

			/** Additional behavior. */
			GpuBarrierFlags Flags;
		};

		/** Describes a barrier for a GpuBuffer. */
		struct GpuBufferBarrier : GpuBarrier
		{
			GpuBufferBarrier(const TShared<GpuBuffer>& object, const GpuAccessState& source, const GpuAccessState& destination, GpuBarrierFlags flags = GpuBarrierFlag::None)
				: GpuBarrier(source, destination, flags), Object(object)
			{ }

			/** Returns a hash value for the barrier. Identifies the buffer by its address. */
			u64 GenerateHash() const
			{
				size_t hash = 0;
				B3DCombineHash(hash, Object.get());
				B3DCombineHash(hash, GpuBarrier::GenerateHash());

				return hash;
			}

			TShared<GpuBuffer> Object;
		};

		/** Describes a barrier for a range of Texture subresources. */
		struct GpuTextureBarrier : GpuBarrier
		{
			GpuTextureBarrier(const TShared<Texture>& object, const GpuAccessState& source, const GpuAccessState& destination,
				const GpuTextureSubresourceRange& subresourceRange = GpuTextureSubresourceRange::AllSubresources(), GpuBarrierFlags flags = GpuBarrierFlag::None)
				: GpuBarrier(source, destination, flags), Object(object), SubresourceRange(subresourceRange)
			{ }

			/** Returns a hash value for the barrier. Identifies the texture by its address. */
			u64 GenerateHash() const
			{
				size_t hash = 0;
				B3DCombineHash(hash, Object.get());
				B3DCombineHash(hash, SubresourceRange.GenerateHash());
				B3DCombineHash(hash, GpuBarrier::GenerateHash());

				return hash;
			}

			TShared<Texture> Object;
			GpuTextureSubresourceRange SubresourceRange; /**< Subresources (mips, array layers, aspects) the barrier applies to. */
		};

		/**
		 * Describes a barrier for one surface of a RenderTarget. Necessary for swap chain images, which cannot be accessed as
		 * standalone textures. SurfaceMask must specify a single surface bit.
		 */
		struct GpuRenderTargetBarrier : GpuBarrier
		{
			GpuRenderTargetBarrier(const TShared<RenderTarget>& object, RenderSurfaceMaskBits surfaceMask, const GpuAccessState& source, const GpuAccessState& destination,
				const GpuTextureSubresourceRange& subresourceRange = GpuTextureSubresourceRange::AllSubresources(), GpuBarrierFlags flags = GpuBarrierFlag::None)
				: GpuBarrier(source, destination, flags), Object(object), SurfaceMask(surfaceMask), SubresourceRange(subresourceRange)
			{ }

			/** Returns a hash value for the barrier. Identifies the render target by its address. */
			u64 GenerateHash() const
			{
				size_t hash = 0;
				B3DCombineHash(hash, Object.get());
				B3DCombineHash(hash, SurfaceMask);
				B3DCombineHash(hash, SubresourceRange.GenerateHash());
				B3DCombineHash(hash, GpuBarrier::GenerateHash());

				return hash;
			}

			TShared<RenderTarget> Object;
			RenderSurfaceMaskBits SurfaceMask; /**< Surface of the render target the barrier applies to. Must be a single bit. */
			GpuTextureSubresourceRange SubresourceRange; /**< Subresources (mips, array layers, aspects) of the surface the barrier applies to. */
		};

		/**
		 * Describes a barrier for a GpuAccelerationStructure. Its stages must be among GpuBackendUtility::GetAccelerationStructureStageFlags().
		 * Requires a device with RSC_ACCELERATION_STRUCTURES.
		 */
		struct GpuAccelerationStructureBarrier : GpuBarrier
		{
			GpuAccelerationStructureBarrier(const TShared<GpuAccelerationStructure>& object, const GpuAccessState& source, const GpuAccessState& destination,
				GpuBarrierFlags flags = GpuBarrierFlag::None)
				: GpuBarrier(source, destination, flags), Object(object)
			{ }

			/** Returns a hash value for the barrier. Identifies the acceleration structure by its address. */
			u64 GenerateHash() const
			{
				size_t hash = 0;
				B3DCombineHash(hash, Object.get());
				B3DCombineHash(hash, GpuBarrier::GenerateHash());

				return hash;
			}

			TShared<GpuAccelerationStructure> Object;
		};

		/** Native buffer equivalent of GpuBufferBarrier. */
		struct GpuBufferResourceBarrier : GpuBarrier
		{
			GpuBufferResourceBarrier(IGpuBufferResource& object, const GpuAccessState& source, const GpuAccessState& destination, GpuBarrierFlags flags = GpuBarrierFlag::None)
				: GpuBarrier(source, destination, flags), Object(&object)
			{ }

			IGpuBufferResource* Object;
		};

		/** Native image equivalent of GpuTextureBarrier. */
		struct GpuImageResourceBarrier : GpuBarrier
		{
			GpuImageResourceBarrier(IGpuImageResource& object, const GpuAccessState& source, const GpuAccessState& destination,
				const GpuTextureSubresourceRange& subresourceRange = GpuTextureSubresourceRange::AllSubresources(), GpuBarrierFlags flags = GpuBarrierFlag::None)
				: GpuBarrier(source, destination, flags), Object(&object), SubresourceRange(subresourceRange)
			{ }

			IGpuImageResource* Object;
			GpuTextureSubresourceRange SubresourceRange; /**< Subresources (mips, array layers, aspects) the barrier applies to. */
		};

		/** Describes a range of bytes to copy from one buffer to another. */
		struct GpuBufferCopyRange
		{
			GpuBufferCopyRange() = default;
			GpuBufferCopyRange(u32 sourceOffset, u32 destinationOffset, u32 size)
				: SourceOffset(sourceOffset), DestinationOffset(destinationOffset), Size(size)
			{ }

			u32 SourceOffset = 0; /**< Offset into the source buffer, from which to start copying, in bytes. */
			u32 DestinationOffset = 0; /**< Offset into the destination buffer, at which to place the copied data, in bytes. */
			u32 Size = 0; /**< Size of the data to copy, in bytes. */
		};

		/**
		 * A list of buffer, texture, render target and acceleration structure barriers. Refers to the barriers without copying them, so
		 * they must remain valid until GpuCommandBuffer::IssueBarriers() returns.
		 */
		struct GpuBarriers
		{
			GpuBarriers(TArrayView<const GpuBufferBarrier> bufferBarriers = TArrayView<const GpuBufferBarrier>(),
				TArrayView<const GpuTextureBarrier> textureBarriers = TArrayView<const GpuTextureBarrier>(),
				TArrayView<const GpuRenderTargetBarrier> renderTargetBarriers = TArrayView<const GpuRenderTargetBarrier>(),
				TArrayView<const GpuAccelerationStructureBarrier> accelerationStructureBarriers = TArrayView<const GpuAccelerationStructureBarrier>())
				: BufferBarriers(bufferBarriers), TextureBarriers(textureBarriers), RenderTargetBarriers(renderTargetBarriers)
				, AccelerationStructureBarriers(accelerationStructureBarriers)
			{ }

			GpuBarriers(TArrayView<const GpuTextureBarrier> textureBarriers)
				: TextureBarriers(textureBarriers)
			{ }

			GpuBarriers(TArrayView<const GpuRenderTargetBarrier> renderTargetBarriers)
				: RenderTargetBarriers(renderTargetBarriers)
			{ }

			GpuBarriers(TArrayView<const GpuAccelerationStructureBarrier> accelerationStructureBarriers)
				: AccelerationStructureBarriers(accelerationStructureBarriers)
			{ }

			GpuBarriers(const GpuBufferBarrier& bufferBarrier)
				: BufferBarriers(&bufferBarrier, 1)
			{ }

			GpuBarriers(const GpuTextureBarrier& textureBarrier)
				: TextureBarriers(&textureBarrier, 1)
			{ }

			GpuBarriers(const GpuRenderTargetBarrier& renderTargetBarrier)
				: RenderTargetBarriers(&renderTargetBarrier, 1)
			{ }

			GpuBarriers(const GpuAccelerationStructureBarrier& accelerationStructureBarrier)
				: AccelerationStructureBarriers(&accelerationStructureBarrier, 1)
			{ }

			/** Returns a hash value for the barriers. Depends on their order. */
			u64 GenerateHash() const
			{
				size_t hash = 0;
				for(const GpuBufferBarrier& barrier : BufferBarriers)
					B3DCombineHash(hash, barrier.GenerateHash());

				for(const GpuTextureBarrier& barrier : TextureBarriers)
					B3DCombineHash(hash, barrier.GenerateHash());

				for(const GpuRenderTargetBarrier& barrier : RenderTargetBarriers)
					B3DCombineHash(hash, barrier.GenerateHash());

				for(const GpuAccelerationStructureBarrier& barrier : AccelerationStructureBarriers)
					B3DCombineHash(hash, barrier.GenerateHash());

				return hash;
			}

			TArrayView<const GpuBufferBarrier> BufferBarriers;
			TArrayView<const GpuTextureBarrier> TextureBarriers;
			TArrayView<const GpuRenderTargetBarrier> RenderTargetBarriers;
			TArrayView<const GpuAccelerationStructureBarrier> AccelerationStructureBarriers;
		};

		/**
		 * A list of native buffer and image barriers. Refers to the barriers without copying them, so they must remain valid until
		 * GpuCommandBuffer::IssueBarriers() returns.
		 */
		struct GpuResourceBarriers
		{
			GpuResourceBarriers(TArrayView<const GpuBufferResourceBarrier> bufferBarriers = TArrayView<const GpuBufferResourceBarrier>(),
				TArrayView<const GpuImageResourceBarrier> imageBarriers = TArrayView<const GpuImageResourceBarrier>())
				: BufferBarriers(bufferBarriers), ImageBarriers(imageBarriers)
			{ }

			GpuResourceBarriers(TArrayView<const GpuImageResourceBarrier> imageBarriers)
				: ImageBarriers(imageBarriers)
			{ }

			GpuResourceBarriers(const GpuBufferResourceBarrier& bufferBarrier)
				: BufferBarriers(&bufferBarrier, 1)
			{ }

			GpuResourceBarriers(const GpuImageResourceBarrier& imageBarrier)
				: ImageBarriers(&imageBarrier, 1)
			{ }

			TArrayView<const GpuBufferResourceBarrier> BufferBarriers;
			TArrayView<const GpuImageResourceBarrier> ImageBarriers;
		};

		/** Determines which part of a barrier a command buffer records. */
		enum class GpuBarrierPhase : u8
		{
			Full, /**< The complete barrier, at one point in the command buffer. See GpuCommandBuffer::IssueBarriers(). */
			Release, /**< The first half of a split barrier. See GpuCommandBuffer::ReleaseBarriers(). */
			Acquire /**< The second half of a split barrier. See GpuCommandBuffer::AcquireBarriers(). */
		};

		/**
		 * Descriptor structure used for initialization of a render pass. Render pass will bind the provided
		 * render target and allow draw calls to be executed until it ends.
		 */
		struct RenderPassCreateInformation
		{
			/** Render target to render to. */
			TShared<RenderTarget> Target;

			/**
			 * Which surfaces of the render target are read-only.
			 * Read-only surfaces cannot be written to during the render pass.
			 */
			RenderSurfaceMask ReadOnlyMask = RT_NONE;

			/**
			 * Which surfaces of the render target should preserve their existing contents.
			 * Use this when you need to blend, read, or perform other operations with
			 * the existing contents of the render target.
			 */
			RenderSurfaceMask LoadMask = RT_NONE;

			/**
			 * Determines which surfaces to clear when the render pass starts. Surfaces are cleared to the values they
			 * were created with, as reported by RenderTarget::GetClearValues(). The contents of surfaces that are neither loaded nor
			 * cleared are undefined.
			 */
			RenderSurfaceMask ClearMask = RT_NONE;

			/**
			 * Which surfaces of the render target keep their contents when the render pass ends. The contents of the other writable
			 * surfaces are undefined afterwards, which lets tile-based GPUs skip writing them to memory. Read-only surfaces ignore it.
			 */
			RenderSurfaceMask StoreMask = RT_ALL;

			RenderPassCreateInformation() = default;

			RenderPassCreateInformation(const TShared<RenderTarget>& target, RenderSurfaceMask readOnlyMask = RT_NONE, RenderSurfaceMask loadMask = RT_NONE)
				: Target(target), ReadOnlyMask(readOnlyMask), LoadMask(loadMask)
			{ }
		};

#if B3D_BUILD_TYPE_DEVELOPMENT
		/** Rejects shader-resource dependencies between draws in one render pass. Resource ranges are treated as whole resources. */
		class GpuDrawAccessValidator
		{
		public:
			GpuDrawAccessValidator() = default;

			/** Starts a new render pass, retaining the currently bound resource descriptions. */
			B3D_EXPORT void BeginRenderPass();

			/** Starts replacing the active draw bindings. Does not erase accesses from earlier draws. */
			B3D_EXPORT void ClearBindings();

			/** Adds the resources used by the active pipeline's parameter set. Parameters must remain unchanged during the pass. */
			B3D_EXPORT void AddParameterSet(const GpuParameterSet& parameters, const GpuPipelineParameterSetLayout& pipelineSetLayout);

			/** Adds one binding; aliases within the same draw are combined. Null resources are ignored. */
			B3D_EXPORT void AddResource(const void* resource, GpuAccessFlags access);

			/** Records an actual draw's accesses. Returns false without changing history if it conflicts with an earlier draw. */
			B3D_EXPORT bool ValidateDraw();

		private:
			UnorderedMap<const void*, GpuAccessFlags> mBindings;
			UnorderedMap<const void*, GpuAccessFlags> mPreviousDrawAccesses;
			bool mBindingsUsed = false;
			bool mBindingsHaveWrites = false;
		};

#endif

		/**
		 * Contains a list of render API commands that can be queued for execution on the GPU. Command buffers are created by a
		 * GpuCommandBufferPool, and recorded and submitted on the thread that owns the pool. Pools can be handed to other threads
		 * (see GpuCommandBufferPool::SetThisAsOwnerThread()), so command buffers of different pools can be recorded in parallel.
		 */
		class GpuCommandBuffer
		{
		public:
			B3D_EXPORT virtual ~GpuCommandBuffer();

			/** Returns the GPU device the command buffer is created on. */
			GpuDevice& GetGpuDevice() const { return mGpuDevice; }

			/** Returns the queue type that determines on which queue is the command buffer allowed to be submitted on, and which commands may be recorded. */
			GpuQueueType GetQueueType() const { return mQueueType; }

			/** Returns the current state of the command buffer. */
			GpuCommandBufferState GetState() const { return mState; }

			/** Assigns an name to the command buffer, primarily used for easier debugging. */
			virtual void SetName(const StringView& name) { mName = name; }

			/**
			 * Binds the parameters so that the following draw or dispatch call uses the provided parameters
			 * in their GPU programs. The caller must ensure the provided parameters match the bound graphics/compute pipeline
			 * at the time of the draw/dispatch call.
			 */
			B3D_EXPORT virtual void SetGpuParameterSet(const TShared<GpuParameterSet>& parameters);

			/**
			 * Applies an offset from which reads in a buffer should start in a GPU program. This allows caller to quickly change
			 * buffer contents as seen by the shader, without having to rebind GPU program parameters. Only non-array uniform buffers
			 * declared with dynamic offsets support this. Call after binding the parameter set; rebinding that set resets its offsets.
			 *
			 * @param set				Descriptor set index.
			 * @param bufferIndex		Dynamic buffer index within the bound set's GpuPipelineParameterSetLayout, as retrieved from GetDynamicOffsetIndex.
			 * @param offset			Byte offset replacing the initial binding offset. Must leave room for one suballocation in the bound buffer and respect hardware alignment requirements.
			 */
			virtual void SetDynamicBufferOffset(u32 set, u32 bufferIndex, u32 offset) = 0;

			/**
			 * Updates the push-constant block used by subsequent draw or dispatch commands. Bytes outside the updated
			 * range remain unchanged. The offset and size must be four-byte aligned and the update must remain
			 * within the guaranteed block.
			 */
			B3D_EXPORT virtual void SetPushConstants(u32 offsetInBytes, u32 sizeInBytes, const void* data);

			/** Sets a pipeline state that controls how will subsequent draw commands render primitives. */
			B3D_EXPORT virtual void SetGpuGraphicsPipelineState(const TShared<GpuGraphicsPipelineState>& pipelineState);

			/** Sets a pipeline state that controls how will subsequent dispatch commands execute. */
			B3D_EXPORT virtual void SetGpuComputePipelineState(const TShared<GpuComputePipelineState>& pipelineState);

			/**
			 * Sets the provided vertex buffers starting at the specified source index.	Set buffer to nullptr to clear the
			 * buffer at the specified index.
			 *
			 * @param	index			Index at which to start binding the vertex buffers.
			 * @param	buffers			A list of buffers to bind to the pipeline.
			 * @param	bufferCount		Number of buffers in the @p buffers list.
			 */
			B3D_EXPORT virtual void SetVertexBuffers(u32 index, TShared<GpuBuffer>* buffers, u32 bufferCount);

			/**
			 * Sets an index buffer to use when drawing. Indices in an index buffer reference vertices in the vertex buffer,
			 * which increases cache coherency and reduces the size of vertex buffers by eliminating duplicate data.
			 *
			 * @param	buffer			Index buffer to bind, null to unbind.
			 */
			B3D_EXPORT virtual void SetIndexBuffer(const TShared<GpuBuffer>& buffer);

			/**
			 * Sets the description of vertex elements in the vertex buffers that will be bound when executing the vertex GPU program.
			 *
			 * @param	vertexDescription	Vertex description to bind.
			 */
			virtual void SetVertexDescription(const TShared<VertexDescription>& vertexDescription) = 0;

			/**
			 * Sets the draw operation that determines how to interpret the elements of the index or vertex buffers.
			 *
			 * @param	operation			Draw operation to enable.
			 */
			virtual void SetDrawOperation(DrawOperationType operation) = 0;

			/**
			 * Draw an object based on currently bound GPU programs, vertex declaration and vertex buffers. Draws directly from
			 * the vertex buffer without using indices.
			 *
			 * @param	vertexOffset	Offset into the currently bound vertex buffer to start drawing from.
			 * @param	vertexCount		Number of vertices to draw.
			 * @param	instanceCount	Number of times to draw the provided geometry, each time with an (optionally) separate per-instance data.
			 * @param	firstInstance	ID of the first instance to draw.
			 */
			B3D_EXPORT virtual void Draw(u32 vertexOffset, u32 vertexCount, u32 instanceCount = 0, u32 firstInstance = 0);

			/**
			 * Draw an object based on currently bound GPU programs, vertex declaration, vertex and index buffers.
			 *
			 * @param	startIndex		Offset into the currently bound index buffer to start drawing from.
			 * @param	indexCount		Number of indices to draw.
			 * @param	vertexOffset	Offset to apply to each vertex index.
			 * @param	vertexCount		Number of vertices to draw.
			 * @param	instanceCount	Number of times to draw the provided geometry, each time with an (optionally) separate per-instance data.
			 * @param	firstInstance	ID of the first instance to draw.
			 */
			B3D_EXPORT virtual void DrawIndexed(u32 startIndex, u32 indexCount, u32 vertexOffset, u32 vertexCount, u32 instanceCount = 0, u32 firstInstance = 0);

			/**
			 * Executes the currently bound compute shader.
			 *
			 * @param	groupCountX		Number of groups to start in the X direction. Must be in range [1, 65535].
			 * @param	groupCountY		Number of groups to start in the Y direction. Must be in range [1, 65535].
			 * @param	groupCountZ		Number of groups to start in the Z direction. Must be in range [1, 64].
			 */
			B3D_EXPORT virtual void DispatchCompute(u32 groupCountX, u32 groupCountY = 1, u32 groupCountZ = 1);

			/**
			 * Begins a new render pass, allowing rendering commands to be recorded. Barriers must first transition the surfaces of the
			 * render target to the layouts of the render pass (see GpuBackendUtility::GetRenderPassAttachmentLayout()).
			 *
			 * Ticks the update count of the render target (RenderTarget::GetUpdateCount()) unless every surface is read-only.
			 *
			 * @param createInformation    Render target to render to, and which of its surfaces are read-only, loaded and cleared.
			 */
			B3D_EXPORT virtual void BeginRenderPass(const RenderPassCreateInformation& createInformation);

			/** Ends the current render pass. */
			virtual void EndRenderPass() = 0;

			/** Returns true if the command buffer is currently recording a render pass. */
			virtual bool IsInRenderPass() const = 0;

			/**
			 * Issues barriers whose source and destination the caller provides. Command buffers issue no barriers of their own, so the
			 * caller issues every barrier the recorded work needs. Only valid outside of a render pass.
			 */
			B3D_EXPORT void IssueBarriers(const GpuBarriers& barriers);

			/**
			 * Records the first half of a split barrier, after the source accesses. The release starts making the source writes available
			 * while unrelated work runs, and AcquireBarriers() completes it before the destination accesses. Work between the halves must
			 * not access the resources of @p barriers. Only valid outside of a render pass.
			 *
			 * The halves may be recorded on different command buffers, in any order and on any threads, on command buffers of the queue
			 * types the split barrier was created for (see GpuDevice::CreateSplitBarrier()). The command buffer of the release must be
			 * submitted before the command buffer of the acquire. If the queue types are the same, both are submitted on the same queue.
			 * Otherwise the split barrier transfers the resources between the queues, and the submission of the acquire must wait for the
			 * queue of the release (see GpuSubmissionInformation::SyncMask).
			 *
			 * @param	barriers	Barriers to release. The acquire must receive the same barriers.
			 * @param	split		Split barrier created by GpuDevice::CreateSplitBarrier(). Each split barrier is released once. The
			 *						command buffer keeps it alive until it is reset.
			 */
			B3D_EXPORT void ReleaseBarriers(const GpuBarriers& barriers, const TShared<GpuSplitBarrier>& split);

			/**
			 * Records the second half of a split barrier, before the destination accesses. Only valid outside of a render pass. See
			 * ReleaseBarriers().
			 *
			 * @param	barriers	Barriers to acquire. Must be the same as the barriers of the release.
			 * @param	split		Split barrier the release received. Each split barrier is acquired once. The command buffer keeps
			 *						it alive until it is reset.
			 */
			B3D_EXPORT void AcquireBarriers(const GpuBarriers& barriers, const TShared<GpuSplitBarrier>& split);

			/**
			 * Sets the active viewport that will be used for all following render operations.
			 *
			 * @param	area			Area of the viewport, in normalized ([0,1] range) coordinates.
			 */
			virtual void SetViewport(const Area2& area) = 0;

			/**
			 * Clears the currently active render target. Each surface is cleared to the value it was created with, as
			 * reported by RenderTarget::GetClearValues().
			 *
			 * @param	mask			Mask determining which surfaces of the render target to clear.
			 */
			virtual void ClearRenderTarget(RenderSurfaceMask mask) = 0;

			/**
			 * Clears the currently active viewport (meaning it clears just a sub-area of a render-target that is covered by the
			 * viewport, as opposed to ClearRenderTarget() which always clears the entire render target). Each surface is
			 * cleared to the value it was created with, as reported by RenderTarget::GetClearValues().
			 *
			 * @param	mask			Mask determining which surfaces of the render target to clear.
			 */
			virtual void ClearViewport(RenderSurfaceMask mask) = 0;

			/**
			 * Allows you to set up a region in which rendering can take place. Coordinates are in pixels. No rendering will be
			 * done to render target pixels outside of the provided region.
			 *
			 * @param	left			Left border of the scissor rectangle, in pixels.
			 * @param	top				Top border of the scissor rectangle, in pixels.
			 * @param	right			Right border of the scissor rectangle, in pixels.
			 * @param	bottom			Bottom border of the scissor rectangle, in pixels.
			 */
			virtual void EnableScissorTest(u32 left, u32 top, u32 right, u32 bottom) = 0;

			/**
			 * Allows you to set up a region in which rendering can take place. Coordinates are in pixels. No rendering will be
			 * done to render target pixels outside of the provided region.
			 */
			virtual void EnableScissorTest(const Area2I& area) { EnableScissorTest(area.X, area.Y, area.X + area.Width, area.Y + area.Height); }

			/** Disables scissor test set via EnableScissorTest(). */
			virtual void DisableScissorTest() = 0;

			/**
			 * Sets a reference value that will be used for stencil compare operations.
			 *
			 * @param	value			Reference value to set.
			 */
			virtual void SetStencilReferenceValue(u32 value) = 0;

			/**
			 * Copies ranges of the source buffer to the destination buffer, in order. Caller must ensure every range is within valid bounds of both buffers, and that
			 * ranges don't overlap within one buffer. Command buffer must not currently be in a render pass.
			 *
			 * @param	source				Source buffer to copy from.
			 * @param	destination			Destination buffer to copy to.
			 * @param	ranges				Ranges to copy.
			 */
			B3D_EXPORT void CopyBufferToBuffer(const TShared<GpuBuffer>& source, const TShared<GpuBuffer>& destination, TArrayView<const GpuBufferCopyRange> ranges);

			/**
			 * Copies the contents of the source buffer to the destination buffer. Caller must ensure the provided offsets and length are within valid bounds of both buffers.
			 * Command buffer must not currently be in a render pass.
			 *
			 * @param	source				Source buffer to copy from.
			 * @param	destination			Destination buffer to copy to.
			 * @param	sourceOffset		Offset into the source buffer, from which to start copying, in bytes.
			 * @param	destinationOffset	Offset into the destination buffer, at which to place the copied data, in bytes.
			 * @param	length				Size of the data to copy, in bytes.
			 */
			void CopyBufferToBuffer(const TShared<GpuBuffer>& source, const TShared<GpuBuffer>& destination, u32 sourceOffset, u32 destinationOffset, u32 length)
			{
				const GpuBufferCopyRange range(sourceOffset, destinationOffset, length);
				CopyBufferToBuffer(source, destination, TArrayView<const GpuBufferCopyRange>(&range, 1));
			}

			/**
			 * Copies data from a buffer to a texture subresource. The buffer must contain pixel data in the same format as the texture, accounting for the required
			 * row and depth pitch. For a depth-stencil texture the buffer holds only depth, which TextureUtility::GetBufferCopyPitchInBytes() accounts for.
			 * Command buffer must not currently be in a render pass.
			 *
			 * @param	source			Source buffer containing pixel data.
			 * @param	destination		Destination texture to copy into.
			 * @param	bufferOffset	Offset into the source buffer, in bytes.
			 * @param	mipLevel		Destination mipmap level.
			 * @param	arrayLayer		Destination texture face (array slice or cubemap face).
			 */
			B3D_EXPORT void CopyBufferToTexture(const TShared<GpuBuffer>& source, const TShared<Texture>& destination, u32 bufferOffset, u32 mipLevel, u32 arrayLayer);

			/**
			 * Copies data from a texture subresource to a buffer. The buffer must have enough space to receive all pixel data in the same format as the texture,
			 * accounting for the row and depth pitch. For a depth-stencil texture the buffer receives only depth, which
			 * TextureUtility::GetBufferCopyPitchInBytes() accounts for. Command buffer must not currently be in a render pass.
			 *
			 * @param	source			Source texture to copy from.
			 * @param	destination		Destination buffer to receive pixel data.
			 * @param	mipLevel		Source mipmap level.
			 * @param	arrayLayer		Source texture face (array slice or cubemap face).
			 * @param	bufferOffset	Offset into the destination buffer, in bytes.
			 */
			B3D_EXPORT void CopyTextureToBuffer(const TShared<Texture>& source, const TShared<GpuBuffer>& destination, u32 mipLevel, u32 arrayLayer, u32 bufferOffset = 0);

			/**
			 * Copies the back-buffer image a window's surface holds to the start of a buffer, laid out as IRenderWindowSurface::GetImageLayout()
			 * describes. The surface must hold an acquired image (IRenderWindowSurface::HasAcquiredImage()) that can be copied from. Command buffer
			 * must not currently be in a render pass.
			 *
			 * @param	source			Window whose back-buffer image to copy.
			 * @param	destination		Destination buffer to receive pixel data.
			 */
			B3D_EXPORT virtual void CopyWindowToBuffer(const TShared<RenderWindow>& source, const TShared<GpuBuffer>& destination);

			/**
			 * Copies data between texture subresources without format conversion or scaling. Both textures must have matching formats.
			 * For multisampled source textures copying to a non-multisampled destination, a resolve operation is performed.
			 * Command buffer must not currently be in a render pass.
			 *
			 * @param	source			Source texture to copy from.
			 * @param	destination		Destination texture to copy into.
			 * @param	copyInformation	Describes which subresources to copy and where.
			 */
			B3D_EXPORT virtual bool CopyTexture(const TShared<Texture>& source, const TShared<Texture>& destination, const TextureCopyInformation& copyInformation = TextureCopyInformation::kDefault);

			/**
			 * Copies data between texture subresources with optional format conversion and scaling. Uses filtering when scaling.
			 * Does not support multisampled textures. Command buffer must not currently be in a render pass.
			 *
			 * @param	source			Source texture to copy from.
			 * @param	destination		Destination texture to copy into.
			 * @param	blitInformation	Describes which subresources to copy and where, including source/destination regions for scaling.
			 */
			B3D_EXPORT virtual bool BlitTexture(const TShared<Texture>& source, const TShared<Texture>& destination, const TextureBlitInformation& blitInformation = TextureBlitInformation::kDefault);

			/**
			 * Builds acceleration structures. Builds of one call run in any order and may overlap, so a top level structure and the bottom
			 * level structures it references must be built in separate calls, with a barrier between them. Rebuilding a bottom level
			 * structure requires rebuilding every top level structure that references it.
			 *
			 * Each build accesses its destination and scratch memory, and the bottom level structures of a top level structure, in
			 * GpuStageFlag::AccelerationStructureBuild. It reads vertices, indices and instances in GpuStageFlag::AccelerationStructureBuildInput.
			 * Requires a device that supports acceleration structures, and a graphics or compute queue command buffer outside of a render pass.
			 *
			 * @param	builds	Builds to record.
			 * @return			True if the builds were recorded. False, with the reason logged, if they are invalid.
			 */
			B3D_EXPORT virtual bool BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild> builds);

			/**
			 * Copies acceleration structures. Copies of one call run in any order and may overlap. A copy of a top level structure
			 * references the same bottom level structures as its source, and keeps them alive the same way.
			 *
			 * Each copy reads its source and writes its destination in GpuStageFlag::AccelerationStructureCopy. Requires a device that
			 * supports acceleration structures, and a graphics or compute queue command buffer outside of a render pass.
			 *
			 * @param	copies	Copies to record.
			 * @return			True if the copies were recorded. False, with the reason logged, if they are invalid.
			 */
			B3D_EXPORT virtual bool CopyAccelerationStructures(TArrayView<const GpuAccelerationStructureCopy> copies);

			/**
			 * Writes a size of each structure into the matching query: its compacted size for a pool of
			 * GpuQueryType::AccelerationStructureCompactedSize queries, or the size of its serialized data for a pool of
			 * GpuQueryType::AccelerationStructureSerializedSize queries. Reads the structures in GpuStageFlag::AccelerationStructureCopy, so
			 * their builds must be done, behind a barrier. A compacted size query needs a structure built with
			 * GpuAccelerationStructureBuildFlag::AllowCompaction, and a serialized size query a bottom level structure. The queries must
			 * have been reset by ResetQueries(). Requires a graphics or compute queue command buffer outside of a render pass.
			 *
			 * @param	structures	Structures whose sizes to write.
			 * @param	queries		Queries that receive the sizes, one per structure, in the same order.
			 * @param	queryPool	Pool that @p queries were allocated from.
			 * @return				True if the queries were recorded. False, with the reason logged, if they are invalid.
			 */
			B3D_EXPORT virtual bool WriteAccelerationStructureQueries(TArrayView<const TShared<GpuAccelerationStructure>> structures, TArrayView<const GpuQueryId> queries, const TShared<GpuQueryPool>& queryPool);

			/**
			 * Writes the data of a bottom level structure into a buffer, in a format that only devices whose
			 * GpuDevice::GetSerializedAccelerationStructureInformation() accepts it can deserialize. A
			 * GpuQueryType::AccelerationStructureSerializedSize query reports the size of the data. Reads the structure and writes the
			 * buffer in GpuStageFlag::AccelerationStructureCopy. Requires GpuRayTracingCapabilities::SupportsSerialization, and a graphics
			 * or compute queue command buffer outside of a render pass.
			 *
			 * @param	source				Bottom level structure to serialize. It must have been built.
			 * @param	destination			Structured storage buffer in GPU memory (GpuBufferMemory::Device), with GpuBufferFlag::GpuWrite.
			 * @param	destinationOffset	Offset of the data in @p destination, in bytes. A multiple of
			 *								GpuRayTracingCapabilities::SerializedDataAlignment.
			 * @return						True if the serialization was recorded. False, with the reason logged, if it is invalid.
			 */
			B3D_EXPORT virtual bool SerializeAccelerationStructure(const TShared<GpuAccelerationStructure>& source, const TShared<GpuBuffer>& destination, u32 destinationOffset = 0);

			/**
			 * Fills a bottom level structure from data that SerializeAccelerationStructure() wrote, discarding its previous contents. Reads
			 * the buffer and writes the structure in GpuStageFlag::AccelerationStructureCopy. Requires
			 * GpuRayTracingCapabilities::SupportsSerialization, and a graphics or compute queue command buffer outside of a render pass.
			 *
			 * @param	source			Structured storage buffer created with GpuBufferFlag::AccelerationStructureInput that holds the data. The
			 *							caller checks the data with GpuDevice::GetSerializedAccelerationStructureInformation() first.
			 * @param	sourceOffset	Offset of the data in @p source, in bytes. A multiple of GpuRayTracingCapabilities::SerializedDataAlignment.
			 * @param	destination		Bottom level structure at least as large as the data's
			 *							GpuSerializedAccelerationStructureInformation::AccelerationStructureSize.
			 * @return					True if the deserialization was recorded. False, with the reason logged, if it is invalid.
			 */
			B3D_EXPORT virtual bool DeserializeAccelerationStructure(const TShared<GpuBuffer>& source, u32 sourceOffset, const TShared<GpuAccelerationStructure>& destination);

			/**
			 * Traces rays: runs a ray generation program of the pipeline of @p table once for every point of a @p width by @p height by
			 * @p depth grid. Binds the pipeline, and uses the parameter sets and push constants set on the command buffer, as a compute
			 * dispatch does. Requires a device that supports ray tracing pipelines, and a graphics or compute queue command buffer outside of a
			 * render pass.
			 *
			 * @param	table						Records that pick the programs that run.
			 * @param	rayGenerationRecordIndex	Index of the ray generation record of @p table to run.
			 * @param	width						Size of the grid along X.
			 * @param	height						Size of the grid along Y.
			 * @param	depth						Size of the grid along Z.
			 * @return								True if the dispatch was recorded. False, with the reason logged, if it is invalid.
			 */
			B3D_EXPORT virtual bool DispatchRays(const TShared<GpuShaderBindingTable>& table, u32 rayGenerationRecordIndex, u32 width, u32 height, u32 depth = 1);

			/**
			 * Schedules the timestamp to be recorded in the command buffer. The timestamp will record the
			 * time at which the command has been executed by the GPU. The timestamp will be written to the associated
			 * query pool, which should only be accessed when the query pool has resolved the query.
			 * 
			 * @param query			Query to use for referencing the recorded timestamp.
			 * @param queryPool		Query pool that @p query was created from.
			 */
			virtual void WriteTimestamp(GpuQueryId query, const TShared<GpuQueryPool>& queryPool) = 0;

			/**
			 * Schedules the query start in the command buffer. The query will capture information about GPU execution
			 * depending on the query type. Query start operation must be followed by EndQuery(). If a query is started
			 * within a render pass, it must be ended within the same render pass. Queries can also be started outside
			 * of a render pass, in which case they should end outside of a render pass. The query results will be
			 * written to the associated query pool, which should only be accessed when the query pool has resolved the query.
			 *
			 * @param query			Query to use for referencing the recorded data.
			 * @param queryPool		Query pool that @p query was created from.
			 * @param flags			Flags used to control the query.
			 */
			virtual void BeginQuery(GpuQueryId query, const TShared<GpuQueryPool>& queryPool, GpuQueryFlags flags = GpuQueryFlag::None) = 0;

			/**
			 * Records the timestamp when this particular command executes on the GPU.
			 * 
			 * @param query			Query to use for referencing the recorded data.
			 * @param queryPool		Query pool that @p query was created from.
			 */
			virtual void EndQuery(GpuQueryId query, const TShared<GpuQueryPool>& queryPool) = 0;

			/**
			 * Resets the pool when the command buffer execution reaches this point. After resetting the pool previously allocated queries are no
			 * longer valid, and new AllocateQuery() calls return queries from the start of the pool. Must be done outside of a render pass.
			 */
			virtual void ResetQueries(const TShared<GpuQueryPool>& queryPool) = 0;

			/**
			 * Surrounds all following commands with the provided label, until EndLabel() is called. This may be used by external
			 * tools for easier debugging.
			 */
			virtual void BeginLabel(const StringView& name) = 0;

			/** Closes the label scope as provided by the previous call to BeginLabel(). */
			virtual void EndLabel() = 0;

			/** Inserts a label at the specified location in the command buffer. This may be used by external tools for easier debugging. */
			virtual void InsertLabel(const StringView& name) = 0;

			/**
			 * Ends command recording on the command buffer and makes it ready for submission. A command buffer that accesses the bindless
			 * heaps must be submitted in the frame it began recording in, see GpuBindlessHeaps.
			 */
			virtual void End() = 0;

			/**
			 * Ensures that this command buffer will wait for work to finish on all queues specified in the provided mask, before the
			 * command buffer starts executing. This value is utilized at the time the command buffer is submitted to a queue.
			 * Submissions on the same queue are automatically synchronized. The provided mask is OR-ed with existing mask.
			 *
			 * For example if you are performing GPU buffer updates on the transfer (copy) queue, you usually need to wait
			 * for those transfers to finish before you start executing a command buffer that uses that buffer.
			 */
			void AddQueueSyncMask(GpuQueueMask queueMask) { mQueueSyncMask |= queueMask; }

			/** Returns a mask containing all the queues the command buffer needs to wait on before executing. See AddQueueSync. */
			GpuQueueMask GetQueueSyncMask() const { return mQueueSyncMask; }

			/**
			 * Returns true if shaders of the pipelines used so far read resources through the bindless resource heap. Which resources they
			 * read isn't known, so the command buffer counts as reading every bindless resource.
			 */
			bool ReadsBindlessResources() const { return mReadsBindlessResources; }

			/**
			 * Begins profiling commands under @p profilingScopeName. Returns null when profiling is disabled or the device
			 * lacks timestamp queries. Pair with EndProfiling() even if no profiler is returned.
			 */
#if B3D_PROFILING_ENABLED
			B3D_EXPORT TShared<GpuCommandBufferProfiler> BeginProfiling(StringView profilingScopeName);

			/** Finishes profiling the command buffer. Requested samples will be sent for resolve to GpuProfiler. */
			B3D_EXPORT void EndProfiling();

			/** Returns the currently active GPU profiler. Only valid in-between Begin/EndProfiling calls. */
			const TShared<GpuCommandBufferProfiler>& GetProfiler() { return mProfiler; }
#else
			TShared<GpuCommandBufferProfiler> BeginProfiling(StringView) { return nullptr; }
			void EndProfiling() {}
#endif

#if B3D_BUILD_TYPE_DEVELOPMENT
			/**
			 * Sets the validator that checks the barriers and accesses the command buffer records. A command buffer without one
			 * validates nothing. Resource states carry over between the command buffers that share a validator, so they must be recorded one
			 * at a time, in the order the GPU executes them. The caller keeps the validator alive until the command buffer is reset, which
			 * clears it. Must be called before the command buffer records anything. Development builds only.
			 */
			B3D_EXPORT void SetValidator(GpuBarrierValidator* validator);
#endif

			/** Returns the shared pointer to the current object. */
			TShared<GpuCommandBuffer> GetShared() const { return mSelf.lock(); }

			/** Triggered on the owning thread when the command buffer finishes execution on the GPU. */
			Event<void()> OnDidComplete;

			/** Triggered just before a command buffer is about to be destroyed. Provided parameter determines if the command buffer was ever submitted or not. */
			Event<void(bool)> OnDestroyed;

			/**
			 * @name Internal
			 * @{
			 */

			/** Sets a pointer to itself. */
			void SetShared(const TShared<GpuCommandBuffer>& value) { mSelf = value; }

			/** Records @p barriers. Same as IssueBarriers(const GpuBarriers&), for native resources. */
			B3D_EXPORT void IssueBarriers(const GpuResourceBarriers& barriers);

			/** Same as CopyBufferToBuffer(const TShared<GpuBuffer>&, ...), for native buffers. The caller validates the ranges. */
			virtual void CopyBufferToBuffer(IGpuBufferResource& source, IGpuBufferResource& destination, TArrayView<const GpuBufferCopyRange> ranges) = 0;

			/**
			 * Same as CopyBufferToTexture(const TShared<GpuBuffer>&, ...), for native resources. @p information describes the subresource, and the
			 * layout of its data in @p source.
			 */
			virtual void CopyBufferToTexture(IGpuBufferResource& source, IGpuImageResource& destination, const GpuImageCopyInformation& information) = 0;

			/**
			 * Same as CopyTextureToBuffer(const TShared<Texture>&, ...), for native resources. @p information describes the subresource, and the
			 * layout of its data in @p destination.
			 */
			virtual void CopyTextureToBuffer(IGpuImageResource& source, IGpuBufferResource& destination, const GpuImageCopyInformation& information) = 0;

			/**
			 * Copies mip level information.MipLevel of every array layer of @p source into @p destination, an image of the same description.
			 * information.ArrayLayer, information.BufferOffset and information.BufferPitch are ignored.
			 */
			virtual void CopyTexture(IGpuImageResource& source, IGpuImageResource& destination, const GpuImageCopyInformation& information) = 0;

			/** @} */

		protected:
			friend class GpuCommandBufferPool;
			friend class GpuSubmitThread;
			friend class b3d::GpuTransferQueue;

			/** Layout that barriers leave image subresources in once the command buffer executes. */
			struct ImageLayout
			{
				IGpuImageResource* Image = nullptr;
				GpuTextureSubresourceRange Range;
				u32 Layout = 0; /**< Native layout, see GpuImageSubresource::NativeLayout. */
			};

			/** Split barrier half recorded by the command buffer. Keeps the split barrier alive until the command buffer is reset. */
			struct RecordedSplitBarrier
			{
				TShared<GpuSplitBarrier> SplitBarrier;
#if B3D_BUILD_TYPE_DEVELOPMENT
				GpuBarrierPhase Phase = GpuBarrierPhase::Release;
				bool IsReleasedByRecording = false; /**< For an acquire, true if the same recording released it earlier. */
#endif
			};

			B3D_EXPORT GpuCommandBuffer(GpuDevice& gpuDevice, const GpuCommandBufferPool& pool, GpuQueueType queueType, const GpuCommandBufferCreateInformation& createInformation);

			/**
			 * Records barriers, or one half of split barriers. The base implementation reports that the backend does not
			 * support barriers. Only called outside of a render pass.
			 *
			 * @param	barriers	Barriers to record.
			 * @param	phase		Part of the barriers to record.
			 * @param	split		Split barrier connecting the halves. Null for GpuBarrierPhase::Full.
			 * @return				True if the barriers were recorded. False if the command buffer cannot record them.
			 */
			B3D_EXPORT virtual bool RecordBarriers(const GpuBarriers& barriers, GpuBarrierPhase phase, GpuSplitBarrier* split);

			/**
			 * Records barriers of native resources. Only called outside of a render pass.
			 *
			 * @param	barriers	Barriers to record.
			 * @return				True if the barriers were recorded. False if the command buffer cannot record them.
			 */
			virtual bool RecordBarriers(const GpuResourceBarriers& barriers) = 0;

			/** Marks the current recording as unusable. Its resources stay bound until ReleaseTrackedResources(). */
			void NotifyRecordingFailed() { mRecordingFailed = true; }

			/** Returns true if the backend cannot submit the current recording. */
			bool HasRecordingFailed() const { return mRecordingFailed; }

			/** Releases a completed or discarded recording's resources and barriers and clears its failure status. */
			B3D_EXPORT void ReleaseTrackedResources();

			/**
			 * Remembers that a barrier leaves @p range of @p image in @p nativeLayout once the command buffer executes. Backends call
			 * it for full barriers and acquires.
			 */
			B3D_EXPORT void AddImageLayout(IGpuImageResource& image, const GpuTextureSubresourceRange& range, u32 nativeLayout);

			/**
			 * Stores the layouts barriers leave images in as their native layouts, so later resting transitions and presentation
			 * start from the actual layouts. Backends call it when preparing the submission.
			 *
			 * Submit thread only.
			 */
			B3D_EXPORT void PublishImageLayouts();

			/**
			 * Marks the command buffer as executing on @p queueId, in a submission that waits for the queues in @p syncMask.
			 * Tracked resources count as used by the GPU until the recording is released. If the recording failed, they only stay bound.
			 *
			 * Call on the owning thread in submission order, before handing the command buffer to the submit thread.
			 * Overrides must call the base implementation and release any state the submit thread must not touch.
			 */
			B3D_EXPORT virtual void NotifyWillQueueForSubmit(GpuQueueId queueId, GpuQueueMask syncMask);

			/** Marks the command buffer as done and invokes OnDidComplete before the backend resets it. Called on the owning thread. */
			B3D_EXPORT void NotifyExecutionCompleted();

			/** Returns the tracker of the resources the command buffer uses. */
			GpuResourceTracker& GetResourceTracker() { return mResourceTracker; }

			/** @copydoc GetResourceTracker() */
			const GpuResourceTracker& GetResourceTracker() const { return mResourceTracker; }

			/** Destroys command buffer. Command buffer must not be used after this is called. */
			virtual void Destroy() { mIsDestroyed = true; }

			/** Returns true if the command buffer has been destroyed. */
			bool IsDestroyed() const { return mIsDestroyed; }

#if B3D_BUILD_TYPE_DEVELOPMENT
			/** Rejects a draw if its shader accesses conflict with an earlier draw in this render pass. */
			B3D_EXPORT bool ValidateDrawAccesses();
#endif

			/** Reports an error if the current thread does not own the pool of the command buffer. */
			void EnsureValidThread() const { B3D_DEBUG_ONLY(B3D_ENSURE(B3D_CURRENT_THREAD_ID == mCommandBufferPool.GetOwnerThread())); }

			/**
			 * Checks that acceleration structure commands can be recorded: the device supports acceleration structures, the command buffer
			 * belongs to a graphics or compute queue, and it is outside of a render pass. Logs the reason if they can't.
			 *
			 * @param	operationName	Plural name of the operation being recorded, used in the logged reason, such as "builds" or "copies".
			 * @return					True if the commands can be recorded.
			 */
			B3D_EXPORT bool CanRecordAccelerationStructureCommands(const char* operationName) const;
	
			/**
			 * Checks a copy between @p buffer and one subresource of @p texture, with the data at @p bufferOffset of @p buffer laid out as
			 * Texture::GetStagingBufferPitchForSubresource() returns, and describes it in @p outInformation. Logs the reason if the copy is
			 * invalid.
			 *
			 * @return	True if the copy is valid.
			 */
			B3D_EXPORT static bool TryGetBufferTextureCopyInformation(const GpuBuffer& buffer, const Texture& texture, u32 bufferOffset, u32 mipLevel, u32 arrayLayer, GpuImageCopyInformation& outInformation);

#if B3D_BUILD_TYPE_DEVELOPMENT
			GpuDrawAccessValidator mDrawAccessValidator;
#endif
			GpuDevice& mGpuDevice;
			const GpuCommandBufferCreateInformation mInformation;
			const GpuQueueType mQueueType;
			const GpuCommandBufferPool& mCommandBufferPool;
			String mName;
			GpuCommandBufferState mState = GpuCommandBufferState::Ready;
			GpuQueueMask mQueueSyncMask;
			GpuResourceTracker mResourceTracker; /**< Tracks the resources the recorded commands use: their bound and use counts, render pass attachments and queued transfers. */
			bool mIsDestroyed = false;
			bool mReadsBindlessResources = false; /**< See ReadsBindlessResources(). */

			TInlineArray<RecordedSplitBarrier, 4> mSplitBarriers;
			TInlineArray<ImageLayout, 4> mImageLayouts;

#if B3D_BUILD_TYPE_DEVELOPMENT
			GpuBarrierValidator* mBarrierValidator = nullptr; /**< Set by SetValidator(). Null if the command buffer does not validate. */
#endif

#if B3D_PROFILING_ENABLED
			TShared<GpuCommandBufferProfiler> mProfiler;
			ProfilerString mProfilingScopeName;
#endif

			WeakSPtr<GpuCommandBuffer> mSelf;

		private:
			bool mRecordingFailed = false;
			TOptional<GpuQueueId> mSubmittedQueueId; /**< Queue using the tracked resources. Empty for discarded and failed recordings. */
		};

		/** @} */
	} // namespace render
} // namespace b3d
