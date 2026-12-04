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

	// The CPU descriptors start as the null descriptors of their bindings, and the first flush or bind writes them into the tables
	const D3D12DescriptorSetLayout& descriptorSetLayout = static_cast<const D3D12GpuPipelineParameterSetLayout&>(*setLayout).GetDescriptorSetLayout();
	for (const D3D12DescriptorTableLayout* tableLayout : { &descriptorSetLayout.ResourceTable, &descriptorSetLayout.SamplerTable })
	{
		DescriptorTable& table = tableLayout == &descriptorSetLayout.SamplerTable ? mSamplerTable : mResourceTable;
		table.Descriptors.resize(tableLayout->DescriptorCount);

		for (const D3D12DescriptorBindingLayout& bindingLayout : tableLayout->Bindings)
			std::fill_n(table.Descriptors.begin() + bindingLayout.TableOffset, bindingLayout.DescriptorCount, GetNullDescriptor(bindingLayout));

		table.IsDirty = true;
	}

	GpuParameterSet::Initialize();
}

bool D3D12GpuParameters::PrepareForBind(GpuResourceTracker& resourceTracker, bool& outRequiresBind)
{
	return UpdateDescriptors(IsOwnedByThisThread(), &resourceTracker, outRequiresBind);
}

void D3D12GpuParameters::Flush(TArrayView<const GpuRenderPassAttachmentUsage> attachments)
{
	B3D_ASSERT(IsOwnedByThisThread() && "Parameter sets can only be flushed on the thread that owns their pool.");

	bool requiresBind = false;
	UpdateDescriptors(true, nullptr, requiresBind);
}

