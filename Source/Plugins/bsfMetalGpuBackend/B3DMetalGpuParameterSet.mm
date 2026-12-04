//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DMetalGpuParameterSet.h"
#include "B3DMetalGpuDevice.h"
#include "B3DMetalGpuPipelineParameterLayout.h"
#include "B3DMetalGpuParameterSetPool.h"
#include "B3DMetalGpuBuffer.h"
#include "B3DMetalGpuMemoryManager.h"
#include "B3DMetalResourceManager.h"
#include "GpuBackend/B3DGpuResourceTracker.h"
#include "B3DMetalTexture.h"
#include "B3DMetalSamplerState.h"
#include "B3DMetalUtility.h"
#include "B3DMetalGpuAccelerationStructure.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "Debug/B3DLog.h"

namespace b3d
{
	namespace render
	{
		MetalArgumentBuffer::MetalArgumentBuffer(MetalResourceManager* owner, id<MTLBuffer> buffer, const GpuAllocation& allocation)
			: MetalResource(owner, StringView()), mBuffer(buffer), mAllocation(allocation)
		{ }

		MetalArgumentBuffer::~MetalArgumentBuffer()
		{
			GetDevice().GetMemoryManager().FreeMemory(mBuffer, mAllocation);
			mBuffer = nullptr;
		}

		namespace
		{
			/**
			 * Places a @p size-byte shared-storage argument buffer through the device's persistent shared memory allocator and
			 * wraps it in a tracked resource. Returns null on failure.
			 */
			MetalArgumentBuffer* CreateArgumentBuffer(MetalGpuDevice& device, u64 size)
			{
				MetalGpuMemoryManager& memoryManager = device.GetMemoryManager();
				const MetalMemoryType memoryType = MetalMemoryType::Shared;

				GpuAllocation allocation;
				id<MTLBuffer> buffer = memoryManager.CreateBuffer(size, memoryType, GpuAllocation::CreatePending(memoryManager.GetPersistentAllocator(ToGpuMemoryType(memoryType))), allocation);
				if (buffer == nil)
					return nullptr;

				return device.GetResourceManager().Create<MetalArgumentBuffer>(buffer, allocation);
			}

			bool ValidateBufferRange(const TShared<GpuBuffer>& buffer, u32 offset, u32 range, const char* bindingType)
			{
				if (buffer == nullptr)
					return offset == 0 && range == 0;

				// Dynamic offsets address individual suballocations, so the valid range spans the whole buffer
				const u32 bufferSize = buffer->GetTotalSize();
				if ((offset & 15u) != 0 || offset >= bufferSize || (range != 0 && ((u64)offset + range > bufferSize)))
				{
					B3D_LOG(Error, LogRenderBackend,
						"Metal {0} binding has an invalid offset/range. Offset: {1}, range: {2}, buffer size: {3}. "
						"Offsets must be 16-byte aligned.", bindingType, offset, range, bufferSize);
					return false;
				}

				return true;
			}
		} // namespace

		MetalGpuParameters::MetalGpuParameters(MetalGpuDevice& gpuDevice, const TShared<GpuPipelineParameterSetLayout>& parameterSetLayout, u32 setIndex, MetalGpuParameterSetPool& pool)
			: GpuParameterSet(parameterSetLayout, setIndex), mGpuDevice(gpuDevice), mPool(pool.GetMode() == GpuParameterSetPoolMode::Transient ? &pool : nullptr)
		{
			mOwnerPool = &pool;
			mMetalLayout = static_cast<const MetalGpuPipelineParameterSetLayout*>(parameterSetLayout.get());
		}

		MetalGpuParameters::~MetalGpuParameters()
		{
			if (mArgumentBufferResource != nullptr)
				mArgumentBufferResource->Destroy();
		}

