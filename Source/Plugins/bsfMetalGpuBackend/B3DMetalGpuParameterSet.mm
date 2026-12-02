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

			/** Returns the stages that reference the binding of @p type at @p slot; no stages when the layout has no such binding. */
			GpuProgramStageBits GetBindingStages(const MetalGpuPipelineParameterSetLayout& layout, GpuParameterType type, u32 slot)
			{
				if (const MetalArgumentBufferBinding* binding = layout.FindBinding(type, slot))
					return binding->Stages;

				if (type == GpuParameterType::UniformBuffer)
				{
					if (const MetalDynamicUniformBufferBinding* binding = layout.FindDynamicUniformBufferBinding(slot))
						return binding->Stages;
				}

				return GpuProgramStageBit::None;
			}

			GpuAccessFlags GetStorageBufferAccessFlags(const MetalGpuPipelineParameterSetLayout& layout, u32 slot)
			{
				const MetalArgumentBufferBinding* binding = layout.FindBinding(GpuParameterType::StorageBuffer, slot);
				if (binding != nullptr && GpuObjectParameterTypeInformation::IsReadWriteBuffer(binding->ObjectType))
					return GpuAccessFlag::Read | GpuAccessFlag::Write;

				return GpuAccessFlag::Read;
			}
		} // namespace

		MetalGpuParameters::MetalGpuParameters(MetalGpuDevice& gpuDevice, const TShared<GpuPipelineParameterSetLayout>& parameterSetLayout, u32 setIndex, MetalGpuParameterSetPool* pool)
			: GpuParameterSet(parameterSetLayout, setIndex), mGpuDevice(gpuDevice), mPool(pool)
		{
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

					// Zeroed to match the default ArgumentElement::Value, so the first PrepareForBind writes every entry
					// whose resolved value is non-zero (dummy buffers and default samplers included).
					if (mArgumentBuffer == nil)
						B3D_LOG(Error, LogRenderBackend, "Failed to allocate a {0}-byte Metal argument buffer for parameter set {1}.", bufferSize, GetSet());
					else
						std::memset((u8*)[mArgumentBuffer contents] + mArgumentBufferOffset, 0, (size_t)bufferSize);
				}

				mElements.assign((size_t)mMetalLayout->GetResourceCount(), ArgumentElement());
				mDefaultSampler = std::static_pointer_cast<MetalSamplerState>(mGpuDevice.FindOrCreateSamplerState(SamplerStateCreateInformation()));
			}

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

			if (!GpuParameterSet::SetUniformBuffer(slot, uniformBuffer, arrayIndex, offset))
				return false;

			mBindingsDirty = true;
			return true;
		}

		bool MetalGpuParameters::SetSampledTexture(u32 slot, const TShared<Texture>& texture, const TextureSurface& surface, u32 arrayIndex)
		{
			if (!GpuParameterSet::SetSampledTexture(slot, texture, surface, arrayIndex))
				return false;

			mBindingsDirty = true;
			return true;
		}

		bool MetalGpuParameters::SetStorageTexture(u32 slot, const TShared<Texture>& texture, const TextureSurface& surface, u32 arrayIndex)
		{
			if (!GpuParameterSet::SetStorageTexture(slot, texture, surface, arrayIndex))
				return false;

			mBindingsDirty = true;
			return true;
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

			if (!GpuParameterSet::SetStorageBuffer(slot, buffer, arrayIndex, view))
				return false;

			mBindingsDirty = true;
			return true;
		}

		bool MetalGpuParameters::SetSamplerState(u32 slot, const TShared<SamplerState>& sampler, u32 arrayIndex)
		{
			if (!GpuParameterSet::SetSamplerState(slot, sampler, arrayIndex))
				return false;

			mBindingsDirty = true;
			return true;
		}

		bool MetalGpuParameters::SetAccelerationStructure(u32 slot, const TShared<GpuAccelerationStructure>& accelerationStructure, u32 arrayIndex)
		{
			if (!GpuParameterSet::SetAccelerationStructure(slot, accelerationStructure, arrayIndex))
				return false;

			mBindingsDirty = true;
			return true;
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

		u64 MetalGpuParameters::PrepareForBind()
		{
			if (mMetalLayout == nullptr || mArgumentBuffer == nil)
				return mGeneration;

			const TArray<MetalArgumentBufferBinding>& bindings = mMetalLayout->GetBindings();

			// Buffers and textures can swap their backing Metal resource under a stable engine-side wrapper
			// (RecreateInternalBuffer / RecreateInternalTexture on discard writes) without any Set* call firing,
			// which would leave a stale handle in the argument buffer. Re-check the native handles at every bind.
			if (!mBindingsDirty)
			{
				for (const MetalArgumentBufferBinding& binding : bindings)
				{
					if (binding.Type == GpuParameterType::Sampler)
						continue;

					for (u32 arrayIndex = 0; arrayIndex < binding.ArraySize && !mBindingsDirty; arrayIndex++)
					{
						const u32 sequentialResourceIndex = mParameterSetLayout->GetSequentialResourceIndex(binding.Slot, arrayIndex);

						__unsafe_unretained id<MTLResource> nativeHandle = nil;
						switch (binding.Type)
						{
						case GpuParameterType::UniformBuffer:
							if (auto* buffer = static_cast<MetalGpuBuffer*>(mUniformBufferData[sequentialResourceIndex].Buffer.get()))
								nativeHandle = buffer->GetMetalBuffer();
							break;
						case GpuParameterType::StorageBuffer:
							if (auto* buffer = static_cast<MetalGpuBuffer*>(mStorageBufferData[sequentialResourceIndex].Buffer.get()))
								nativeHandle = buffer->GetMetalBuffer();
							break;
						case GpuParameterType::SampledTexture:
						{
							// The view of a virtual texture also changes with its resident mip level
							const TextureData& data = mSampledTextureData[sequentialResourceIndex];
							if (auto* texture = static_cast<MetalTexture*>(data.Texture.get()))
								nativeHandle = texture->GetPageTable() != nullptr ? texture->GetSampledView(data.Surface) : texture->GetMetalTexture();
							break;
						}
						case GpuParameterType::StorageTexture:
							if (auto* texture = static_cast<MetalTexture*>(mStorageTextureData[sequentialResourceIndex].Texture.get()))
								nativeHandle = texture->GetMetalTexture();
							break;
						case GpuParameterType::AccelerationStructure:
							if (auto* accelerationStructure = static_cast<MetalGpuAccelerationStructure*>(mAccelerationStructures[sequentialResourceIndex].get()))
								nativeHandle = accelerationStructure->GetMetalResource()->GetMetalHandle();
							break;
						default:
							break;
						}

						if (mElements[binding.FirstResourceIndex + arrayIndex].NativeHandle != nativeHandle)
							mBindingsDirty = true;
					}

					if (mBindingsDirty)
						break;
				}

				if (!mBindingsDirty)
					return mGeneration;
			}

			id<MTLBuffer> dummyBuffer = mGpuDevice.GetDummyArgumentBuffer();
			id<MTLSamplerState> defaultSampler = mDefaultSampler != nullptr ? mDefaultSampler->GetMetalSampler() : nil;

			// Gets writeable argument buffer memory. If the current argument buffer does not exist or is being used, a new buffer is allocated, and buffer generation incremented.
			const auto fnGetWritableArgumentBytes = [this]() -> u8*
			{
				const bool isArgumentBufferBound = mArgumentBufferResource != nullptr ? mArgumentBufferResource->IsBound() : mPool != nullptr;
				if (isArgumentBufferBound)
				{
					const u64 bufferSize = mMetalLayout->GetArgumentBufferSize();
					const u8* oldBytes = (const u8*)[mArgumentBuffer contents] + mArgumentBufferOffset;

					id<MTLBuffer> newBuffer = nil;
					MetalArgumentBuffer* newResource = nullptr;
					u64 newOffset = 0;
					if (mPool != nullptr)
					{
						const u32 alignment = std::max<u32>(1u, mMetalLayout->GetArgumentBufferAlignment());
						newBuffer = mPool->AcquireArgumentBufferSlice(bufferSize, alignment, newOffset);
					}
					else
					{
						newResource = CreateArgumentBuffer(mGpuDevice, bufferSize);
						newBuffer = newResource != nullptr ? newResource->GetMetalBuffer() : nil;
					}

					if (newBuffer != nil)
					{
						std::memcpy((u8*)[newBuffer contents] + newOffset, oldBytes, (size_t)bufferSize);

						if (mArgumentBufferResource != nullptr)
							mArgumentBufferResource->Destroy();

						mArgumentBuffer = newBuffer;
						mArgumentBufferResource = newResource;
						mArgumentBufferOffset = newOffset;
						++mGeneration;
					}
					else
					{
						B3D_LOG(Error, LogRenderBackend,
							"Failed to copy-on-write a {0}-byte Metal argument buffer for parameter set {1}. "
							"Draws already recorded against it may read corrupted bindings.",
							mMetalLayout->GetArgumentBufferSize(), GetSet());
					}
				}

				return (u8*)[mArgumentBuffer contents] + mArgumentBufferOffset;
			};

			u8* argumentBytes = nullptr;
			bool resolvedResourcesChanged = false;
			for (const MetalArgumentBufferBinding& binding : bindings)
			{
				for (u32 arrayIndex = 0; arrayIndex < binding.ArraySize; arrayIndex++)
				{
					const u32 sequentialResourceIndex = mParameterSetLayout->GetSequentialResourceIndex(binding.Slot, arrayIndex);

					u64 value = 0;
					id<MTLResource> resolvedResource = nil;
					__unsafe_unretained id<MTLResource> nativeHandle = nil;
					switch (binding.Type)
					{
					case GpuParameterType::UniformBuffer:
					{
						const UniformBufferData& data = mUniformBufferData[sequentialResourceIndex];
						auto* buffer = static_cast<MetalGpuBuffer*>(data.Buffer.get());
						id<MTLBuffer> metalBuffer = buffer != nullptr ? buffer->GetMetalBuffer() : nil;
						nativeHandle = metalBuffer;

						if (metalBuffer == nil)
							metalBuffer = dummyBuffer;

						value = metalBuffer != nil ? (u64)metalBuffer.gpuAddress + data.Offset : 0;
						resolvedResource = metalBuffer;
						break;
					}
					case GpuParameterType::StorageBuffer:
					{
						const StorageBufferData& data = mStorageBufferData[sequentialResourceIndex];
						auto* buffer = static_cast<MetalGpuBuffer*>(data.Buffer.get());
						id<MTLBuffer> metalBuffer = buffer != nullptr ? buffer->GetMetalBuffer() : nil;
						nativeHandle = metalBuffer;

						// Typed buffers are read through a texture buffer view, and structured and byte address buffers through a pointer
						if (GpuObjectParameterTypeInformation::IsTypedBuffer(binding.ObjectType))
						{
							const bool writable = binding.ObjectType == GPOT_RWTYPED_BUFFER;
							id<MTLTexture> view = buffer != nullptr ? buffer->GetTextureBufferView(data.View.Format, data.View.Offset, data.View.Range, writable) : nil;

							value = view != nil ? MetalUtility::GetArgumentValue(view.gpuResourceID) : 0;
							resolvedResource = view;
							break;
						}

						if (metalBuffer == nil)
							metalBuffer = dummyBuffer;

						value = metalBuffer != nil ? (u64)metalBuffer.gpuAddress + data.View.Offset : 0;
						resolvedResource = metalBuffer;
						break;
					}
					case GpuParameterType::SampledTexture:
					case GpuParameterType::StorageTexture:
					{
						const TextureData& data = binding.Type == GpuParameterType::SampledTexture ? mSampledTextureData[sequentialResourceIndex] : mStorageTextureData[sequentialResourceIndex];
						auto* texture = static_cast<MetalTexture*>(data.Texture.get());
						const bool isSampled = binding.Type == GpuParameterType::SampledTexture;

						id<MTLTexture> view = nil;
						if (texture != nullptr)
						{
							view = isSampled ? texture->GetSampledView(data.Surface) : texture->GetSubresourceView(data.Surface, true);

							// The handle PrepareForBind() compares
							nativeHandle = isSampled && texture->GetPageTable() != nullptr ? view : texture->GetMetalTexture();
						}
						value = view != nil ? MetalUtility::GetArgumentValue(view.gpuResourceID) : 0;
						resolvedResource = view;
						break;
					}
					case GpuParameterType::AccelerationStructure:
					{
						auto* accelerationStructure = static_cast<MetalGpuAccelerationStructure*>(mAccelerationStructures[sequentialResourceIndex].get());
						id<MTLAccelerationStructure> metalAccelerationStructure = accelerationStructure != nullptr ? accelerationStructure->GetMetalResource()->GetMetalHandle() : nil;
						nativeHandle = metalAccelerationStructure;

						// A zero entry reads as a null structure, which rays never hit
						value = metalAccelerationStructure != nil ? MetalUtility::GetArgumentValue(metalAccelerationStructure.gpuResourceID) : 0;
						resolvedResource = metalAccelerationStructure;
						break;
					}
					case GpuParameterType::Sampler:
					{
						// Samplers are stage-inherent in Metal and never need residency, so they resolve to no resource
						auto* sampler = static_cast<MetalSamplerState*>(mSamplerStates[sequentialResourceIndex].get());
						id<MTLSamplerState> metalSampler = sampler != nullptr ? sampler->GetMetalSampler() : nil;
						if (metalSampler == nil)
							metalSampler = defaultSampler;

						value = metalSampler != nil ? MetalUtility::GetArgumentValue(metalSampler.gpuResourceID) : 0;
						break;
					}
					default:
						break;
					}

					ArgumentElement& element = mElements[binding.FirstResourceIndex + arrayIndex];
					element.NativeHandle = nativeHandle;

					if (element.ResolvedResource != resolvedResource)
					{
						element.ResolvedResource = resolvedResource;
						resolvedResourcesChanged = true;
					}

					if (element.Value == value)
						continue;

					const u64 byteOffset = binding.ByteOffset + (u64)arrayIndex * binding.ByteStride;
					if (byteOffset + sizeof(value) > mMetalLayout->GetArgumentBufferSize())
					{
						B3D_LOG(Error, LogRenderBackend, "Metal argument-buffer write is outside the reflected layout. Set: {0}, slot: {1}, type: {2}.", GetSet(), binding.Slot, (u32)binding.Type);
						continue;
					}

					if (argumentBytes == nullptr)
						argumentBytes = fnGetWritableArgumentBytes();

					std::memcpy(argumentBytes + byteOffset, &value, sizeof(value));
					element.Value = value;
				}
			}

			// The resolved resource set changed
			if (resolvedResourcesChanged)
				++mGeneration;

			mBindingsDirty = false;

			return mGeneration;
		}

		bool MetalGpuParameters::TrackResources(GpuResourceTracker& resourceTracker, const TInlineArray<u32, 4>& dynamicOffsetOverrides, bool compute) const
		{
			if (mMetalLayout == nullptr)
				return true;

			const MetalGpuPipelineParameterSetLayout& layout = *mMetalLayout;

			// Walks every binding of @p type in the engine layout (including dynamic-offset uniform buffers, which have
			// no argument-buffer entry), calling @p fnVisit with the binding's slot and array size. Bindings the stages
			// of the pipeline never read are skipped.
			const auto fnForEachBinding = [this, &layout, compute](GpuParameterType type, const auto& fnVisit)
			{
				const u32 bindingCount = mParameterSetLayout->GetBindingCount(type);
				for (u32 bindingIndex = 0; bindingIndex < bindingCount; bindingIndex++)
				{
					const u32 slot = mParameterSetLayout->GetSlot(type, bindingIndex);
					const GpuProgramStageBits stages = GetBindingStages(layout, type, slot);
					const bool isUsed = compute
						? stages.IsSet(GpuProgramStageBit::Compute)
						: stages.IsSetAny(GpuProgramStageBit::Vertex | GpuProgramStageBit::Hull | GpuProgramStageBit::Domain | GpuProgramStageBit::Fragment);
					if (!isUsed)
						continue;

					if (!fnVisit(slot, mParameterSetLayout->GetArraySize(type, bindingIndex)))
						return false;
				}

				return true;
			};

			const bool trackedUniformBuffers = fnForEachBinding(GpuParameterType::UniformBuffer,
				[&](u32 slot, u32 arraySize)
				{
					for (u32 arrayIndex = 0; arrayIndex < arraySize; arrayIndex++)
					{
						const UniformBufferData& data = mUniformBufferData[mParameterSetLayout->GetSequentialResourceIndex(slot, arrayIndex)];
						auto* buffer = static_cast<MetalGpuBuffer*>(data.Buffer.get());
						MetalBuffer* resource = buffer != nullptr ? buffer->GetMetalResource() : nullptr;
						if (resource == nullptr)
							continue;

						u32 offset = data.Offset;
						const u32 dynamicOffsetIndex = mParameterSetLayout->GetDynamicOffsetIndex(slot, arrayIndex);
						if (dynamicOffsetIndex < (u32)dynamicOffsetOverrides.Size() && dynamicOffsetOverrides[dynamicOffsetIndex] != ~0u)
							offset = dynamicOffsetOverrides[dynamicOffsetIndex];

						resourceTracker.TrackBufferUsage(resource, GpuAccessFlag::Read, offset);
					}

					return true;
				});

			const bool trackedStorageBuffers = fnForEachBinding(GpuParameterType::StorageBuffer,
				[&](u32 slot, u32 arraySize)
				{
					const GpuAccessFlags accessFlags = GetStorageBufferAccessFlags(layout, slot);
					for (u32 arrayIndex = 0; arrayIndex < arraySize; arrayIndex++)
					{
						const StorageBufferData& data = mStorageBufferData[mParameterSetLayout->GetSequentialResourceIndex(slot, arrayIndex)];
						auto* buffer = static_cast<MetalGpuBuffer*>(data.Buffer.get());
						MetalBuffer* resource = buffer != nullptr ? buffer->GetMetalResource() : nullptr;
						if (resource != nullptr)
							resourceTracker.TrackBufferUsage(resource, accessFlags, data.View.Offset);
					}

					return true;
				});

			const auto fnTrackTextures = [&](GpuParameterType type, const TextureData* textureData, GpuAccessFlags access)
			{
				return fnForEachBinding(type,
					[&](u32 slot, u32 arraySize)
					{
						for (u32 arrayIndex = 0; arrayIndex < arraySize; arrayIndex++)
						{
							const TextureData& data = textureData[mParameterSetLayout->GetSequentialResourceIndex(slot, arrayIndex)];
							auto* texture = static_cast<MetalTexture*>(data.Texture.get());
							MetalImage* resource = texture != nullptr ? texture->GetMetalResource() : nullptr;
							if (resource == nullptr)
								continue;

							GpuTextureSubresourceRange range = resource->GetRange(data.Surface);
							// GetRange() reports resource aspects, while sampling a depth-stencil texture only reads the
							// depth plane. Keep the tracked range to that plane so a read-only depth attachment can be sampled
							// while its stencil aspect is still being written.
							if (type == GpuParameterType::SampledTexture && range.AspectMask.IsSet(GpuTextureAspectFlag::Depth))
								range.AspectMask = GpuTextureAspectFlag::Depth;

							if (!resourceTracker.TrackShaderImageUsage(resource, range, access))
								return false;
						}

						return true;
					});
			};

			// Bottom levels a top level references are kept alive by the top level itself (see GpuAccelerationStructure)
			const bool trackedAccelerationStructures = fnForEachBinding(GpuParameterType::AccelerationStructure,
				[&](u32 slot, u32 arraySize)
				{
					for (u32 arrayIndex = 0; arrayIndex < arraySize; arrayIndex++)
					{
						auto* accelerationStructure = static_cast<MetalGpuAccelerationStructure*>(mAccelerationStructures[mParameterSetLayout->GetSequentialResourceIndex(slot, arrayIndex)].get());
						if (accelerationStructure != nullptr)
							resourceTracker.TrackResourceUsage(accelerationStructure->GetMetalResource(), GpuAccessFlag::Read);
					}

					return true;
				});

			return trackedUniformBuffers && trackedStorageBuffers && trackedAccelerationStructures
				&& fnTrackTextures(GpuParameterType::SampledTexture, mSampledTextureData, GpuAccessFlag::Read)
				&& fnTrackTextures(GpuParameterType::StorageTexture, mStorageTextureData, GpuAccessFlag::Read | GpuAccessFlag::Write);
		}

		id<MTLResource> MetalGpuParameters::GetCachedResource(u32 resourceIndex) const
		{
			if (resourceIndex >= (u32)mElements.size())
				return nil;

			return mElements[resourceIndex].ResolvedResource;
		}
	} // namespace render
} // namespace b3d
