//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DD3D12GpuParameterSet.h"
#include "B3DD3D12GpuParameterSetPool.h"
#include "B3DD3D12GpuDevice.h"
#include "B3DD3D12GpuPipelineParameterLayout.h"
#include "B3DD3D12GpuAccelerationStructure.h"
#include "B3DD3D12GpuBuffer.h"
#include "GpuBackend/B3DGpuResourceTracker.h"
#include "B3DD3D12Texture.h"
#include "B3DD3D12SamplerState.h"
#include "Managers/B3DD3D12DescriptorManager.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "Allocators/B3DFrameAllocator.h"
#include "GpuBackend/B3DGpuProgramParameterDescription.h"

#include <algorithm>

using namespace b3d;
using namespace b3d::render;

namespace
{
	/** Returns true if @p lhs and @p rhs place the same parameter at the same table offset. */
	bool IsSameBinding(const D3D12DescriptorBindingLayout& lhs, const D3D12DescriptorBindingLayout& rhs)
	{
		return lhs.Slot == rhs.Slot && lhs.TableOffset == rhs.TableOffset && lhs.DescriptorCount == rhs.DescriptorCount && lhs.Type == rhs.Type &&
			lhs.ObjectType == rhs.ObjectType;
	}
}

D3D12GpuParameters::D3D12GpuParameters(const TShared<GpuPipelineParameterSetLayout>& parameterSetLayout, D3D12GpuDevice& device, u32 setIndex,
	D3D12GpuParameterSetPool& pool)
	: GpuParameterSet(parameterSetLayout, setIndex), mDevice(device)
{
	mOwnerPool = &pool;
}

D3D12GpuParameters::~D3D12GpuParameters()
{
	if(mResourceTable.Resource != nullptr)
		mResourceTable.Resource->Destroy();

	if(mSamplerTable.Resource != nullptr)
		mSamplerTable.Resource->Destroy();
}

void D3D12GpuParameters::Initialize()
{
	const TShared<GpuPipelineParameterSetLayout>& setLayout = GetLayout();
	if (setLayout == nullptr)
		return;

	// Create the per-binding resource storage from this set's own layout, keyed by slot. The active pipeline supplies
	// the packed table offsets at bind time, allowing compatible parameter sets to be matched by slot.
	for (u32 typeIndex = 0; typeIndex < (u32)GpuParameterType::Count; typeIndex++)
	{
		const GpuParameterType type = (GpuParameterType)typeIndex;
		const u32 bindingCount = setLayout->GetBindingCount(type);

		for (u32 sequentialIndex = 0; sequentialIndex < bindingCount; sequentialIndex++)
		{
			const UniformInformation* uniformInformation = setLayout->TryGetUniformInformation(type, sequentialIndex);
			if (uniformInformation == nullptr)
				continue;

			// Dynamic uniform buffers occupy a root CBV descriptor instead of a descriptor table (this must
			// mirror the root signature's promotion choice, see D3D12GpuPipelineParameterLayout::CreateRootSignature).
			if (type == GpuParameterType::UniformBuffer && uniformInformation->DynamicOffsetIndex != ~0u)
			{
				RootConstantBuffer& rootBuffer = mRootConstantBuffers[uniformInformation->Slot];
				rootBuffer.DataIndex = uniformInformation->SequentialResourceIndex;
				rootBuffer.DynamicOffsetIndex = uniformInformation->DynamicOffsetIndex;

				continue;
			}

			const bool isSampler = type == GpuParameterType::Sampler;
			UnorderedMap<u32, DescriptorBinding>& bindings = isSampler ? mSamplerBindings : mDescriptorBindings;

			DescriptorBinding& binding = bindings[uniformInformation->Slot];
			binding.Descriptors.resize(uniformInformation->ArraySize);
			binding.Type = type;
			binding.FirstDataIndex = uniformInformation->SequentialResourceIndex;
			binding.IsReadWrite = type == GpuParameterType::StorageBuffer && GpuObjectParameterTypeInformation::IsReadWriteBuffer(uniformInformation->ObjectType);
			binding.BufferViewType = GpuObjectParameterTypeInformation::IsByteAddressBuffer(uniformInformation->ObjectType) ? GpuBufferViewType::Raw : GpuBufferViewType::Typed;

			// Fallback descriptor for elements the caller leaves unbound, matching the binding's declared type (see the field's documentation)
			D3D12DescriptorManager& descriptorManager = mDevice.GetDescriptorManager();
			switch (type)
			{
			case GpuParameterType::UniformBuffer:
				binding.NullDescriptorHandle = descriptorManager.GetNullCBVHandle();
				break;
			case GpuParameterType::SampledTexture:
				binding.NullDescriptorHandle = descriptorManager.GetNullSRVHandle(uniformInformation->ObjectType);
				break;
			case GpuParameterType::StorageTexture:
				binding.NullDescriptorHandle = descriptorManager.GetNullUAVHandle(uniformInformation->ObjectType);
				break;
			case GpuParameterType::StorageBuffer:
				binding.NullDescriptorHandle = binding.IsReadWrite ? descriptorManager.GetNullUAVHandle(uniformInformation->ObjectType) : descriptorManager.GetNullSRVHandle(uniformInformation->ObjectType);
				break;
			case GpuParameterType::Sampler:
				binding.NullDescriptorHandle = descriptorManager.GetDefaultSamplerCPUHandle();
				break;
			case GpuParameterType::AccelerationStructure:
				binding.NullDescriptorHandle = descriptorManager.GetNullSRVHandle(uniformInformation->ObjectType);
				break;
			default:
				break;
			}
		}
	}
}

