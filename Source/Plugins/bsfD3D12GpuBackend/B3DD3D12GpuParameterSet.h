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
			 * Binds the packed descriptor tables and sets the root CBVs of bound uniform buffers. Must follow a call to PrepareForBind().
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
			 * Prepares the set for a bind with BindDescriptors(), and tracks the uses of the set's resources. On the thread that owns the
			 * set, flushes the set first (see Flush()).
			 *
			 * @param	resourceTracker		Tracker retaining resources and recording their accesses.
			 * @param	outRequiresBind		Set to true if a change only takes effect once the set is bound again with BindDescriptors(): the
			 *								call wrote a descriptor table, or a uniform buffer bound as a root CBV changed.
			 * @return						False if shader accesses overlap a writable attachment.
			 */
			bool PrepareForBind(GpuResourceTracker& resourceTracker, bool& outRequiresBind);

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
			 * @param	canWrite			True on the thread that owns the set.
			 * @param	resourceTracker		If not null, tracks the use of every resource the set references on it.
			 * @param	outRequiresBind		Set to true if a change only takes effect once the set is bound again with BindDescriptors(): the
			 *								call wrote a descriptor table, or a uniform buffer bound as a root CBV changed.
			 * @return						False if tracked shader accesses overlap a writable attachment.
			 */
			bool UpdateDescriptors(bool canWrite, GpuResourceTracker* resourceTracker, bool& outRequiresBind);

			/** One descriptor table of the set, packed as the set's own layout packs it (see D3D12GpuPipelineParameterSetLayout). */
			struct DescriptorTable
			{
				/**
				 * CPU descriptors copied into the GPU-visible range, one per table entry. Elements without a resource hold the null
				 * descriptor of their binding (see GetNullDescriptor()), since freshly allocated ranges contain stale data.
				 */
				Vector<D3D12_CPU_DESCRIPTOR_HANDLE> Descriptors;

				D3D12DescriptorTable* Resource = nullptr; /**< Tracked GPU-visible descriptor range used by recorded commands. Null for empty tables. */
				bool IsDirty = false; /**< True if Descriptors has changes that the GPU-visible range doesn't have yet. */
			};

			/** CPU descriptor of a parameter set element, and the change stamp it was resolved at. */
			struct ResolvedDescriptor
			{
				D3D12_CPU_DESCRIPTOR_HANDLE Handle = { 0 }; /**< Null if there is no resource, or the resource has no native resource. */
				u32 ChangeStamp = 0; /**< Change stamp of the texture or buffer when Handle was resolved. Zero if there is none. */
			};

			/** Returns the descriptor that elements of @p bindingLayout without a resource read: a null descriptor of the binding's type, or the default sampler. */
			D3D12_CPU_DESCRIPTOR_HANDLE GetNullDescriptor(const D3D12DescriptorBindingLayout& bindingLayout) const;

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
			 * Resolves the view of a storage buffer bound at @p slot as a parameter of @p objectType: its unordered access view if the type is
			 * read-write, and its shader resource view otherwise. Byte address buffers get raw views, and other buffers typed views that read
			 * the elements as @p format. Falls back to the other view if the buffer lacks the requested one. @p buffer may be null.
			 */
			ResolvedDescriptor ResolveStorageBuffer(const D3D12GpuBuffer* buffer, GpuParameterObjectType objectType, GpuBufferFormat format, u32 slot) const;

			D3D12GpuDevice& mDevice;

			DescriptorTable mResourceTable; /**< Packed CBV/SRV/UAV table. */
			DescriptorTable mSamplerTable; /**< Packed sampler table. */
		};

		/** @} */
	} // namespace render
} // namespace b3d