		void MetalGpuParameters::Initialize()
		{
			if (mMetalLayout != nullptr)
			{
				const u64 bufferSize = mMetalLayout->GetArgumentBufferSize();
				if (bufferSize != 0)
				{
					// Transient sets sub-allocate a slice from their pool, which recycles it wholesale on Reset().
					// Persistent sets place their own buffer through the memory manager. Either way the storage
					// is shared, keeping the argument buffer CPU-writable without explicit synchronization.
					if (mPool != nullptr)
					{
						const u32 alignment = std::max<u32>(1u, mMetalLayout->GetArgumentBufferAlignment());
						u64 offset = 0;
						mArgumentBuffer = mPool->AcquireArgumentBufferSlice(bufferSize, alignment, offset);
						mArgumentBufferOffset = offset;
					}
					else
					{
						mArgumentBufferResource = CreateArgumentBuffer(mGpuDevice, bufferSize);
						mArgumentBuffer = mArgumentBufferResource != nullptr ? mArgumentBufferResource->GetMetalBuffer() : nil;
						mArgumentBufferOffset = 0;
					}

					// Zeroed to match the CPU copy, so updates only need to copy it once an entry resolves to a non-zero value
					if (mArgumentBuffer == nil)
						B3D_LOG(Error, LogRenderBackend, "Failed to allocate a {0}-byte Metal argument buffer for parameter set {1}.", bufferSize, GetSet());
					else
						std::memset((u8*)[mArgumentBuffer contents] + mArgumentBufferOffset, 0, (size_t)bufferSize);
				}

				mArgumentData.assign((size_t)bufferSize, 0);
				mElements.assign((size_t)mMetalLayout->GetResourceCount(), ArgumentElement());
				mDefaultSampler = std::static_pointer_cast<MetalSamplerState>(mGpuDevice.FindOrCreateSamplerState(SamplerStateCreateInformation()));
			}

			// The first flush or bind resolves every entry, so empty slots get dummy buffers and the default sampler
			MarkDescriptorsDirty();
			GpuParameterSet::Initialize();
		}

		bool MetalGpuParameters::IsArgumentBufferAllocated() const
		{
			if (mMetalLayout == nullptr || mMetalLayout->GetArgumentBufferSize() == 0)
				return true;

			if (mArgumentBuffer == nil)
				return false;

			return true;
		}

		bool MetalGpuParameters::SetUniformBuffer(u32 slot, const TShared<GpuBuffer>& uniformBuffer, u32 arrayIndex, u32 offset)
		{
			if (!ValidateBufferRange(uniformBuffer, offset, uniformBuffer != nullptr ? uniformBuffer->GetSuballocationSize() : 0, "uniform-buffer"))
				return false;

			return GpuParameterSet::SetUniformBuffer(slot, uniformBuffer, arrayIndex, offset);
		}

		bool MetalGpuParameters::SetStorageBuffer(u32 slot, const TShared<GpuBuffer>& buffer, u32 arrayIndex, GpuBufferViewInformation view)
		{
			const MetalArgumentBufferBinding* binding = mMetalLayout != nullptr ? mMetalLayout->FindBinding(GpuParameterType::StorageBuffer, slot) : nullptr;
			const GpuParameterObjectType objectType = binding != nullptr ? binding->ObjectType : GPOT_UNKNOWN;
			if (objectType != GPOT_STRUCTURED_BUFFER && objectType != GPOT_RWSTRUCTURED_BUFFER && !GpuObjectParameterTypeInformation::IsTypedBuffer(objectType) && !GpuObjectParameterTypeInformation::IsByteAddressBuffer(objectType))
			{
				B3D_LOG(Error, LogRenderBackend, "Metal storage buffers with counters are not supported. Slot: {0}.", slot);
				return false;
			}

			if (!ValidateBufferRange(buffer, view.Offset, view.Range, "storage-buffer"))
				return false;

			return GpuParameterSet::SetStorageBuffer(slot, buffer, arrayIndex, view);
		}