bool D3D12GpuParameters::SetUniformBuffer(u32 slot, const TShared<GpuBuffer>& uniformBuffer, u32 arrayIndex, u32 offset)
{
	if (!GpuParameterSet::SetUniformBuffer(slot, uniformBuffer, arrayIndex, offset))
		return false;

	// Dynamic uniform buffers are bound as root CBVs: the buffer and its suballocation offset are read from
	// the base class's bound-buffer data at bind time, no descriptor is involved. With nothing to resolve, the element counts as resolved.
	const auto rootConstantBufferIterator = mRootConstantBuffers.find(slot);
	if (rootConstantBufferIterator != mRootConstantBuffers.end())
	{
		mUniformBufferData[rootConstantBufferIterator->second.DataIndex].ResolvedChangeStamp = uniformBuffer != nullptr ? uniformBuffer->GetChangeStamp() : 0;
		return true;
	}

	if (DescriptorBinding* binding = FindDescriptorBinding(slot))
		StoreDescriptor(*binding, arrayIndex, ResolveCBV(static_cast<const D3D12GpuBuffer*>(uniformBuffer.get()), offset));

	return true;
}

bool D3D12GpuParameters::SetSampledTexture(u32 slot, const TShared<Texture>& texture, const TextureSurface& surface, u32 arrayIndex)
{
	if (!GpuParameterSet::SetSampledTexture(slot, texture, surface, arrayIndex))
		return false;

	if (DescriptorBinding* binding = FindDescriptorBinding(slot))
		StoreDescriptor(*binding, arrayIndex, ResolveSRV(static_cast<D3D12Texture*>(texture.get()), surface));

	return true;
}

bool D3D12GpuParameters::SetStorageTexture(u32 slot, const TShared<Texture>& texture, const TextureSurface& surface, u32 arrayIndex)
{
	if (!GpuParameterSet::SetStorageTexture(slot, texture, surface, arrayIndex))
		return false;

	if (DescriptorBinding* binding = FindDescriptorBinding(slot))
		StoreDescriptor(*binding, arrayIndex, ResolveUAV(static_cast<D3D12Texture*>(texture.get()), surface));

	return true;
}

bool D3D12GpuParameters::SetStorageBuffer(u32 slot, const TShared<GpuBuffer>& buffer, u32 arrayIndex, GpuBufferViewInformation view)
{
	if (!GpuParameterSet::SetStorageBuffer(slot, buffer, arrayIndex, view))
		return false;

	// TODO(d3d12-port): view.Offset/Range are not applied (no engine callers currently pass them for storage buffers).
	if (DescriptorBinding* binding = FindDescriptorBinding(slot))
		StoreDescriptor(*binding, arrayIndex, ResolveStorageBuffer(static_cast<const D3D12GpuBuffer*>(buffer.get()), *binding, view.Format, slot));

	return true;
}

