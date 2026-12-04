//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DD3D12Prerequisites.h"
#include "B3DD3D12GpuPipelineParameterLayout.h"
#include "GpuBackend/B3DGpuParameterSet.h"

namespace b3d
{
	namespace render
	{
		class GpuResourceTracker;
		class D3D12DescriptorTable;
		class D3D12DescriptorHeap;
		class D3D12GpuParameterSetPool;

		/** @addtogroup D3D12GpuBackend
		 *  @{
		 */

		/** DirectX 12 implementation of GpuParameterSet. */
		class D3D12GpuParameters : public GpuParameterSet
		{
		public:
			/** Creates a parameter set for @p setIndex of @p parameterSetLayout, allocated from @p pool. */
			D3D12GpuParameters(const TShared<GpuPipelineParameterSetLayout>& parameterSetLayout, D3D12GpuDevice& device, u32 setIndex, D3D12GpuParameterSetPool& pool);
			~D3D12GpuParameters() override;

			void Initialize() override;

			/**
			 * Binds the packed descriptor tables and sets the root CBVs of bound uniform buffers. Must follow a call to PrepareForBind() for
			 * the same pipeline.
			 *
			 * @param	resourceTracker		Command-buffer tracker that retains the emitted descriptor tables.
			 * @param	resourceHeap		Shader-visible CBV/SRV/UAV heap bound on the command list.
			 * @param	samplerHeap			Shader-visible sampler heap bound on the command list.
			 * @param	commandList			Command list to bind descriptor tables to.
			 * @param	isGraphics			True if binding for graphics pipeline, false for compute.
			 * @param	descriptorSetLayout	D3D12 root parameters expected by the active pipeline. Must pack the set's tables as the set's own
			 *								layout does.
			 * @param	dynamicOffsets		Optional dynamic offset overrides keyed by dynamic-offset index (see
			 *								GpuPipelineParameterSetLayout::GetDynamicOffsetIndex). An override
			 *								replaces the bound buffer's suballocation offset for that binding.
			 */
			void BindDescriptors(GpuResourceTracker& resourceTracker, const D3D12DescriptorHeap& resourceHeap, const D3D12DescriptorHeap& samplerHeap,
				ID3D12GraphicsCommandList* commandList, bool isGraphics, const D3D12DescriptorSetLayout& descriptorSetLayout, const UnorderedMap<u32, u32>* dynamicOffsets = nullptr);

			/**
			 * Prepares the set for a bind with BindDescriptors(), and tracks the resources consumed by the active pipeline. On the thread that
			 * owns the set, flushes the set first (see Flush()).
			 *
			 * @param	pipelineSetLayout	Active pipeline's layout for this set. Resources are matched against this
			 *								layout by slot.
			 * @param	resourceTracker		Tracker retaining resources and recording their accesses.
			 * @param	outRequiresBind		Set to true if a change only takes effect once the set is bound again with BindDescriptors(): the
			 *								call wrote a descriptor table, or a uniform buffer bound as a root CBV changed.
			 * @return						False if shader accesses overlap a writable attachment.
			 */
			bool PrepareForBind(const GpuPipelineParameterSetLayout& pipelineSetLayout, GpuResourceTracker& resourceTracker, bool& outRequiresBind);

			/**
			 * @name GpuParameterSet Interface
			 * @{
			 */

			/**
			 * Resolves the descriptors of elements that Set* calls changed, and again those of textures and buffers that changed since they
			 * were resolved. Then packs the descriptor tables as the set's own layout packs them (see D3D12GpuPipelineParameterSetLayout).
			 * Descriptors hold no image layouts, so @p attachments are ignored.
			 */
			void Flush(TArrayView<const GpuRenderPassAttachmentUsage> attachments = {}) override;

			/** @} */

		private:
			/**
			 * Brings the descriptor tables up to date. Resolves the descriptors of elements that Set* calls changed, and again those of
			 * textures and buffers that changed since they were resolved (see render::Texture::GetChangeStamp()). If @p canWrite is true,
			 * copies the dirty tables into their shader-visible ranges, packed as the set's own layout packs them, or into new ranges if a
			 * command buffer uses the current ones. Otherwise changes nothing, and development builds log an error if the tables needed
			 * changes.
			 *
			 * @param	pipelineSetLayout	If not null, only the slots of this layout that the set has with the same type are visited, which
			 *								are the slots a pipeline with the layout accesses. Otherwise every slot of the set is.
			 * @param	canWrite			True on the thread that owns the set.
			 * @param	resourceTracker		If not null, tracks the use of every resource the visited slots reference on it.
			 * @param	outRequiresBind		Set to true if a change only takes effect once the set is bound again with BindDescriptors(): the
			 *								call wrote a descriptor table, or a uniform buffer bound as a root CBV changed.
			 * @return						False if tracked shader accesses overlap a writable attachment.
			 */
			bool UpdateDescriptors(const GpuPipelineParameterSetLayout* pipelineSetLayout, bool canWrite, GpuResourceTracker* resourceTracker, bool& outRequiresBind);

			/** Information about a bound resource descriptor (a single array element of a binding). */
			struct BoundDescriptor
			{
				D3D12_CPU_DESCRIPTOR_HANDLE CPUHandle = { 0 }; /**< CPU descriptor copied into the GPU-visible table. */
			};

