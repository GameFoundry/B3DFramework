//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "Testing/B3DTestSuite.h"

namespace b3d
{
	/** Tests for backend-independent GPU resource tracking and synchronization logic. */
	class GpuBackendTestSuite : public TestSuite
	{
	public:
		GpuBackendTestSuite();

	private:
#if B3D_BUILD_TYPE_DEVELOPMENT
		/** Verifies per-draw UAV conflicts, aliasing, rejected-draw rollback and render-pass reset. */
		void TestDrawAccessValidation();

#endif

		/** Verifies the pipeline stages each queue type can execute. */
		void TestQueueStageFlags();

		/** Verifies the memory capabilities of the device agree with each other and with gpu.ResizableBar. */
		void TestMemoryCapabilities();

		/** Verifies GpuBackendUtility::GetBufferPlacement() picks the expected memory for each memory type, usage flags and device memory. */
		void TestBufferPlacement();

		/**
		 * Verifies GpuBufferUtility reads back what it wrote to a buffer in GpuBufferMemory::Mapped memory, which reads through a staging buffer
		 * when the buffer is in the local memory of a discrete GPU.
		 */
		void TestCpuWrittenBufferReadback();

		/**
		 * Verifies, for each memory type with and without GpuBufferFlag::GpuWrite, that a GPU copy reads what GpuBufferUtility wrote to a buffer,
		 * that GpuBufferUtility reads it back, and that Map() succeeds exactly where the device mapped the buffer, which it always does for mapped
		 * memory. Verifies Map() reads what the GPU wrote to mapped memory, and that D3D12 rejects mapped buffers shaders write.
		 */
		void TestBufferMemory();

		/**
		 * Runs GpuMemoryDefragmenter on a buffer in each memory type. Verifies that only GpuBufferMemory::Device buffers move, and that a write
		 * through GpuBufferUtility right after the move isn't overwritten by the move's copy.
		 */
		void TestCpuWrittenBufferRelocation();
		void TestBackgroundBufferRelocation();

		/**
		 * Moves a sampleable-only texture in the background. Verifies that a relocation lock, a write, an async upload or a new native resource
		 * discards the copy, that reads on the graphics queue don't, and that the moved texture holds the contents of every subresource.
		 */
		void TestBackgroundTextureRelocation();

		/** Checks that relocation preserves writes and reads queued for submission, and skips unsubmitted work. */
		void TestRelocationDuringSubmission();

		/** Verifies that a relocation and locks acquired on other threads exclude each other. */
		void TestRelocationLocks();

		/**
		 * Verifies that an open mapping keeps a buffer's or texture's native resource in place, and that mapping a buffer that moved at frame end,
		 * or writing it with GpuBufferWriteFlag::NoOverwrite, is ordered with the copy of its contents.
		 */
		void TestMappedScopes();

		/** Checks that the change stamp of a buffer and of a texture changes when their native resource is recreated. */
		void TestResourceChangeStamps();

		/**
		 * Writes buffers and textures through GpuTransferQueue. Verifies that queued writes run before command buffers recorded after them, in
		 * order, that a covering write replaces an earlier one, that a discarding write leaves earlier command buffers reading the old contents,
		 * that a write queued after a submission doesn't reach the command buffer submitted before it while the submit thread lags, that
		 * EndFrame() and Read() run outstanding writes, that writes to bindless buffers run before any submitted command buffer, and that
		 * staging memory isn't reused before the copies from it are done.
		 */
		void TestTransferQueue();

		/** Checks bounded queue waits, timeline reuse and the order of owner cleanup and asynchronous completion. */
		void TestQueueRetirement();

		/** Verifies mixed batches, partial updates, failed reads and retries without rendering a frame. */
		void TestAsyncUploads();

		/**
		 * Verifies the contents of many concurrent texture uploads from one file, including levels that need another row pitch or format,
		 * several levels in one upload, and uploads that need more staging memory than the loader keeps. Also verifies that a missing file fails only the batch that reads it,
		 * and that a file is closed once the last upload from it completes.
		 */
		void TestAsyncFileUploads();

		/**
		 * Verifies that uploads that the native loader refuses go to the generic loader, that a batch fails without a retry when a loader fails
		 * one of its uploads or none accepts it, and that the uploader keeps working afterwards.
		 */
		void TestAsyncUploadLoaders();

		/**
		 * Verifies that loaders get the format of an upload and can load mip levels of any byte count from it, and that an upload fails if no
		 * loader knows its format, or if it is generic and has the wrong byte count.
		 */
		void TestAsyncUploadFormats();

		/** Verifies that high-priority uploads get the next available space in the upload budget. */
		void TestAsyncUploadPriority();

		/**
		 * Uploads through GpuTransferQueue to buffers and texture mip levels that the compute queue accesses, with no queue waits of their own.
		 * Verifies that an upload runs after an earlier compute write or read of what it writes, and that a compute read runs after an upload
		 * an earlier graphics submission took.
		 */
		void TestCrossQueueTransfers();

		/**
		 * Verifies the transient resource cache across scopes and frames, cache eviction by idle frames and by cache size, the release of
		 * idle heaps, concurrent scopes of two contexts sharing a heap, the persistent memory fallback, that transient buffers get no CPU
		 * access, and the validation of transient resource use.
		 */
		void TestTransientResourceAllocator();

		/**
		 * Allocates transient resources from a context's allocator, in scopes spanning the compute and graphics queues, over two frames.
		 * Verifies the contents each resource reads back, and that the resources shared memory.
		 */
		void TestTransientResourceExecution();

		/**
		 * Verifies textures returned before their memory is known: placement at the cached memory or at other memory, held textures that
		 * are neither returned again nor evicted, Return(), Detach() and the unplaced mark.
		 */
		void TestTransientResourcePlacement();