bool D3D12GpuParameters::SetSamplerState(u32 slot, const TShared<SamplerState>& sampler, u32 arrayIndex)
{
	if (!GpuParameterSet::SetSamplerState(slot, sampler, arrayIndex))
		return false;

	if (sampler == nullptr)
	{
		// A cleared handle makes the GPU-visible copy substitute the default sampler (see UpdateGPUDescriptors)
		SetSamplerDescriptor(slot, arrayIndex, D3D12_CPU_DESCRIPTOR_HANDLE{ 0 });
		return true;
	}

	auto* d3d12Sampler = static_cast<D3D12SamplerState*>(sampler.get());
	SetSamplerDescriptor(slot, arrayIndex, d3d12Sampler->GetDescriptorHandle());
	return true;
}

bool D3D12GpuParameters::SetAccelerationStructure(u32 slot, const TShared<GpuAccelerationStructure>& accelerationStructure, u32 arrayIndex)
{
	if(!GpuParameterSet::SetAccelerationStructure(slot, accelerationStructure, arrayIndex))
		return false;

	// A structure keeps its view for its whole life, so the descriptor never goes stale. An empty slot gets the null structure view.
	ResolvedDescriptor descriptor;
	if(accelerationStructure != nullptr)
		descriptor.Handle = static_cast<D3D12GpuAccelerationStructure&>(*accelerationStructure).GetD3D12Resource()->GetSRVHandle();

	if(DescriptorBinding* binding = FindDescriptorBinding(slot))
		StoreDescriptor(*binding, arrayIndex, descriptor);

	return true;
}