bool D3D12GpuParameters::UpdateDescriptors(bool canWrite, GpuResourceTracker* resourceTracker, bool& outRequiresBind)
{
	outRequiresBind = false;

	const TShared<GpuPipelineParameterSetLayout>& setLayout = GetLayout();
	if (setLayout == nullptr)
		return true;

	// Each element is visited once, and the elements whose descriptors are dirty are resolved into the CPU descriptors of their table.
	// Set* calls mark the descriptors of the elements they change dirty. A texture or buffer whose change stamp differs from the one its
	// element was resolved at has a new native resource or new views, without a Set* call. That happens on discard writes, relocations and
	// resident mip level changes. Slots without a resource resolve at stamp zero. Samplers and acceleration structures keep their native
	// object for their whole life, so only Set* calls change them. Without canWrite nothing is resolved, and isFlushRequired records that
	// something should have been.
	bool isFlushRequired = false;

	// Uniform buffers with a dynamic offset are bound as root CBVs instead (see D3D12GpuPipelineParameterLayout::CreateRootSignature()). They
	// have no descriptor, and the bind reads the address of their native buffer, on any thread.
	const u32 uniformBufferBindingCount = setLayout->GetBindingCount(GpuParameterType::UniformBuffer);
	for (u32 sequentialBindingIndex = 0; sequentialBindingIndex < uniformBufferBindingCount; sequentialBindingIndex++)
	{
		const UniformInformation* uniformInformation = setLayout->TryGetUniformInformation(GpuParameterType::UniformBuffer, sequentialBindingIndex);
		if (uniformInformation == nullptr || uniformInformation->DynamicOffsetIndex == ~0u)
			continue;

		UniformBufferData& data = mUniformBufferData[uniformInformation->SequentialResourceIndex];
		auto* const buffer = static_cast<D3D12GpuBuffer*>(data.Buffer.get());

		const u32 changeStamp = buffer != nullptr ? buffer->GetChangeStamp() : 0;
		if (data.ResolvedChangeStamp != changeStamp)
		{
			if (canWrite)
				data.ResolvedChangeStamp = changeStamp;

			outRequiresBind = true;
		}

		if (resourceTracker != nullptr && buffer != nullptr)
			resourceTracker->TrackBufferUsage(buffer->GetD3D12Buffer(), GpuAccessFlag::Read, data.Offset);
	}

	// Elements without a resource, or whose resource has no native resource yet, read the null descriptor of their binding. The latter
	// resolve again once their change stamp changes.
	auto fnStoreDescriptor = [this](DescriptorTable& table, const D3D12DescriptorBindingLayout& bindingLayout, u32 arrayIndex, D3D12_CPU_DESCRIPTOR_HANDLE handle)
	{
		table.Descriptors[bindingLayout.TableOffset + arrayIndex] = handle.ptr != 0 ? handle : GetNullDescriptor(bindingLayout);
		table.IsDirty = true;
	};

	const D3D12DescriptorSetLayout& descriptorSetLayout = static_cast<const D3D12GpuPipelineParameterSetLayout&>(*setLayout).GetDescriptorSetLayout();
	for (const D3D12DescriptorTableLayout* tableLayout : { &descriptorSetLayout.ResourceTable, &descriptorSetLayout.SamplerTable })
	{
		DescriptorTable& table = tableLayout == &descriptorSetLayout.SamplerTable ? mSamplerTable : mResourceTable;
		for (const D3D12DescriptorBindingLayout& bindingLayout : tableLayout->Bindings)
		{
			const u32 firstDataIndex = setLayout->TryGetUniformInformation(bindingLayout.Slot)->SequentialResourceIndex;
			for (u32 arrayIndex = 0; arrayIndex < bindingLayout.DescriptorCount; arrayIndex++)
			{
				const u32 dataIndex = firstDataIndex + arrayIndex;
				switch (bindingLayout.Type)
				{
				case GpuParameterType::UniformBuffer:
				{
					UniformBufferData& data = mUniformBufferData[dataIndex];
					auto* const buffer = static_cast<D3D12GpuBuffer*>(data.Buffer.get());

					if (data.ResolvedChangeStamp != (buffer != nullptr ? buffer->GetChangeStamp() : 0))
					{
						if (!canWrite)
							isFlushRequired = true;
						else
						{
							const ResolvedDescriptor descriptor = ResolveCBV(buffer, data.Offset);
							fnStoreDescriptor(table, bindingLayout, arrayIndex, descriptor.Handle);
							data.ResolvedChangeStamp = descriptor.ChangeStamp;
						}
					}

					if (resourceTracker != nullptr && buffer != nullptr)
						resourceTracker->TrackBufferUsage(buffer->GetD3D12Buffer(), GpuAccessFlag::Read, data.Offset);

					break;
				}
				case GpuParameterType::SampledTexture:
				{
					TextureData& data = mSampledTextureData[dataIndex];
					auto* const texture = static_cast<D3D12Texture*>(data.Texture.get());

					if (data.ResolvedChangeStamp != (texture != nullptr ? texture->GetChangeStamp() : 0))
					{
						if (!canWrite)
							isFlushRequired = true;
						else
						{
							const ResolvedDescriptor descriptor = ResolveSRV(texture, data.Surface);
							fnStoreDescriptor(table, bindingLayout, arrayIndex, descriptor.Handle);
							data.ResolvedChangeStamp = descriptor.ChangeStamp;
						}
					}

					D3D12Image* const image = texture != nullptr ? texture->GetD3D12Image() : nullptr;
					if (resourceTracker != nullptr && image != nullptr)
					{
						GpuTextureSubresourceRange subresourceRange = image->GetRange(data.Surface);
						// GetRange() reports resource aspects, while sampled depth-stencil views select only the depth plane.
						if(subresourceRange.AspectMask.IsSet(GpuTextureAspectFlag::Depth))
							subresourceRange.AspectMask = GpuTextureAspectFlag::Depth;

						if(!resourceTracker->TrackShaderImageUsage(image, subresourceRange, GpuAccessFlag::Read))
							return false;
					}
					break;
				}
				case GpuParameterType::StorageTexture:
				{
					TextureData& data = mStorageTextureData[dataIndex];
					auto* const texture = static_cast<D3D12Texture*>(data.Texture.get());

					if (data.ResolvedChangeStamp != (texture != nullptr ? texture->GetChangeStamp() : 0))
					{
						if (!canWrite)
							isFlushRequired = true;
						else
						{
							const ResolvedDescriptor descriptor = ResolveUAV(texture, data.Surface);
							fnStoreDescriptor(table, bindingLayout, arrayIndex, descriptor.Handle);
							data.ResolvedChangeStamp = descriptor.ChangeStamp;
						}
					}

					D3D12Image* const image = texture != nullptr ? texture->GetD3D12Image() : nullptr;
					if (resourceTracker != nullptr && image != nullptr)
					{
						// Conservative read-write: UAV image bindings do not declare their access.
						const GpuTextureSubresourceRange subresourceRange = image->GetRange(data.Surface);

						if(!resourceTracker->TrackShaderImageUsage(image, subresourceRange, GpuAccessFlag::Read | GpuAccessFlag::Write))
							return false;
					}
					break;
				}
				case GpuParameterType::StorageBuffer:
				{
					StorageBufferData& data = mStorageBufferData[dataIndex];
					auto* const buffer = static_cast<D3D12GpuBuffer*>(data.Buffer.get());

					if (data.ResolvedChangeStamp != (buffer != nullptr ? buffer->GetChangeStamp() : 0))
					{
						if (!canWrite)
							isFlushRequired = true;
						else
						{
							const ResolvedDescriptor descriptor = ResolveStorageBuffer(buffer, bindingLayout.ObjectType, data.View.Format, bindingLayout.Slot);
							fnStoreDescriptor(table, bindingLayout, arrayIndex, descriptor.Handle);
							data.ResolvedChangeStamp = descriptor.ChangeStamp;
						}
					}

					if (resourceTracker != nullptr && buffer != nullptr)
					{
						GpuAccessFlags accessFlags = GpuAccessFlag::Read;
						if (GpuObjectParameterTypeInformation::IsReadWriteBuffer(bindingLayout.ObjectType))
							accessFlags |= GpuAccessFlag::Write;

						resourceTracker->TrackBufferUsage(buffer->GetD3D12Buffer(), accessFlags);
					}
					break;
				}
				case GpuParameterType::AccelerationStructure:
				{
					AccelerationStructureData& data = mAccelerationStructureData[dataIndex];
					if (data.IsDescriptorDirty)
					{
						if (!canWrite)
							isFlushRequired = true;
						else
						{
							fnStoreDescriptor(table, bindingLayout, arrayIndex, ResolveAccelerationStructure(data.AccelerationStructure.get()).Handle);
							data.IsDescriptorDirty = false;
						}
					}

					// Bottom level structures are kept alive by the top level structure
					GpuAccelerationStructure* const accelerationStructure = data.AccelerationStructure.get();
					if(resourceTracker != nullptr && accelerationStructure != nullptr)
						resourceTracker->TrackResourceUsage(static_cast<D3D12GpuAccelerationStructure*>(accelerationStructure)->GetD3D12Resource(), GpuAccessFlag::Read);

					break;
				}
				case GpuParameterType::Sampler:
				{
					// Sampler states carry no GPU resource to track
					SamplerStateData& data = mSamplerStateData[dataIndex];
					if (data.IsDescriptorDirty)
					{
						if (!canWrite)
							isFlushRequired = true;
						else
						{
							fnStoreDescriptor(table, bindingLayout, arrayIndex, ResolveSampler(data.Sampler.get()).Handle);
							data.IsDescriptorDirty = false;
						}
					}
					break;
				}
				default:
					break;
				}
			}
		}
	}

	if (!canWrite)
	{
#if B3D_BUILD_TYPE_DEVELOPMENT
		if (isFlushRequired || mResourceTable.IsDirty || mSamplerTable.IsDirty)
		{
			B3D_LOG(Error, LogRenderBackend, "Parameter set {0} is bound on a thread that does not own it, but was not flushed for the bind. Flush it with "
				"GpuParameterSet::Flush() on the owner thread first.", GetSet());
		}
#else
		(void)isFlushRequired;
#endif

		return true;
	}

	if (!mResourceTable.IsDirty && !mSamplerTable.IsDirty)
		return true;

	// The CPU descriptors reach the shader-visible tables last. Dirty tables are updated in place only after all command buffers referencing
	// their current range have completed. Otherwise a new range preserves the descriptor snapshot seen by already recorded work. Either way
	// the set must be bound again.
	outRequiresBind = true;

	D3D12DescriptorManager& descriptorManager = mDevice.GetDescriptorManager();
	auto fnWriteTable = [&descriptorManager](DescriptorTable& table, D3D12DescriptorHeapType heapType)
	{
		if(!table.IsDirty)
			return;

		if(table.Descriptors.empty())
		{
			table.IsDirty = false;
			return;
		}

		const u32 descriptorCount = (u32)table.Descriptors.size();
		const bool canReuseTable = table.Resource != nullptr && table.Resource->GetDescriptorCount() == descriptorCount && !table.Resource->IsBound();
		D3D12DescriptorTable* descriptorTable = canReuseTable ? table.Resource : descriptorManager.AllocateGPUDescriptorTable(heapType, descriptorCount);
		if(descriptorTable == nullptr)
			return;

		for(const D3D12_CPU_DESCRIPTOR_HANDLE descriptor : table.Descriptors)
			B3D_ASSERT(descriptor.ptr != 0);

		descriptorManager.WriteTable(*descriptorTable, TArrayView<const D3D12_CPU_DESCRIPTOR_HANDLE>(table.Descriptors.data(), table.Descriptors.size()));

		if(!canReuseTable && table.Resource != nullptr)
			table.Resource->Destroy();

		table.Resource = descriptorTable;
		table.IsDirty = false;
	};

	fnWriteTable(mResourceTable, D3D12DescriptorHeapType::CBV_SRV_UAV);
	fnWriteTable(mSamplerTable, D3D12DescriptorHeapType::Sampler);

	return true;
}