		GpuBuffer* MetalGpuParameters::GetBoundUniformBuffer(u32 slot, u32& outOffset) const
		{
			const u32 sequentialResourceIndex = mParameterSetLayout->GetSequentialResourceIndex(slot, 0);
			if (sequentialResourceIndex == ~0u)
			{
				outOffset = 0;
				return nullptr;
			}

			outOffset = mUniformBufferData[sequentialResourceIndex].Offset;
			return mUniformBufferData[sequentialResourceIndex].Buffer.get();
		}

		void MetalGpuParameters::Flush(TArrayView<const GpuRenderPassAttachmentUsage> attachments)
		{
			B3D_ASSERT(IsOwnedByThisThread() && "Parameter sets can only be flushed on the thread that owns their pool.");

			UpdateDescriptors(true, nullptr, nullptr, false);
		}

		bool MetalGpuParameters::PrepareForBind(GpuResourceTracker* resourceTracker, const TInlineArray<u32, 4>& dynamicOffsetOverrides, bool compute)
		{
			// Only the owner thread writes the set. Other threads, such as those recording a frame graph in parallel, bind it as it was flushed.
			return UpdateDescriptors(IsOwnedByThisThread(), resourceTracker, &dynamicOffsetOverrides, compute);
		}

		bool MetalGpuParameters::UpdateDescriptors(bool canWrite, GpuResourceTracker* resourceTracker, const TInlineArray<u32, 4>* dynamicOffsetOverrides, bool compute)
		{
			if (mMetalLayout == nullptr)
				return true;

			const MetalGpuPipelineParameterSetLayout& layout = *mMetalLayout;
			const u64 argumentBufferSize = layout.GetArgumentBufferSize();

			// Bindings the stages of the pipeline never read are not tracked
			GpuProgramStageBits trackedStages = GpuProgramStageBit::Compute;
			if (!compute)
				trackedStages = GpuProgramStageBit::Vertex | GpuProgramStageBit::Hull | GpuProgramStageBit::Domain | GpuProgramStageBit::Fragment;

			id<MTLBuffer> dummyBuffer = mGpuDevice.GetDummyArgumentBuffer();
			id<MTLSamplerState> defaultSampler = mDefaultSampler != nullptr ? mDefaultSampler->GetMetalSampler() : nil;

			// Writes the resolved value of an element into the CPU copy of the argument buffer
			const auto fnStoreElement = [this, argumentBufferSize](const MetalArgumentBufferBinding& binding, u32 arrayIndex, u64 value, id<MTLResource> resolvedResource)
			{
				mElements[binding.FirstResourceIndex + arrayIndex].ResolvedResource = resolvedResource;

				const u64 byteOffset = binding.ByteOffset + (u64)arrayIndex * binding.ByteStride;
				if (byteOffset + sizeof(value) > argumentBufferSize)
				{
					B3D_LOG(Error, LogRenderBackend, "Metal argument-buffer write is outside the reflected layout. Set: {0}, slot: {1}, type: {2}.", GetSet(), binding.Slot, (u32)binding.Type);
					return;
				}

				u8* const entry = mArgumentData.data() + byteOffset;
				if (std::memcmp(entry, &value, sizeof(value)) == 0)
					return;

				std::memcpy(entry, &value, sizeof(value));
				mArgumentDataDirty = true;
			};

			// Each element is visited once, and the elements whose descriptors are dirty are resolved into the CPU copy. Set* calls mark the
			// descriptors of the elements they change dirty. Buffers and textures can also change what the argument buffer must hold without
			// any Set* call: a discard write or a relocation gives them a new backing Metal resource, and the resident mip level of a virtual
			// texture changes its sampled view. Their change stamp then differs from the one the element was resolved at. Slots without a
			// resource resolve at stamp zero. Samplers and acceleration structures keep their Metal object for their whole life. Without
			// canWrite nothing is resolved, and isFlushRequired records that something should have been.
			bool isFlushRequired = false;
			for (const MetalArgumentBufferBinding& binding : layout.GetBindings())
			{
				const bool isTracked = resourceTracker != nullptr && binding.Stages.IsSetAny(trackedStages);
				for (u32 arrayIndex = 0; arrayIndex < binding.ArraySize; arrayIndex++)
				{
					const u32 sequentialResourceIndex = mParameterSetLayout->GetSequentialResourceIndex(binding.Slot, arrayIndex);

					switch (binding.Type)
					{
					case GpuParameterType::UniformBuffer:
					{
						UniformBufferData& data = mUniformBufferData[sequentialResourceIndex];
						auto* const buffer = static_cast<MetalGpuBuffer*>(data.Buffer.get());

						const u32 changeStamp = buffer != nullptr ? buffer->GetChangeStamp() : 0;
						if (data.ResolvedChangeStamp != changeStamp)
						{
							if (!canWrite)
								isFlushRequired = true;
							else
							{
								// Slots without a Metal buffer read the dummy buffer
								id<MTLBuffer> metalBuffer = buffer != nullptr ? buffer->GetMetalBuffer() : nil;
								if (metalBuffer == nil)
									metalBuffer = dummyBuffer;

								fnStoreElement(binding, arrayIndex, metalBuffer != nil ? (u64)metalBuffer.gpuAddress + data.Offset : 0, metalBuffer);
								data.ResolvedChangeStamp = changeStamp;
							}
						}

						MetalBuffer* const resource = buffer != nullptr ? buffer->GetMetalResource() : nullptr;
						if (isTracked && resource != nullptr)
							resourceTracker->TrackBufferUsage(resource, GpuAccessFlag::Read, data.Offset);

						break;
					}
					case GpuParameterType::StorageBuffer:
					{
						StorageBufferData& data = mStorageBufferData[sequentialResourceIndex];
						auto* const buffer = static_cast<MetalGpuBuffer*>(data.Buffer.get());

						const u32 changeStamp = buffer != nullptr ? buffer->GetChangeStamp() : 0;
						if (data.ResolvedChangeStamp != changeStamp)
						{
							if (!canWrite)
								isFlushRequired = true;
							else if (GpuObjectParameterTypeInformation::IsTypedBuffer(binding.ObjectType))
							{
								// Typed buffers are read through a texture buffer view, and structured and byte address buffers through a pointer
								const bool writable = binding.ObjectType == GPOT_RWTYPED_BUFFER;
								id<MTLTexture> view = buffer != nullptr ? buffer->GetTextureBufferView(data.View.Format, data.View.Offset, data.View.Range, writable) : nil;

								fnStoreElement(binding, arrayIndex, view != nil ? MetalUtility::GetArgumentValue(view.gpuResourceID) : 0, view);
								data.ResolvedChangeStamp = changeStamp;
							}
							else
							{
								// See the uniform buffer case
								id<MTLBuffer> metalBuffer = buffer != nullptr ? buffer->GetMetalBuffer() : nil;
								if (metalBuffer == nil)
									metalBuffer = dummyBuffer;

								fnStoreElement(binding, arrayIndex, metalBuffer != nil ? (u64)metalBuffer.gpuAddress + data.View.Offset : 0, metalBuffer);
								data.ResolvedChangeStamp = changeStamp;
							}
						}

						MetalBuffer* const resource = buffer != nullptr ? buffer->GetMetalResource() : nullptr;
						if (isTracked && resource != nullptr)
						{
							const GpuAccessFlags accessFlags = GpuObjectParameterTypeInformation::IsReadWriteBuffer(binding.ObjectType) ? GpuAccessFlag::Read | GpuAccessFlag::Write : GpuAccessFlags(GpuAccessFlag::Read);
							resourceTracker->TrackBufferUsage(resource, accessFlags, data.View.Offset);
						}
						break;
					}
					case GpuParameterType::SampledTexture:
					case GpuParameterType::StorageTexture:
					{
						const bool isSampled = binding.Type == GpuParameterType::SampledTexture;
						TextureData& data = isSampled ? mSampledTextureData[sequentialResourceIndex] : mStorageTextureData[sequentialResourceIndex];
						auto* const texture = static_cast<MetalTexture*>(data.Texture.get());

						const u32 changeStamp = texture != nullptr ? texture->GetChangeStamp() : 0;
						if (data.ResolvedChangeStamp != changeStamp)
						{
							if (!canWrite)
								isFlushRequired = true;
							else
							{
								id<MTLTexture> view = nil;
								if (texture != nullptr)
									view = isSampled ? texture->GetSampledView(data.Surface) : texture->GetSubresourceView(data.Surface, true);

								fnStoreElement(binding, arrayIndex, view != nil ? MetalUtility::GetArgumentValue(view.gpuResourceID) : 0, view);
								data.ResolvedChangeStamp = changeStamp;
							}
						}

						MetalImage* const resource = texture != nullptr ? texture->GetMetalResource() : nullptr;
						if (isTracked && resource != nullptr)
						{
							GpuTextureSubresourceRange range = resource->GetRange(data.Surface);
							// GetRange() reports resource aspects, while sampling a depth-stencil texture only reads the depth plane. Keep the
							// tracked range to that plane so a read-only depth attachment can be sampled while its stencil aspect is still being
							// written.
							if (isSampled && range.AspectMask.IsSet(GpuTextureAspectFlag::Depth))
								range.AspectMask = GpuTextureAspectFlag::Depth;

							const GpuAccessFlags accessFlags = isSampled ? GpuAccessFlags(GpuAccessFlag::Read) : GpuAccessFlag::Read | GpuAccessFlag::Write;
							if (!resourceTracker->TrackShaderImageUsage(resource, range, accessFlags))
								return false;
						}
						break;
					}
					case GpuParameterType::AccelerationStructure:
					{
						AccelerationStructureData& data = mAccelerationStructureData[sequentialResourceIndex];
						auto* const accelerationStructure = static_cast<MetalGpuAccelerationStructure*>(data.AccelerationStructure.get());

						if (data.IsDescriptorDirty)
						{
							if (!canWrite)
								isFlushRequired = true;
							else
							{
								// A zero entry reads as a null structure, which rays never hit
								id<MTLAccelerationStructure> metalAccelerationStructure = accelerationStructure != nullptr ? accelerationStructure->GetMetalResource()->GetMetalHandle() : nil;
								fnStoreElement(binding, arrayIndex, metalAccelerationStructure != nil ? MetalUtility::GetArgumentValue(metalAccelerationStructure.gpuResourceID) : 0,
									metalAccelerationStructure);
								data.IsDescriptorDirty = false;
							}
						}

						// Bottom levels a top level references are kept alive by the top level itself (see GpuAccelerationStructure)
						if (isTracked && accelerationStructure != nullptr)
							resourceTracker->TrackResourceUsage(accelerationStructure->GetMetalResource(), GpuAccessFlag::Read);

						break;
					}
					case GpuParameterType::Sampler:
					{
						// Samplers are stage-inherent in Metal and never need residency or tracking, so they resolve to no resource
						SamplerStateData& data = mSamplerStateData[sequentialResourceIndex];
						if (!data.IsDescriptorDirty)
							break;

						if (!canWrite)
						{
							isFlushRequired = true;
							break;
						}

						auto* const sampler = static_cast<MetalSamplerState*>(data.Sampler.get());
						id<MTLSamplerState> metalSampler = sampler != nullptr ? sampler->GetMetalSampler() : nil;
						if (metalSampler == nil)
							metalSampler = defaultSampler;

						fnStoreElement(binding, arrayIndex, metalSampler != nil ? MetalUtility::GetArgumentValue(metalSampler.gpuResourceID) : 0, nil);
						data.IsDescriptorDirty = false;
						break;
					}
					default:
						break;
					}
				}
			}

			// Uniform buffers with a dynamic offset have no argument-buffer entry. They are read at the offset of the draw.
			if (resourceTracker != nullptr)
			{
				for (const MetalDynamicUniformBufferBinding& binding : layout.GetDynamicUniformBufferBindings())
				{
					if (!binding.Stages.IsSetAny(trackedStages))
						continue;

					const UniformBufferData& data = mUniformBufferData[mParameterSetLayout->GetSequentialResourceIndex(binding.Slot, 0)];
					auto* const buffer = static_cast<MetalGpuBuffer*>(data.Buffer.get());
					MetalBuffer* const resource = buffer != nullptr ? buffer->GetMetalResource() : nullptr;
					if (resource == nullptr)
						continue;

					u32 offset = data.Offset;
					if (dynamicOffsetOverrides != nullptr && binding.DynamicOffsetIndex < (u32)dynamicOffsetOverrides->Size() && (*dynamicOffsetOverrides)[binding.DynamicOffsetIndex] != ~0u)
						offset = (*dynamicOffsetOverrides)[binding.DynamicOffsetIndex];

					resourceTracker->TrackBufferUsage(resource, GpuAccessFlag::Read, offset);
				}
			}

			if (!canWrite)
			{
#if B3D_BUILD_TYPE_DEVELOPMENT
				if (isFlushRequired || mArgumentDataDirty)
				{
					B3D_LOG(Error, LogRenderBackend, "Parameter set {0} is bound on a thread that does not own it, but was not flushed for the bind. Flush it with "
						"GpuParameterSet::Flush() on the owner thread first.", GetSet());
				}
#else
				(void)isFlushRequired;
#endif

				return true;
			}

			if (!mArgumentDataDirty || mArgumentBuffer == nil)
				return true;

			// The CPU copy reaches the argument buffer last. An argument buffer that a command buffer uses is replaced by a new one, so recorded
			// work keeps reading the entries it was recorded with. Transient pool slices have no tracked resource, so they are always replaced.
			const bool isArgumentBufferBound = mArgumentBufferResource != nullptr ? mArgumentBufferResource->IsBound() : mPool != nullptr;
			if (isArgumentBufferBound)
			{
				id<MTLBuffer> newBuffer = nil;
				MetalArgumentBuffer* newResource = nullptr;
				u64 newOffset = 0;
				if (mPool != nullptr)
				{
					const u32 alignment = std::max<u32>(1u, layout.GetArgumentBufferAlignment());
					newBuffer = mPool->AcquireArgumentBufferSlice(argumentBufferSize, alignment, newOffset);
				}
				else
				{
					newResource = CreateArgumentBuffer(mGpuDevice, argumentBufferSize);
					newBuffer = newResource != nullptr ? newResource->GetMetalBuffer() : nil;
				}

				// The CPU copy stays dirty, so the next flush or bind tries again
				if (newBuffer == nil)
				{
					B3D_LOG(Error, LogRenderBackend, "Failed to allocate a new {0}-byte Metal argument buffer for parameter set {1}. Binds read its previous "
						"entries.", argumentBufferSize, GetSet());
					return true;
				}

				if (mArgumentBufferResource != nullptr)
					mArgumentBufferResource->Destroy();

				mArgumentBuffer = newBuffer;
				mArgumentBufferResource = newResource;
				mArgumentBufferOffset = newOffset;
			}

			std::memcpy((u8*)[mArgumentBuffer contents] + mArgumentBufferOffset, mArgumentData.data(), (size_t)argumentBufferSize);
			mArgumentDataDirty = false;

			return true;
		}

		id<MTLResource> MetalGpuParameters::GetCachedResource(u32 resourceIndex) const
		{
			if (resourceIndex >= (u32)mElements.size())
				return nil;

			return mElements[resourceIndex].ResolvedResource;
		}
	} // namespace render
} // namespace b3d