bool D3D12GpuParameters::PrepareForBind(const GpuPipelineParameterSetLayout& pipelineSetLayout, GpuResourceTracker& resourceTracker, bool& outRequiresBind)
{
	outRequiresBind = false;

	const TShared<GpuPipelineParameterSetLayout>& setLayout = GetLayout();
	if (setLayout == nullptr)
		return true;

	// Only the owner thread writes the set. Other threads, such as those recording a frame graph in parallel, bind it as it was flushed.
	const bool canWrite = IsOwnedByThisThread();
	bool isFlushRequired = false;

	for (u32 typeIndex = 0; typeIndex < (u32)GpuParameterType::Count; typeIndex++)
	{
		const GpuParameterType type = (GpuParameterType)typeIndex;
		const u32 bindingCount = pipelineSetLayout.GetBindingCount(type);

		for (u32 sequentialIndex = 0; sequentialIndex < bindingCount; sequentialIndex++)
		{
			const UniformInformation* pipelineUniformInformation = pipelineSetLayout.TryGetUniformInformation(type, sequentialIndex);
			if (pipelineUniformInformation == nullptr)
				continue;

			// The parameter set may have been created for a different compatible pipeline. Mirror descriptor binding by
			// walking the active layout and resolving this set's resource storage by slot.
			const UniformInformation* uniformInformation = setLayout->TryGetUniformInformation(pipelineUniformInformation->Slot);
			if (uniformInformation == nullptr || uniformInformation->Type != type)
				continue;

			const u32 slot = uniformInformation->Slot;
			const u32 arraySize = std::min(uniformInformation->ArraySize, pipelineUniformInformation->ArraySize);

			for (u32 arrayIndex = 0; arrayIndex < arraySize; arrayIndex++)
			{
				const u32 dataIndex = setLayout->GetSequentialResourceIndex(slot, arrayIndex);
				if (dataIndex == ~0u)
					continue;

				switch (type)
				{
				case GpuParameterType::UniformBuffer:
				{
					UniformBufferData& data = mUniformBufferData[dataIndex];
					auto* const buffer = static_cast<D3D12GpuBuffer*>(data.Buffer.get());

					const u32 changeStamp = buffer != nullptr ? buffer->GetChangeStamp() : 0;
					if (data.ResolvedChangeStamp != changeStamp)
					{
						DescriptorBinding* const binding = FindDescriptorBinding(slot);
						if (binding == nullptr)
						{
							// Uniform buffers bound as root CBVs have no descriptor, and read the address of the native buffer at bind, on
							// any thread
							if (canWrite)
								data.ResolvedChangeStamp = changeStamp;

							outRequiresBind = true;
						}
						else if (!canWrite)
							isFlushRequired = true;
						else
						{
							StoreDescriptor(*binding, arrayIndex, ResolveCBV(buffer, data.Offset));
							outRequiresBind = true;
						}
					}

					if (buffer != nullptr)
						resourceTracker.TrackBufferUsage(buffer->GetD3D12Buffer(), GpuAccessFlag::Read, data.Offset);

					break;
				}
				case GpuParameterType::SampledTexture:
				{
					const TextureData& data = mSampledTextureData[dataIndex];
					auto* const texture = static_cast<D3D12Texture*>(data.Texture.get());

					if (data.ResolvedChangeStamp != (texture != nullptr ? texture->GetChangeStamp() : 0))
					{
						if (!canWrite)
							isFlushRequired = true;
						else if (DescriptorBinding* const binding = FindDescriptorBinding(slot))
						{
							StoreDescriptor(*binding, arrayIndex, ResolveSRV(texture, data.Surface));
							outRequiresBind = true;
						}
					}

					D3D12Image* const image = texture != nullptr ? texture->GetD3D12Image() : nullptr;
					if (image != nullptr)
					{
						GpuTextureSubresourceRange subresourceRange = image->GetRange(data.Surface);
						// GetRange() reports resource aspects, while sampled depth-stencil views select only the depth plane.
						if(subresourceRange.AspectMask.IsSet(GpuTextureAspectFlag::Depth))
							subresourceRange.AspectMask = GpuTextureAspectFlag::Depth;

						if(!resourceTracker.TrackShaderImageUsage(image, subresourceRange, GpuAccessFlag::Read))
							return false;
					}
					break;
				}
				case GpuParameterType::StorageTexture:
				{
					const TextureData& data = mStorageTextureData[dataIndex];
					auto* const texture = static_cast<D3D12Texture*>(data.Texture.get());

					if (data.ResolvedChangeStamp != (texture != nullptr ? texture->GetChangeStamp() : 0))
					{
						if (!canWrite)
							isFlushRequired = true;
						else if (DescriptorBinding* const binding = FindDescriptorBinding(slot))
						{
							StoreDescriptor(*binding, arrayIndex, ResolveUAV(texture, data.Surface));
							outRequiresBind = true;
						}
					}

					D3D12Image* const image = texture != nullptr ? texture->GetD3D12Image() : nullptr;
					if (image != nullptr)
					{
						// Conservative read-write: UAV image bindings do not declare their access.
						const GpuTextureSubresourceRange subresourceRange = image->GetRange(data.Surface);

						if(!resourceTracker.TrackShaderImageUsage(image, subresourceRange, GpuAccessFlag::Read | GpuAccessFlag::Write))
							return false;
					}
					break;
				}
				case GpuParameterType::StorageBuffer:
				{
					const StorageBufferData& data = mStorageBufferData[dataIndex];
					auto* const buffer = static_cast<D3D12GpuBuffer*>(data.Buffer.get());

					if (data.ResolvedChangeStamp != (buffer != nullptr ? buffer->GetChangeStamp() : 0))
					{
						if (!canWrite)
							isFlushRequired = true;
						else if (DescriptorBinding* const binding = FindDescriptorBinding(slot))
						{
							StoreDescriptor(*binding, arrayIndex, ResolveStorageBuffer(buffer, *binding, data.View.Format, slot));
							outRequiresBind = true;
						}
					}

					if (buffer != nullptr)
					{
						GpuAccessFlags accessFlags = GpuAccessFlag::Read;
						if (GpuObjectParameterTypeInformation::IsReadWriteBuffer(uniformInformation->ObjectType))
							accessFlags |= GpuAccessFlag::Write;

						resourceTracker.TrackBufferUsage(buffer->GetD3D12Buffer(), accessFlags);
					}
					break;
				}
				case GpuParameterType::AccelerationStructure:
				{
					// Bottom level structures are kept alive by the top level structure. A structure keeps its view for its whole life.
					if(GpuAccelerationStructure* const accelerationStructure = mAccelerationStructures[dataIndex].get())
						resourceTracker.TrackResourceUsage(static_cast<D3D12GpuAccelerationStructure*>(accelerationStructure)->GetD3D12Resource(), GpuAccessFlag::Read);

					break;
				}
				case GpuParameterType::Sampler:
					// Sampler states carry no GPU resource to track.
					break;
				default:
					break;
				}
			}
		}
	}

#if B3D_BUILD_TYPE_DEVELOPMENT
	if (isFlushRequired)
	{
		B3D_LOG(Error, LogRenderBackend, "Parameter set {0} is bound on a thread that does not own it, but textures or buffers it binds changed since it was flushed. "
			"Flush it with GpuParameterSet::Flush() on the owner thread first.", GetSet());
	}
#else
	(void)isFlushRequired;
#endif

	return true;
}