D3D12_CPU_DESCRIPTOR_HANDLE D3D12GpuParameters::GetNullDescriptor(const D3D12DescriptorBindingLayout& bindingLayout) const
{
	D3D12DescriptorManager& descriptorManager = mDevice.GetDescriptorManager();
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

D3D12GpuParameters::ResolvedDescriptor D3D12GpuParameters::ResolveSampler(SamplerState* sampler)
{
	ResolvedDescriptor output;
	if(sampler != nullptr)
		output.Handle = static_cast<D3D12SamplerState*>(sampler)->GetDescriptorHandle();

	return output;
}

D3D12GpuParameters::ResolvedDescriptor D3D12GpuParameters::ResolveAccelerationStructure(GpuAccelerationStructure* accelerationStructure)
{
	ResolvedDescriptor output;
	if(accelerationStructure != nullptr)
		output.Handle = static_cast<D3D12GpuAccelerationStructure*>(accelerationStructure)->GetD3D12Resource()->GetSRVHandle();

	return output;
}

D3D12GpuParameters::ResolvedDescriptor D3D12GpuParameters::ResolveStorageBuffer(const D3D12GpuBuffer* buffer, GpuParameterObjectType objectType, GpuBufferFormat format, u32 slot) const
{
	if(buffer == nullptr)
		return ResolvedDescriptor();

	ResolvedDescriptor output;
	output.ChangeStamp = buffer->GetChangeStamp();
	if(buffer->GetD3D12Buffer() == nullptr)
		return output;

	// Raw views have no element format
	const bool isReadWrite = GpuObjectParameterTypeInformation::IsReadWriteBuffer(objectType);
	const GpuBufferViewType viewType = GpuObjectParameterTypeInformation::IsByteAddressBuffer(objectType) ? GpuBufferViewType::Raw : GpuBufferViewType::Typed;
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

	for(const D3D12RootConstantBufferLayout& rootBufferLayout : descriptorSetLayout.RootConstantBuffers)
	{
		// Only uniform buffers with a dynamic offset are bound as root CBVs
		const UniformInformation* uniformInformation = mParameterSetLayout->TryGetUniformInformation(rootBufferLayout.Slot);
		if(uniformInformation == nullptr || uniformInformation->Type != GpuParameterType::UniformBuffer || uniformInformation->DynamicOffsetIndex == ~0u)
			continue;

		const UniformBufferData& data = mUniformBufferData[uniformInformation->SequentialResourceIndex];
		GpuBuffer* const buffer = data.Buffer.get();
		if(buffer == nullptr)
			continue;

		u32 offset = data.Offset;
		if(dynamicOffsets != nullptr)
		{
			if(const auto overrideIterator = dynamicOffsets->find(uniformInformation->DynamicOffsetIndex); overrideIterator != dynamicOffsets->end())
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
