//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DMetalPrerequisites.h"
#include "B3DMetalGpuBuffer.h"
#include "GpuBackend/B3DGpuParameterSet.h"
#include "Image/B3DTexture.h"

namespace b3d
{
	namespace render
	{
		class MetalGpuDevice;
		class MetalGpuCommandBuffer;
		class MetalGpuPipelineParameterSetLayout;
		class MetalGpuParameterSetPool;
		class GpuResourceTracker;
		class MetalSamplerState;

		/** @addtogroup MetalGpuBackend
		 *  @{
		 */

		/**
		 * Heap-placed argument buffer owned by a single MetalGpuParameters. Wrapped in a tracked resource so that its
		 * release, and the return of its span to its allocator, is deferred until every command buffer that encoded
		 * it has retired. 
		 */
		class MetalArgumentBuffer : public MetalResource
		{
		public:
			/**
			 * @param	owner		Manager responsible for the deferred release.
			 * @param	buffer		Placed buffer the wrapper takes ownership of.
			 * @param	allocation	Allocator span backing @p buffer, or an invalid location for a direct device allocation.
			 */
			MetalArgumentBuffer(MetalResourceManager* owner, id<MTLBuffer> buffer, const GpuAllocation& allocation);
			~MetalArgumentBuffer();

			/** Returns the native buffer. */
			id<MTLBuffer> GetMetalBuffer() const { return mBuffer; }

		private:
			id<MTLBuffer> mBuffer = nullptr;
			GpuAllocation mAllocation;
		};

		/**
		 * Metal implementation of a GPU parameter set backed by an argument buffer.
		 *
		 * Each set owns one Tier-2 argument-buffer allocation shared by every shader stage. Bound resources are held by
		 * the base class. A flush, or a bind on the thread that owns the set, resolves them to Metal handles in a CPU copy
		 * of the argument buffer, and copies it into the argument buffer if any entry changed. The resources must be
		 * resident through the device's residency set.
		 *
		 * Uniform buffers declared with a dynamic offset are not written into the argument buffer; the command buffer
		 * binds them directly in the encoder's argument table (see @c GetBoundUniformBuffer) so per-draw offset changes
		 * never touch the argument buffer.
		 *
		 * @note	Not thread safe. Written only on the thread that owns the pool it was created from.
		 */
		class MetalGpuParameters : public GpuParameterSet
		{
		public:
			/**
			 * @param gpuDevice				Device that owns the MTLBuffer-backing storage.
			 * @param parameterSetLayout	Description and layout of the parameters within the buffer set.
			 * @param setIndex				Engine-side set index. Also the Metal buffer index the set's argument buffer binds to,
			 *								declared as @c [[buffer(setIndex)]] in the generated MSL.
			 * @param pool					Pool the set is created from. Sets of transient pools sub-allocate their argument buffer
			 *								from it, and sets of persistent pools allocate their own through the device's memory
			 *								manager.
			 */
			MetalGpuParameters(MetalGpuDevice& gpuDevice, const TShared<GpuPipelineParameterSetLayout>& parameterSetLayout, u32 setIndex, MetalGpuParameterSetPool& pool);
			~MetalGpuParameters() override;

			void Initialize() override;

			bool SetUniformBuffer(u32 slot, const TShared<GpuBuffer>& uniformBuffer, u32 arrayIndex = 0, u32 offset = 0) override;
			bool SetStorageBuffer(u32 slot, const TShared<GpuBuffer>& buffer, u32 arrayIndex = 0, GpuBufferViewInformation view = GpuBufferViewInformation()) override;

			/** Argument buffers hold no image layouts, so @p attachments are ignored. */
			void Flush(TArrayView<const GpuRenderPassAttachmentUsage> attachments = {}) override;

			/**
			 * Returns the uniform buffer bound at @p slot together with the offset it was bound with, or null when the
			 * slot has no buffer.
			 */
			GpuBuffer* GetBoundUniformBuffer(u32 slot, u32& outOffset) const;

			/**
			 * Prepares the set for a bind on a command buffer, and tracks the resources the stages of the pipeline read. On the thread that
			 * owns the set, flushes the set first (see Flush()), which can move the argument buffer to a new allocation.
			 *
			 * @param	resourceTracker			If not null, tracks the use of every resource the stages of the pipeline read on it.
			 * @param	dynamicOffsetOverrides	Command buffer's per-draw offset overrides for the set, indexed by
			 *									dynamic-offset index (@c ~0u for none), so uniform-buffer suballocations
			 *									are tracked at the offset the draw actually reads.
			 * @param	compute					True when binding for a dispatch, false for a draw.
			 * @return							False if shader accesses overlap a writable attachment.
			 */
			bool PrepareForBind(GpuResourceTracker* resourceTracker, const TInlineArray<u32, 4>& dynamicOffsetOverrides, bool compute);