bool D3D12GpuParameters::SetBindingDescriptor(UnorderedMap<u32, DescriptorBinding>& bindings, u32 slot, u32 arrayIndex, D3D12_CPU_DESCRIPTOR_HANDLE handle)
{
	const auto bindingIterator = bindings.find(slot);
	if(bindingIterator == bindings.end())
		return false;

	DescriptorBinding& binding = bindingIterator->second;
	if(arrayIndex >= binding.Descriptors.size())
		return false;

	binding.Descriptors[arrayIndex].CPUHandle = handle;
	return true;
}

D3D12GpuParameters::DescriptorBinding* D3D12GpuParameters::FindDescriptorBinding(u32 slot)
{
	const auto bindingIterator = mDescriptorBindings.find(slot);
	return bindingIterator != mDescriptorBindings.end() ? &bindingIterator->second : nullptr;
}

void D3D12GpuParameters::StoreDescriptor(DescriptorBinding& binding, u32 arrayIndex, const ResolvedDescriptor& descriptor)
{
	if(arrayIndex >= binding.Descriptors.size())
		return;

	// A cleared handle makes the GPU-visible copy substitute a null descriptor (see UpdateGPUDescriptors). Resources without a
	// native resource resolve to one, until their change stamp changes once they have one.
	binding.Descriptors[arrayIndex].CPUHandle = descriptor.Handle;
	mResourceTable.IsDirty = true;

	if(binding.FirstDataIndex == ~0u)
		return;

	const u32 dataIndex = binding.FirstDataIndex + arrayIndex;
	switch(binding.Type)
	{
	case GpuParameterType::UniformBuffer:
		mUniformBufferData[dataIndex].ResolvedChangeStamp = descriptor.ChangeStamp;
		break;
	case GpuParameterType::SampledTexture:
		mSampledTextureData[dataIndex].ResolvedChangeStamp = descriptor.ChangeStamp;
		break;
	case GpuParameterType::StorageTexture:
		mStorageTextureData[dataIndex].ResolvedChangeStamp = descriptor.ChangeStamp;
		break;
	case GpuParameterType::StorageBuffer:
		mStorageBufferData[dataIndex].ResolvedChangeStamp = descriptor.ChangeStamp;
		break;
	default:
		break;
	}
}

D3D12GpuParameters::ResolvedDescriptor D3D12GpuParameters::ResolveCBV(const D3D12GpuBuffer* buffer, u32 offset)
{
	ResolvedDescriptor output;
	if(buffer == nullptr)
		return output;

	output.ChangeStamp = buffer->GetChangeStamp();
	output.Handle = buffer->GetCBVHandle(offset);
	return output;
}

D3D12GpuParameters::ResolvedDescriptor D3D12GpuParameters::ResolveSRV(D3D12Texture* texture, const TextureSurface& surface)
{
	ResolvedDescriptor output;
	if(texture == nullptr)
		return output;

	// See ResolveCBV()
	output.ChangeStamp = texture->GetChangeStamp();
	output.Handle = texture->GetSRVHandle(surface);
	return output;
}

D3D12GpuParameters::ResolvedDescriptor D3D12GpuParameters::ResolveUAV(D3D12Texture* texture, const TextureSurface& surface)
{
	ResolvedDescriptor output;
	if(texture == nullptr)
		return output;

	// See ResolveCBV()
	output.ChangeStamp = texture->GetChangeStamp();
	output.Handle = texture->GetUAVHandle(surface);
	return output;
}

D3D12GpuParameters::ResolvedDescriptor D3D12GpuParameters::ResolveStorageBuffer(const D3D12GpuBuffer* buffer, const DescriptorBinding& binding, GpuBufferFormat format, u32 slot) const
{
	if(buffer == nullptr)
		return ResolvedDescriptor();

	ResolvedDescriptor output;
	output.ChangeStamp = buffer->GetChangeStamp();
	if(buffer->GetD3D12Buffer() == nullptr)
		return output;

	// Raw views have no element format
	const bool isReadWrite = binding.IsReadWrite;
	const GpuBufferViewType viewType = binding.BufferViewType;
	if(viewType == GpuBufferViewType::Raw)
		format = BF_UNKNOWN;

	output.Handle = isReadWrite ? buffer->GetUAVHandle(viewType, format) : buffer->GetSRVHandle(viewType, format);
	if (output.Handle.ptr == 0)
	{
		B3D_LOG(Warning, LogRenderBackend, "D3D12: Storage buffer bound to set {0} slot {1} has no {2} view; binding its {3} view instead.", GetSet(), slot, isReadWrite ? "UAV" : "SRV", isReadWrite ? "SRV" : "UAV");
		output.Handle = isReadWrite ? buffer->GetSRVHandle(viewType, format) : buffer->GetUAVHandle(viewType, format);

		if (output.Handle.ptr == 0)
			B3D_LOG(Error, LogRenderBackend, "D3D12: Storage buffer '{0}' (type {1}) bound to set {2} slot {3} has no shader views at all; the slot is left unbound and reads will return zero.", buffer->GetName(), (u32)buffer->GetInformation().Type, GetSet(), slot);
	}

	return output;
}