			/** CPU descriptors belonging to one shader binding. */
			struct DescriptorBinding
			{
				DescriptorBinding() = default;

				Vector<BoundDescriptor> Descriptors; /**< CPU descriptors, one per array element of this binding. */

				GpuParameterType Type = GpuParameterType::Count; /**< Type of the binding. */
				u32 FirstDataIndex = ~0u; /**< Index of the first array element in the base class's resource data (sequential resource index). */
				bool IsReadWrite = false; /**< True for storage buffers bound for writing. */
				GpuBufferViewType BufferViewType = GpuBufferViewType::Typed; /**< How storage buffer views interpret the buffer. */

				/**
				 * Descriptor copied into GPU-visible slots whose binding is unset: a type-compatible null descriptor, or
				 * the default sampler. Freshly allocated ranges contain stale data, so every slot must be initialized.
				 */
				D3D12_CPU_DESCRIPTOR_HANDLE NullDescriptorHandle = { 0 };
			};

			/** GPU-visible snapshot of one descriptor table, packed as the set's own layout packs it. */
			struct DescriptorTable
			{
				D3D12DescriptorTable* Resource = nullptr; /**< Tracked GPU-visible descriptor range used by recorded commands. Null for empty tables. */
				bool IsDirty = false; /**< True when the GPU-visible table must be refreshed. */
			};

			/**
			 * A single-element uniform buffer bound as a root CBV descriptor rather than through a descriptor table
			 * (mirroring B3DD3D12GpuPipelineParameterLayout::CreateRootSignature). Root CBVs take a raw GPU virtual
			 * address, which is how suballocation offsets and per-draw dynamic offsets are applied. The buffer itself
			 * is resolved from the base class's bound-buffer data, and the root parameter index from the active
			 * pipeline's layout, at bind time.
			 */
			struct RootConstantBuffer
			{
				u32 DataIndex = 0; /**< Index into the base class's uniform buffer data (sequential resource index). */
				u32 DynamicOffsetIndex = ~0u; /**< Dynamic-offset index in this parameter set's own layout. */
			};

			/** CPU descriptor of a parameter set element, and the change stamp it was resolved at. */
			struct ResolvedDescriptor
			{
				D3D12_CPU_DESCRIPTOR_HANDLE Handle = { 0 }; /**< Null if there is no resource, or the resource has no native resource. */
				u32 ChangeStamp = 0; /**< Change stamp of the texture or buffer when Handle was resolved. Zero if there is none. */
			};

			/** Returns the resource binding at @p slot, or null if the set has none, such as for a uniform buffer bound as a root CBV. */
			DescriptorBinding* FindDescriptorBinding(u32 slot);

			/**
			 * Stores @p descriptor at @p arrayIndex of @p binding, records in the element's resource data that it is resolved, and flags the
			 * packed table dirty. Ignores out of range array indices.
			 */
			void StoreDescriptor(DescriptorBinding& binding, u32 arrayIndex, const ResolvedDescriptor& descriptor);

			/** Resolves the constant buffer view of @p buffer at @p offset bytes. @p buffer may be null. */
			static ResolvedDescriptor ResolveCBV(const D3D12GpuBuffer* buffer, u32 offset);

			/** Resolves the shader resource view of @p surface of @p texture. @p texture may be null. */
			static ResolvedDescriptor ResolveSRV(D3D12Texture* texture, const TextureSurface& surface);

			/** Resolves the unordered access view of @p surface of @p texture. @p texture may be null. */
			static ResolvedDescriptor ResolveUAV(D3D12Texture* texture, const TextureSurface& surface);

			/** Resolves the descriptor of @p sampler. A null @p sampler resolves to a null handle, which reads as the default sampler. */
			static ResolvedDescriptor ResolveSampler(SamplerState* sampler);

			/** Resolves the shader resource view of @p accelerationStructure. @p accelerationStructure may be null. */
			static ResolvedDescriptor ResolveAccelerationStructure(GpuAccelerationStructure* accelerationStructure);

			/**
			 * Resolves the view of a storage buffer bound at @p slot to @p binding: its unordered access view if the binding is read-write, and
			 * its shader resource view otherwise, of the binding's view type. Typed views read the elements as @p format. Falls back to the other
			 * view if the buffer lacks the requested one. @p buffer may be null.
			 */
			ResolvedDescriptor ResolveStorageBuffer(const D3D12GpuBuffer* buffer, const DescriptorBinding& binding, GpuBufferFormat format, u32 slot) const;

			D3D12GpuDevice& mDevice;

			UnorderedMap<u32, DescriptorBinding> mDescriptorBindings; /**< Resource (CBV/SRV/UAV) descriptor bindings, keyed by slot. */
			UnorderedMap<u32, DescriptorBinding> mSamplerBindings; /**< Sampler descriptor bindings, keyed by slot. */
			UnorderedMap<u32, RootConstantBuffer> mRootConstantBuffers; /**< Uniform buffers bound as root CBV descriptors, keyed by slot. */

			DescriptorTable mResourceTable; /**< Packed CBV/SRV/UAV table. */
			DescriptorTable mSamplerTable; /**< Packed sampler table. */
		};

		/** @} */
	} // namespace render
} // namespace b3d