			/**
			 * Returns the tracked resource owning the argument buffer, or null when the buffer is a slice of a transient
			 * pool block (whose lifetime the pool's Reset contract covers instead). Command buffers that encode the
			 * argument buffer must track this resource so its release is deferred until they retire.
			 */
			MetalArgumentBuffer* GetArgumentBufferResource() const { return mArgumentBufferResource; }

			/** Returns the argument buffer backing this set. May be nil if Initialize() has not been called. */
			id<MTLBuffer> GetArgumentBuffer() const { return mArgumentBuffer; }

			/**
			 * Returns the byte offset into @c GetArgumentBuffer() at which this set's slice begins.
			 * Non-zero only when the set was sub-allocated out of a pool block. All command-encoder
			 * @c setVertexBuffer:offset: / @c setFragmentBuffer:offset: / @c setBuffer:offset: calls on
			 * the argument buffer must pass this value — passing zero overlaps with a neighbouring
			 * set's slice and silently corrupts bindings.
			 */
			u64 GetArgumentBufferOffset() const { return mArgumentBufferOffset; }

			/**
			 * Returns the Metal resource resolved for the layout's dense @p resourceIndex, or @c nil when the binding has
			 * no resource or the index is out of range, so command buffers can validate the residency of bound resources
			 * without re-resolving them.
			 */
			id<MTLResource> GetCachedResource(u32 resourceIndex) const;

			/** Returns the typed layout used to build the argument buffer. */
			const MetalGpuPipelineParameterSetLayout* GetMetalLayout() const { return mMetalLayout; }

			/** Returns whether the argument buffer was successfully allocated. Always true when the layout requires no argument buffer. */
			bool IsArgumentBufferAllocated() const;

		private:
			/**
			 * Brings the argument buffer up to date. Resolves the elements that Set* calls changed, and again the elements whose texture or
			 * buffer changed since they were resolved (see render::Texture::GetChangeStamp()), into mArgumentData. If @p canWrite is true,
			 * copies mArgumentData into the argument buffer, or into a new one if a command buffer uses the current one. Otherwise changes
			 * nothing, and development builds log an error if the argument buffer needed changes.
			 *
			 * @param	canWrite				True on the thread that owns the set.
			 * @param	resourceTracker			If not null, tracks the use of every resource that the stages selected by @p compute read
			 *									on it.
			 * @param	dynamicOffsetOverrides	See PrepareForBind(). Only read with @p resourceTracker.
			 * @param	compute					True to track the resources the compute stage reads, false for the graphics stages.
			 * @return							False if tracked shader accesses overlap a writable attachment.
			 */
			bool UpdateDescriptors(bool canWrite, GpuResourceTracker* resourceTracker, const TInlineArray<u32, 4>* dynamicOffsetOverrides, bool compute);

			/** State of a single argument-buffer element (one array entry of one binding). */
			struct ArgumentElement
			{
				/**
				 * Resource the element resolved to, for residency validation: the buffer, texture view or texture-buffer view.
				 * Null for samplers, which need no residency. Not retained.
				 */
				__unsafe_unretained id<MTLResource> ResolvedResource = nil;
			};

			MetalGpuDevice& mGpuDevice;
			id<MTLBuffer> mArgumentBuffer = nil;

			/** Owner of mArgumentBuffer for persistent sets. Null when mArgumentBuffer is a transient pool slice. */
			MetalArgumentBuffer* mArgumentBufferResource = nullptr;

			/**
			 * Byte offset into @c mArgumentBuffer where this set's slice begins. Always zero for persistent sets.
			 * Direct writes and command-encoder binds add this to the reflected set-local byte offset.
			 */
			u64 mArgumentBufferOffset = 0;

			/**
			 * Sampler written into sampler entries that have no bound sampler. Plain BSL SamplerState declarations have
			 * no explicit engine-side binding; matching the Vulkan backend, they get the device's default sampler
			 * instead of a null resource ID (which samples as point filtering on affected hardware).
			 */
			TShared<MetalSamplerState> mDefaultSampler;
			const MetalGpuPipelineParameterSetLayout* mMetalLayout = nullptr;

			/** Transient pool the argument buffer is a slice of. Null for sets of persistent pools, which own their argument buffer. */
			MetalGpuParameterSetPool* mPool = nullptr;

			/** Per-element state, indexed by MetalArgumentBufferBinding::FirstResourceIndex + array index. */
			Vector<ArgumentElement> mElements;

			/**
			 * CPU copy of the argument buffer: a GPU address for each buffer entry, and a resource ID for every other entry. Starts zeroed,
			 * like the argument buffer.
			 */
			Vector<u8> mArgumentData;

			/** True if mArgumentData has changes that the argument buffer doesn't have yet. */
			bool mArgumentDataDirty = false;
		};

		/** @} */
	} // namespace render
} // namespace b3d