void D3D12GpuParameters::UpdateGPUDescriptors()
{
	// Dirty tables are updated in place only after all command buffers referencing their current range have completed.
	// Otherwise a new range preserves the descriptor snapshot seen by already recorded work.
	D3D12DescriptorManager& descriptorManager = mDevice.GetDescriptorManager();

	auto fnGetNullDescriptor = [&descriptorManager](const D3D12DescriptorBindingLayout& bindingLayout)
	{
		switch(bindingLayout.Type)
		{
		case GpuParameterType::UniformBuffer:
			return descriptorManager.GetNullCBVHandle();
		case GpuParameterType::SampledTexture:
			return descriptorManager.GetNullSRVHandle(bindingLayout.ObjectType);
		case GpuParameterType::StorageTexture:
			return descriptorManager.GetNullUAVHandle(bindingLayout.ObjectType);
		case GpuParameterType::StorageBuffer:
			return GpuObjectParameterTypeInformation::IsReadWriteBuffer(bindingLayout.ObjectType) ? descriptorManager.GetNullUAVHandle(bindingLayout.ObjectType) : descriptorManager.GetNullSRVHandle(bindingLayout.ObjectType);
		case GpuParameterType::Sampler:
			return descriptorManager.GetDefaultSamplerCPUHandle();
		case GpuParameterType::AccelerationStructure:
			return descriptorManager.GetNullSRVHandle(bindingLayout.ObjectType);
		default:
			return D3D12_CPU_DESCRIPTOR_HANDLE{ 0 };
		}
	};

	auto fnUpdateTable = [&descriptorManager, &fnGetNullDescriptor](DescriptorTable& table, const D3D12DescriptorTableLayout& tableLayout,
		const UnorderedMap<u32, DescriptorBinding>& bindings, D3D12DescriptorHeapType heapType)
	{
		if(!table.IsDirty)
			return;

		if(tableLayout.DescriptorCount == 0)
		{
			table.IsDirty = false;
			return;
		}

		const bool canReuseTable = table.Resource != nullptr && table.Resource->GetDescriptorCount() == tableLayout.DescriptorCount && !table.Resource->IsBound();
		D3D12DescriptorTable* descriptorTable = canReuseTable ? table.Resource : descriptorManager.AllocateGPUDescriptorTable(heapType, tableLayout.DescriptorCount);
		if(descriptorTable == nullptr)
			return;

		FrameAllocatorScope frameScope;
		FrameVector<D3D12_CPU_DESCRIPTOR_HANDLE> sourceHandles(tableLayout.DescriptorCount, D3D12_CPU_DESCRIPTOR_HANDLE{ 0 });

		for(const D3D12DescriptorBindingLayout& bindingLayout : tableLayout.Bindings)
		{
			const auto bindingIterator = bindings.find(bindingLayout.Slot);
			const DescriptorBinding* binding = bindingIterator != bindings.end() ? &bindingIterator->second : nullptr;
			const D3D12_CPU_DESCRIPTOR_HANDLE nullDescriptor = binding != nullptr ? binding->NullDescriptorHandle : fnGetNullDescriptor(bindingLayout);

			for(u32 arrayIndex = 0; arrayIndex < bindingLayout.DescriptorCount; arrayIndex++)
			{
				D3D12_CPU_DESCRIPTOR_HANDLE sourceHandle = nullDescriptor;
				if(binding != nullptr && arrayIndex < binding->Descriptors.size() && binding->Descriptors[arrayIndex].CPUHandle.ptr != 0)
					sourceHandle = binding->Descriptors[arrayIndex].CPUHandle;

				B3D_ASSERT(sourceHandle.ptr != 0);
				sourceHandles[bindingLayout.TableOffset + arrayIndex] = sourceHandle;
			}
		}

		for(const D3D12_CPU_DESCRIPTOR_HANDLE sourceHandle : sourceHandles)
			B3D_ASSERT(sourceHandle.ptr != 0);

		descriptorManager.WriteTable(*descriptorTable, TArrayView<const D3D12_CPU_DESCRIPTOR_HANDLE>(sourceHandles.data(), sourceHandles.size()));

		if(!canReuseTable && table.Resource != nullptr)
			table.Resource->Destroy();

		table.Resource = descriptorTable;
		table.IsDirty = false;
	};

	const D3D12DescriptorSetLayout& descriptorSetLayout = static_cast<const D3D12GpuPipelineParameterSetLayout&>(*mParameterSetLayout).GetDescriptorSetLayout();
	fnUpdateTable(mResourceTable, descriptorSetLayout.ResourceTable, mDescriptorBindings, D3D12DescriptorHeapType::CBV_SRV_UAV);
	fnUpdateTable(mSamplerTable, descriptorSetLayout.SamplerTable, mSamplerBindings, D3D12DescriptorHeapType::Sampler);
}