		/** Verifies framebuffer attachment normalization and render-pass usage construction. */
		void TestFramebufferAttachmentUsage();

		/**
		 * Verifies the tracker binds every used resource and subresource once and accumulates their access, lets shaders read read-only
		 * attachments of the render pass in the attachment's layout, and unbinds everything when cleared. Also verifies that a submission
		 * records what it accesses, and waits for other queues' earlier writes to what it reads and earlier accesses to what it writes: per
		 * subresource for partial image accesses, and for any part of the image for whole-image accesses. Also verifies which
		 * subresources count as written after the CPU maps them for writing.
		 */
		void TestResourceUseTracking();

		/**
		 * Verifies that barriers order GPU writes before later reads: full barriers, split barriers within a command buffer,
		 * across command buffers in both recording orders, and across queues.
		 */
		void TestBarriers();

		/**
		 * Verifies that split barriers order a long-running compute write before a copy that reads it, within a command buffer and
		 * across command buffers on one queue. The write runs long enough that, within a command buffer, a backend that drops the
		 * barrier lets the copy read stale data. Runs only with backends that compile
		 * shaders on the host.
		 */
		void TestSplitBarrierExecution();

		/**
		 * Records tens of thousands of dispatches and thousands of texture copies into one command buffer, on each queue, changing push
		 * constants and parameter sets along the way, and verifies every write. Covers backends that grow their recording memory in
		 * blocks, which must carry the bound state across them. Runs only with backends that resolve the test shaders.
		 */
		void TestLongRecording();

		/**
		 * Records a dispatch into a command buffer that is ended and reset without being submitted, then records the same dispatch into the
		 * command buffer the pool hands out next, submits it and verifies the write. Covers backends that skip binding a pipeline that is
		 * already bound, which must forget what a reset recording bound. Runs only with backends that resolve the test shaders.
		 */
		void TestCommandBufferReuseAfterReset();

		/**
		 * Verifies that a barrier orders a long-running compute write before a copy recorded after a render pass that follows the
		 * barrier, and before a copy in a later command buffer on the same queue. On backends that record passes as separate
		 * encoders the copy runs in a later pass than the barrier, so a backend that only orders the pass the barrier was issued in
		 * lets the copy read stale data. Runs only with backends that compile shaders on
		 * the host.
		 */
		void TestBarrierAcrossPasses();

		/**
		 * Places transient resources over each other's memory and hands the memory between them with alias acquires, issued as full
		 * and as split barriers. Then binds resources before they are placed, recreates them at other memory and writes them with a dispatch.
		 * Verifies the contents each resource reads back.
		 */
		void TestTransientAliasing();

#if B3D_BUILD_TYPE_DEVELOPMENT
		/**
		 * Verifies the errors for barriers and command buffer methods that do not match the state earlier barriers
		 * declared. Each method is checked on its own resource, so the test fails if a backend override skips the validating base
		 * implementation.
		 */
		void TestBarrierValidation();

		/**
		 * Verifies the errors of a validator shared by two command buffers: resources used outside of their lifetime on the memory, alias
		 * acquires that do not cover their source or share a call with a barrier of a resource they supersede, states carried over to
		 * the next command buffer, accesses outside of the resting state and dispatches that access what an earlier dispatch wrote
		 * without a barrier.
		 */
		void TestBarrierResourceValidation();
#endif

		/** Verifies push-constant metadata merging and carrier separation across program stages. */
		void TestPushConstantMetadata();

		/** Verifies push-constant partial updates and API validation rules. */
		void TestPushConstantWrites();

		/** Verifies push-constant buffer metadata survives bytecode serialization. */
		void TestPushConstantSerialization();

		/** Verifies only uniform buffers declared with a dynamic offset receive dynamic-offset indices, and that stages must agree on the declaration. */
		void TestDynamicOffsetUniformBufferLayout();

		/** Verifies a pipeline parameter layout combines several programs of one type, and that push constant stages follow the programs that declare them. */
		void TestPipelineParameterLayoutPrograms();

		/** Verifies creation of buffers and textures at pending, owned and non-owning memory locations, and rejection of invalid ones. */
		void TestResourceLocations();

		/** Loads, stores and runs atomics through byte address buffers bound to a parameter set, and rejects binding typed buffers raw. */
		void TestByteAddressBufferAccess();

		/** Checks transfer barriers within a command buffer, between submissions and across queues. */
		void TestTransferRestingStates();

		/** Copies several unsorted, non-adjacent ranges between buffers in one call, and checks the gaps between them are untouched. */
		void TestCopyBufferRanges();

#if !B3D_PLATFORM_PS5
		/** Reads back static and dynamic uniform buffers across offset, pipeline and command-buffer changes on Vulkan and D3D12. */
		void TestDynamicUniformBufferOffsets();

		/** Compiles host shader fixtures and verifies push-constant size and separation from ordinary resources. */
		void TestHostPushConstantShaderCompilation();
#endif

#if B3D_PLATFORM_MACOS
		/** Verifies Metal reflects dynamic-offset uniform buffers as argument-table bindings rather than argument-buffer members. */
		void TestMetalDynamicUniformBufferReflection();
#endif

		/** Verifies Vulkan storage-buffer reflection distinguishes read-only blocks and members from writable buffers. */
		void TestVulkanStorageBufferAccessReflection();

		/** Verifies DXC compiles every supported HLSL stage and preserves the engine's reflection contract. */
		void TestHlslShaderModel66Compilation();

		/**
		 * Compiles every ray tracing program type, and a compute program that traces rays inline, to DXIL and SPIR-V, and checks
		 * that their acceleration structures reflect as acceleration structure parameters.
		 */
		void TestRayTracingBytecodeReflection();
	};
} // namespace b3d