void D3D12GpuParameters::Flush(TArrayView<const GpuRenderPassAttachmentUsage> attachments)
{
	B3D_ASSERT(IsOwnedByThisThread() && "Parameter sets can only be flushed on the thread that owns their pool.");

	// Binds on other threads can't resolve descriptors, so every descriptor whose texture or buffer changed since it was resolved is
	// resolved again here. Slots without a resource resolve at stamp zero.
	for(auto& entry : mDescriptorBindings)
	{
		DescriptorBinding& binding = entry.second;
		if(binding.FirstDataIndex == ~0u)
			continue;

		for(u32 arrayIndex = 0; arrayIndex < (u32)binding.Descriptors.size(); arrayIndex++)
		{
			const u32 dataIndex = binding.FirstDataIndex + arrayIndex;
			switch(binding.Type)
			{
			case GpuParameterType::UniformBuffer:
			{
				const UniformBufferData& data = mUniformBufferData[dataIndex];
				const auto* buffer = static_cast<const D3D12GpuBuffer*>(data.Buffer.get());
				if(data.ResolvedChangeStamp != (buffer != nullptr ? buffer->GetChangeStamp() : 0))
					StoreDescriptor(binding, arrayIndex, ResolveCBV(buffer, data.Offset));

				break;
			}
			case GpuParameterType::SampledTexture:
			{
				const TextureData& data = mSampledTextureData[dataIndex];
				auto* texture = static_cast<D3D12Texture*>(data.Texture.get());
				if(data.ResolvedChangeStamp != (texture != nullptr ? texture->GetChangeStamp() : 0))
					StoreDescriptor(binding, arrayIndex, ResolveSRV(texture, data.Surface));

				break;
			}
			case GpuParameterType::StorageTexture:
			{
				const TextureData& data = mStorageTextureData[dataIndex];
				auto* texture = static_cast<D3D12Texture*>(data.Texture.get());
				if(data.ResolvedChangeStamp != (texture != nullptr ? texture->GetChangeStamp() : 0))
					StoreDescriptor(binding, arrayIndex, ResolveUAV(texture, data.Surface));

				break;
			}
			case GpuParameterType::StorageBuffer:
			{
				const StorageBufferData& data = mStorageBufferData[dataIndex];
				const auto* buffer = static_cast<const D3D12GpuBuffer*>(data.Buffer.get());
				if(data.ResolvedChangeStamp != (buffer != nullptr ? buffer->GetChangeStamp() : 0))
					StoreDescriptor(binding, arrayIndex, ResolveStorageBuffer(buffer, binding, data.View.Format, entry.first));

				break;
			}
			default:
				break;
			}
		}
	}

	// Uniform buffers bound as root CBVs have no descriptor to resolve
	for(const auto& entry : mRootConstantBuffers)
	{
		UniformBufferData& data = mUniformBufferData[entry.second.DataIndex];
		data.ResolvedChangeStamp = data.Buffer != nullptr ? data.Buffer->GetChangeStamp() : 0;
	}

	UpdateGPUDescriptors();
}

void D3D12GpuParameters::BindDescriptors(GpuResourceTracker& resourceTracker, const D3D12DescriptorHeap& resourceHeap, const D3D12DescriptorHeap& samplerHeap,
	ID3D12GraphicsCommandList* commandList, bool isGraphics, const D3D12DescriptorSetLayout& descriptorSetLayout, const UnorderedMap<u32, u32>* dynamicOffsets)
{
	// A set holds one table per type, packed as its own layout packs it. Flushing writes that packing, and threads that do not own the set
	// cannot write another one, so only pipelines that pack the set the same way can bind it.
	const auto fnIsSamePacking = [](const D3D12DescriptorTableLayout& lhs, const D3D12DescriptorTableLayout& rhs)
	{
		return lhs.DescriptorCount == rhs.DescriptorCount && std::equal(lhs.Bindings.begin(), lhs.Bindings.end(), rhs.Bindings.begin(), rhs.Bindings.end(),
			IsSameBinding);
	};

	const D3D12DescriptorSetLayout& ownDescriptorSetLayout = static_cast<const D3D12GpuPipelineParameterSetLayout&>(*mParameterSetLayout).GetDescriptorSetLayout();
	if(!B3D_ENSURE_LOG(fnIsSamePacking(ownDescriptorSetLayout.ResourceTable, descriptorSetLayout.ResourceTable) &&
		fnIsSamePacking(ownDescriptorSetLayout.SamplerTable, descriptorSetLayout.SamplerTable),
		"Parameter set {0} is bound with a pipeline that packs it differently than its own layout. A set can only be bound with pipelines whose "
		"layout of the set has the same bindings as the layout it was created with.", GetSet()))
	{
		return;
	}

	// Only the owner thread writes the set. Other threads, such as those recording a frame graph in parallel, bind it as it was flushed.
	// PrepareForBind() resolved the descriptors of changed textures and buffers already.
	if(IsOwnedByThisThread())
		UpdateGPUDescriptors();
#if B3D_BUILD_TYPE_DEVELOPMENT
	else if(mResourceTable.IsDirty || mSamplerTable.IsDirty)
	{
		B3D_LOG(Error, LogRenderBackend, "Parameter set {0} is bound on a thread that does not own it, but was not flushed for the bind. Flush it with "
			"GpuParameterSet::Flush() on the owner thread first.", GetSet());
	}
#endif

	for(const D3D12RootConstantBufferLayout& rootBufferLayout : descriptorSetLayout.RootConstantBuffers)
	{
		const auto rootBufferIterator = mRootConstantBuffers.find(rootBufferLayout.Slot);
		if(rootBufferIterator == mRootConstantBuffers.end())
			continue;

		const RootConstantBuffer& rootBuffer = rootBufferIterator->second;
		GpuBuffer* const buffer = mUniformBufferData[rootBuffer.DataIndex].Buffer.get();
		if(buffer == nullptr)
			continue;

		u32 offset = mUniformBufferData[rootBuffer.DataIndex].Offset;
		if(dynamicOffsets != nullptr && rootBuffer.DynamicOffsetIndex != ~0u)
		{
			if(const auto overrideIterator = dynamicOffsets->find(rootBuffer.DynamicOffsetIndex); overrideIterator != dynamicOffsets->end())
				offset = overrideIterator->second;
		}

		const D3D12_GPU_VIRTUAL_ADDRESS address = static_cast<D3D12GpuBuffer*>(buffer)->GetGPUVirtualAddress() + offset;
		if(isGraphics)
			commandList->SetGraphicsRootConstantBufferView(rootBufferLayout.RootParameterIndex, address);
		else
			commandList->SetComputeRootConstantBufferView(rootBufferLayout.RootParameterIndex, address);
	}

	auto fnBindTable = [commandList, isGraphics, &resourceTracker](const DescriptorTable& table, const D3D12DescriptorTableLayout& tableLayout, const D3D12DescriptorHeap& heap)
	{
		// If allocation failed, IsDirty remains set and the previous table must not be rebound with stale descriptors.
		if(table.Resource == nullptr || table.IsDirty)
			return;

		resourceTracker.TrackResourceUsage(table.Resource, GpuAccessFlag::Read);

		const D3D12_GPU_DESCRIPTOR_HANDLE gpuHandle = table.Resource->GetGPUHandle(heap);
		if(isGraphics)
			commandList->SetGraphicsRootDescriptorTable(tableLayout.RootParameterIndex, gpuHandle);
		else
			commandList->SetComputeRootDescriptorTable(tableLayout.RootParameterIndex, gpuHandle);
	};

	fnBindTable(mResourceTable, descriptorSetLayout.ResourceTable, resourceHeap);
	fnBindTable(mSamplerTable, descriptorSetLayout.SamplerTable, samplerHeap);
}
