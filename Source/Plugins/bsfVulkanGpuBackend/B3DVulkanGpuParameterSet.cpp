//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "B3DVulkanGpuParameterSet.h"
#include "B3DVulkanGpuParameterSetPool.h"
#include "B3DVulkanUtility.h"
#include "B3DVulkanGpuDevice.h"
#include "B3DVulkanTexture.h"
#include "B3DVulkanGpuBuffer.h"
#include "B3DVulkanDescriptorSet.h"
#include "B3DVulkanDescriptorLayout.h"
#include "B3DVulkanGpuPipelineParameterLayout.h"
#include "GpuBackend/B3DGpuResourceTracker.h"
#include "B3DVulkanSamplerState.h"
#include "Managers/B3DVulkanTextureManager.h"
#include "GpuBackend/B3DGpuProgramParameterDescription.h"
#include "GpuBackend/B3DGpuAccelerationStructure.h"
#include "B3DVulkanGpuAccelerationStructure.h"

using namespace b3d;
using namespace b3d::render;

static bool EnsureImageViewValidForShader(const VulkanImageView& view, const GpuParameterObjectType expectedType)
{
	bool isViewValid = false;
	GpuParameterObjectType actualType = GPOT_UNKNOWN;
	switch(view.Type)
	{
	case VK_IMAGE_VIEW_TYPE_1D:
		isViewValid = GpuObjectParameterTypeInformation::Is1DTexture(expectedType);
		actualType = GPOT_TEXTURE1D;
		break;
	case VK_IMAGE_VIEW_TYPE_2D:
		isViewValid = GpuObjectParameterTypeInformation::Is2DTexture(expectedType);
		actualType = GPOT_TEXTURE2D;
		break;
	case VK_IMAGE_VIEW_TYPE_3D:
		isViewValid = GpuObjectParameterTypeInformation::Is3DTexture(expectedType);
		actualType = GPOT_TEXTURE3D;
		break;
	case VK_IMAGE_VIEW_TYPE_CUBE:
		isViewValid = GpuObjectParameterTypeInformation::IsCubeTexture(expectedType);
		actualType = GPOT_TEXTURECUBE;
		break;
	case VK_IMAGE_VIEW_TYPE_1D_ARRAY:
		isViewValid = GpuObjectParameterTypeInformation::Is1DTextureArray(expectedType);
		actualType = GPOT_TEXTURE1DARRAY;
		break;
	case VK_IMAGE_VIEW_TYPE_2D_ARRAY:
		isViewValid = GpuObjectParameterTypeInformation::Is2DTextureArray(expectedType);
		actualType = GPOT_TEXTURE2DARRAY;
		break;
	case VK_IMAGE_VIEW_TYPE_CUBE_ARRAY:
		isViewValid = GpuObjectParameterTypeInformation::IsCubeTextureArray(expectedType);
		actualType = GPOT_TEXTURECUBEARRAY;
		break;
	default: break;
	}

	if(!isViewValid)
	{
		B3D_LOG(Error, LogRenderBackend, "Unable to bind texture. Image view is not of expected type. Expected {0} but got {1}.", (u32)expectedType, (u32)actualType);
	}

	return isViewValid;
}

VulkanGpuParameterSet::VulkanGpuParameterSet(VulkanGpuDevice& gpuDevice, const TShared<GpuPipelineParameterSetLayout>& parameterSetLayout,
	u32 set, VulkanGpuParameterSetPool& pool)
	: GpuParameterSet(parameterSetLayout, set), mGpuDevice(gpuDevice)
{
	mOwnerPool = &pool;
}

VulkanGpuParameterSet::~VulkanGpuParameterSet()
{
	Lock lock(mMutex);

	if (mSetInformation.DescriptorSet == nullptr)
		return;

	mSetInformation.DescriptorSet->Destroy();
}

void VulkanGpuParameterSet::Initialize()
{
	VulkanGpuPipelineParameterSetLayout& vulkanGpuPipelineParameterSetLayout = static_cast<VulkanGpuPipelineParameterSetLayout&>(*mParameterSetLayout);

	const u32 uniformBufferCount = vulkanGpuPipelineParameterSetLayout.GetResourceCount(GpuParameterType::UniformBuffer);
	const u32 sampledTextureCount = vulkanGpuPipelineParameterSetLayout.GetResourceCount(GpuParameterType::SampledTexture);
	const u32 storageTextureCount = vulkanGpuPipelineParameterSetLayout.GetResourceCount(GpuParameterType::StorageTexture);
	const u32 bufferCount = vulkanGpuPipelineParameterSetLayout.GetResourceCount(GpuParameterType::StorageBuffer);
	const u32 accelerationStructureCount = vulkanGpuPipelineParameterSetLayout.GetResourceCount(GpuParameterType::AccelerationStructure);
	const u32 accelerationStructureBindingCount = vulkanGpuPipelineParameterSetLayout.GetBindingCount(GpuParameterType::AccelerationStructure);
	const u32 resourceCount = vulkanGpuPipelineParameterSetLayout.GetResourceCount();
	const u32 bindingCount = vulkanGpuPipelineParameterSetLayout.GetBindingCount();

	// Note: I'm assuming a single WriteInfo per binding, but if arrays sizes larger than 1 are eventually supported
	// I'll need to adjust the code.
	mAllocator.Reserve<VkWriteDescriptorSet>(bindingCount)
		.Reserve<VkDescriptorImageInfo>(resourceCount)
		.Reserve<VkDescriptorBufferInfo>(resourceCount)
		.Reserve<VkBufferView>(resourceCount)
		.Reserve<VkImage>(sampledTextureCount)
		.Reserve<VkImage>(storageTextureCount)
		.Reserve<VkBuffer>(uniformBufferCount)
		.Reserve<VkBuffer>(bufferCount)
		.Reserve<VkAccelerationStructureKHR>(accelerationStructureCount)
		.Reserve<VkWriteDescriptorSetAccelerationStructureKHR>(accelerationStructureBindingCount)
		.Initialize();

	Lock lock(mMutex); // Set write operations need to be thread safe

	TShared<VulkanSamplerState> defaultSampler = std::static_pointer_cast<VulkanSamplerState>(mGpuDevice.FindOrCreateSamplerState(SamplerStateCreateInformation()));
	VulkanTextureManager& vkTexManager = static_cast<VulkanTextureManager&>(TextureManager::Instance());
	const VulkanBuiltinResources& builtinResources = (mGpuDevice.GetBuiltinResources());

	mSampledImages = mAllocator.Allocate<VkImage>(sampledTextureCount, true);
	mStorageImages = mAllocator.Allocate<VkImage>(storageTextureCount, true);
	mUniformBuffers = mAllocator.Allocate<VkBuffer>(uniformBufferCount, true);
	mBuffers = mAllocator.Allocate<VkBuffer>(bufferCount, true);
	mAccelerationStructures = mAllocator.Allocate<VkAccelerationStructureKHR>(accelerationStructureCount, true);

	VulkanSampler* vkDefaultSampler = defaultSampler->GetVulkanResource();

	mSetInformation.WriteSetInfos = mAllocator.Allocate<VkWriteDescriptorSet>(bindingCount);
	mSetInformation.ImageWriteInfos = mAllocator.Allocate<VkDescriptorImageInfo>(resourceCount);
	mSetInformation.BufferWriteInfos = mAllocator.Allocate<VkDescriptorBufferInfo>(resourceCount);
	mSetInformation.BufferViews = mAllocator.Allocate<VkBufferView>(resourceCount);
	mSetInformation.AccelerationStructureWriteInfos = mAllocator.Allocate<VkWriteDescriptorSetAccelerationStructureKHR>(accelerationStructureBindingCount);

	VulkanDescriptorLayout* layout = vulkanGpuPipelineParameterSetLayout.GetLayout();
	mSetInformation.ElementCount = bindingCount;

	VulkanGpuParameterSetPool* vulkanPool = static_cast<VulkanGpuParameterSetPool*>(mOwnerPool);
	mSetInformation.DescriptorSet = vulkanPool->AllocateDescriptorSet(layout->GetVulkanHandle());
	if (mSetInformation.DescriptorSet == nullptr)
	{
		B3D_LOG(Error, LogRenderBackend, "Failed to allocate descriptor set from pool.");
		return;
	}

	const TArrayView<const VkDescriptorSetLayoutBinding> perSetBindings = vulkanGpuPipelineParameterSetLayout.GetBindings();
	const TArrayView<const GpuParameterObjectType> types = vulkanGpuPipelineParameterSetLayout.GetTypes();
	const TArrayView<const GpuBufferFormat> elementTypes = vulkanGpuPipelineParameterSetLayout.GetElementTypes();
	u32 accelerationStructureBindingIndex = 0;
	for(u32 layoutBindingIndex = 0; layoutBindingIndex < bindingCount; layoutBindingIndex++)
	{
		// Note: Instead of using one structure per binding, it's possible to update multiple at once
		// by specifying larger descriptorCount, if they all share type and shader stages.
		VkWriteDescriptorSet& writeSetInfo = mSetInformation.WriteSetInfos[layoutBindingIndex];
		writeSetInfo.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writeSetInfo.pNext = nullptr;
		writeSetInfo.dstSet = VK_NULL_HANDLE;
		writeSetInfo.dstBinding = perSetBindings[layoutBindingIndex].binding;
		writeSetInfo.dstArrayElement = 0;
		writeSetInfo.descriptorCount = perSetBindings[layoutBindingIndex].descriptorCount;
		writeSetInfo.descriptorType = perSetBindings[layoutBindingIndex].descriptorType;

		const u32 slot = perSetBindings[layoutBindingIndex].binding;

		const bool isSampler = writeSetInfo.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER;
		if(writeSetInfo.descriptorType == VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR)
		{
			// Empty slots hold null descriptors, which devices that support acceleration structures are required to support
			const u32 sequentialResourceIndex = vulkanGpuPipelineParameterSetLayout.GetSequentialResourceIndex(slot, 0);

			VkWriteDescriptorSetAccelerationStructureKHR& accelerationStructureWriteInfo =
				mSetInformation.AccelerationStructureWriteInfos[accelerationStructureBindingIndex++];
			accelerationStructureWriteInfo.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
			accelerationStructureWriteInfo.pNext = nullptr;
			accelerationStructureWriteInfo.accelerationStructureCount = writeSetInfo.descriptorCount;
			accelerationStructureWriteInfo.pAccelerationStructures = &mAccelerationStructures[sequentialResourceIndex];

			writeSetInfo.pNext = &accelerationStructureWriteInfo;
			writeSetInfo.pImageInfo = nullptr;
			writeSetInfo.pBufferInfo = nullptr;
			writeSetInfo.pTexelBufferView = nullptr;
		}
		else if(isSampler)
		{
			const u32 usedResourceSequentialIndex = vulkanGpuPipelineParameterSetLayout.GetUsedResourceSequentialIndex(slot, 0);

			VkDescriptorImageInfo* imageInfos = &mSetInformation.ImageWriteInfos[usedResourceSequentialIndex];
			for(u32 arrayIndex = 0; arrayIndex < writeSetInfo.descriptorCount; arrayIndex++)
			{
				imageInfos[arrayIndex].sampler = vkDefaultSampler->GetVulkanHandle();
				imageInfos[arrayIndex].imageView = VK_NULL_HANDLE;
				imageInfos[arrayIndex].imageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			}

			writeSetInfo.pImageInfo = imageInfos;
			writeSetInfo.pBufferInfo = nullptr;
			writeSetInfo.pTexelBufferView = nullptr;
		}
		else
		{
			const bool isImage = writeSetInfo.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
				writeSetInfo.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
				writeSetInfo.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;

			if(isImage)
			{
				const VulkanImage *const imageResource = vkTexManager.GetDummyTexture(types[layoutBindingIndex])->GetVulkanResource();
				const VkFormat format = VulkanTextureManager::GetDummyViewFormat(elementTypes[layoutBindingIndex]);

				const bool isLoadStore = writeSetInfo.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
				const u32 usedResourceSequentialIndex = vulkanGpuPipelineParameterSetLayout.GetUsedResourceSequentialIndex(slot, 0);
				const u32 sequentialResourceIndex = vulkanGpuPipelineParameterSetLayout.GetSequentialResourceIndex(slot, 0);

				VkDescriptorImageInfo* imageInfos = &mSetInformation.ImageWriteInfos[usedResourceSequentialIndex];
				for(u32 arrayIndex = 0; arrayIndex < writeSetInfo.descriptorCount; arrayIndex++)
				{
					if(isLoadStore)
					{
						imageInfos[arrayIndex].sampler = VK_NULL_HANDLE;
						imageInfos[arrayIndex].imageView = imageResource->GetView(format, false).Handle;
						imageInfos[arrayIndex].imageLayout = VK_IMAGE_LAYOUT_GENERAL;

						mStorageImages[sequentialResourceIndex + arrayIndex] = imageResource->GetVulkanHandle();
					}
					else
					{
						const bool isCombinedImageSampler = writeSetInfo.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
						if(isCombinedImageSampler)
							imageInfos[arrayIndex].sampler = vkDefaultSampler->GetVulkanHandle();
						else
							imageInfos[arrayIndex].sampler = VK_NULL_HANDLE;

						imageInfos[arrayIndex].imageView = imageResource->GetView(format, false).Handle;
						imageInfos[arrayIndex].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

						mSampledImages[sequentialResourceIndex + arrayIndex] = imageResource->GetVulkanHandle();
					}
				}

				writeSetInfo.pImageInfo = imageInfos;
				writeSetInfo.pBufferInfo = nullptr;
				writeSetInfo.pTexelBufferView = nullptr;
			}
			else
			{
				const bool useView = writeSetInfo.descriptorType != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER &&
					writeSetInfo.descriptorType != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC &&
					writeSetInfo.descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;

				if(!useView)
				{
					const bool isUniformBuffer =
						writeSetInfo.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
						writeSetInfo.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;

					const u32 usedResourceSequentialIndex = vulkanGpuPipelineParameterSetLayout.GetUsedResourceSequentialIndex(slot, 0);
					const u32 sequentialResourceIndex = vulkanGpuPipelineParameterSetLayout.GetSequentialResourceIndex(slot, 0);

					VkDescriptorBufferInfo* bufferInfos = &mSetInformation.BufferWriteInfos[usedResourceSequentialIndex];
					for(u32 arrayIndex = 0; arrayIndex < writeSetInfo.descriptorCount; arrayIndex++)
					{
						bufferInfos[arrayIndex].offset = 0;
						bufferInfos[arrayIndex].range = VK_WHOLE_SIZE;

						if(isUniformBuffer)
						{
							VulkanGpuBuffer* const buffer = builtinResources.DummyUniformBuffer.get();
							bufferInfos[arrayIndex].buffer = buffer->GetVulkanResource()->GetVulkanHandle();

							mUniformBuffers[sequentialResourceIndex + arrayIndex] = bufferInfos[arrayIndex].buffer;
						}
						else
						{
							VulkanGpuBuffer* const buffer = builtinResources.DummyStructuredBuffer.get();
							bufferInfos[arrayIndex].buffer = buffer->GetVulkanResource()->GetVulkanHandle();

							mBuffers[sequentialResourceIndex + arrayIndex] = bufferInfos[arrayIndex].buffer;
						}
					}

					writeSetInfo.pBufferInfo = bufferInfos;
					writeSetInfo.pTexelBufferView = nullptr;
				}
				else
				{
					writeSetInfo.pBufferInfo = nullptr;

					const bool isLoadStore = writeSetInfo.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;

					VulkanBuffer* buffer;
					if(isLoadStore)
						buffer = builtinResources.DummyStorageBuffer->GetVulkanResource();
					else
						buffer = builtinResources.DummyReadBuffer->GetVulkanResource();

					const VkFormat format = VulkanUtility::GetBufferFormat(elementTypes[layoutBindingIndex]);
					const VkBufferView bufferView = buffer->GetOrCreateView(format);

					const u32 usedResourceSequentialIndex = vulkanGpuPipelineParameterSetLayout.GetUsedResourceSequentialIndex(slot, 0);
					const u32 sequentialResourceIndex = vulkanGpuPipelineParameterSetLayout.GetSequentialResourceIndex(slot, 0);

					VkBufferView* const bufferViews = &mSetInformation.BufferViews[usedResourceSequentialIndex];
					for(u32 arrayIndex = 0; arrayIndex < writeSetInfo.descriptorCount; arrayIndex++)
					{
						bufferViews[arrayIndex] = bufferView;

						mBuffers[sequentialResourceIndex + arrayIndex] = buffer->GetVulkanHandle();
					}

					writeSetInfo.pBufferInfo = nullptr;
					writeSetInfo.pTexelBufferView = bufferViews;
				}

				writeSetInfo.pImageInfo = nullptr;
			}
		}
	}

	// The first flush or bind writes the descriptors above, even if no Set* call or sync changes the set before it
	mSetDirty = true;

	GpuParameterSet::Initialize();
}

#if B3D_BUILD_TYPE_DEVELOPMENT
void VulkanGpuParameterSet::TrackDynamicUniformBufferOffsets(GpuResourceTracker& resourceTracker, TArrayView<const u32> offsets) const
{
	const GpuPipelineParameterSetLayout& layout = *mParameterSetLayout;
	for(u32 bindingIndex = 0; bindingIndex < layout.GetBindingCount(GpuParameterType::UniformBuffer); bindingIndex++)
	{
		const UniformInformation& binding = *layout.TryGetUniformInformation(GpuParameterType::UniformBuffer, bindingIndex);
		if(binding.DynamicOffsetIndex == ~0u)
			continue;

		const auto& buffer = mUniformBufferData[binding.SequentialResourceIndex].Buffer;
		if(buffer != nullptr)
			resourceTracker.TrackBufferSuballocation(static_cast<VulkanGpuBuffer*>(buffer.get())->GetVulkanResource(), offsets[binding.DynamicOffsetIndex]);
	}
}
#endif

void VulkanGpuParameterSet::Flush(TArrayView<const GpuRenderPassAttachmentUsage> attachments)
{
	B3D_ASSERT(IsOwnedByThisThread() && "Parameter sets can only be flushed on the thread that owns their pool.");

	Lock lock(mMutex);
	UpdateDescriptors(attachments, true, nullptr, nullptr);
}

bool VulkanGpuParameterSet::UpdateDescriptors(TArrayView<const GpuRenderPassAttachmentUsage> attachments, bool canWrite, GpuResourceTracker* resourceTracker, TInlineArray<u32, 4>* outDynamicOffsets)
{
	VulkanGpuPipelineParameterSetLayout& setLayout = static_cast<VulkanGpuPipelineParameterSetLayout&>(*mParameterSetLayout);

	const u32 uniformBufferBindingCount = setLayout.GetBindingCount(GpuParameterType::UniformBuffer);
	const u32 sampledTextureBindingCount = setLayout.GetBindingCount(GpuParameterType::SampledTexture);
	const u32 storageTextureBindingCount = setLayout.GetBindingCount(GpuParameterType::StorageTexture);
	const u32 storageBufferBindingCount = setLayout.GetBindingCount(GpuParameterType::StorageBuffer);
	const u32 samplerBindingCount = setLayout.GetBindingCount(GpuParameterType::Sampler);
	const u32 accelerationStructureBindingCount = setLayout.GetBindingCount(GpuParameterType::AccelerationStructure);

	u32 firstDynamicOffsetIndex = 0;
	if(outDynamicOffsets != nullptr)
	{
		firstDynamicOffsetIndex = (u32)outDynamicOffsets->Size();
		outDynamicOffsets->Resize(firstDynamicOffsetIndex + setLayout.GetDynamicOffsetCount(), 0);
	}

	FrameAllocatorScope frameScope;

	const VulkanBuiltinResources& builtinResources = mGpuDevice.GetBuiltinResources();
	const TArrayView<const GpuParameterObjectType> types = setLayout.GetTypes();
	const TArrayView<const GpuBufferFormat> elementTypes = setLayout.GetElementTypes();

	// Each loop visits every element of one type once, and resolves the elements whose descriptors are dirty. Set* calls mark the
	// descriptors of the elements they change dirty. A texture or buffer whose change stamp differs from the one its element was resolved
	// at has a new native resource or new views, without a Set* call. That happens on discard writes, relocations and resident mip level
	// changes. Slots without a resource reference dummy resources, at stamp zero. Without canWrite nothing is resolved, and isFlushRequired
	// records that something should have been.
	bool isFlushRequired = false;

	for(u32 sequentialBindingIndex = 0; sequentialBindingIndex < uniformBufferBindingCount; sequentialBindingIndex++)
	{
		const u32 arraySize = setLayout.GetArraySize(GpuParameterType::UniformBuffer, sequentialBindingIndex);
		const u32 slot = setLayout.GetSlot(GpuParameterType::UniformBuffer, sequentialBindingIndex);
		const u32 dynamicOffsetIndex = setLayout.GetDynamicOffsetIndex(slot);

		for(u32 arrayIndex = 0; arrayIndex < arraySize; arrayIndex++)
		{
			const u32 sequentialResourceIndex = setLayout.GetSequentialResourceIndex(slot, arrayIndex);
			UniformBufferData& data = mUniformBufferData[sequentialResourceIndex];
			auto* const buffer = static_cast<VulkanGpuBuffer*>(data.Buffer.get());

			const u32 changeStamp = buffer != nullptr ? buffer->GetChangeStamp() : 0;

			VulkanBuffer* resource = buffer != nullptr ? buffer->GetVulkanResource() : nullptr;
			const u32 bufferOffset = resource != nullptr ? data.Offset : 0;
			if(resource == nullptr)
				resource = builtinResources.DummyUniformBuffer->GetVulkanResource();

			if(resource == nullptr)
				continue;

			B3D_ASSERT(mUniformBuffers[sequentialResourceIndex] != VK_NULL_HANDLE);

			VkDescriptorBufferInfo& bufferInfo = mSetInformation.BufferWriteInfos[setLayout.GetUsedResourceSequentialIndex(slot, arrayIndex)];
			if(data.ResolvedChangeStamp != changeStamp)
			{
				if(canWrite)
				{
					const VkBuffer vkBuffer = resource->GetVulkanHandle();
					mUniformBuffers[sequentialResourceIndex] = vkBuffer;
					bufferInfo.buffer = vkBuffer;
					bufferInfo.range = buffer != nullptr ? (VkDeviceSize)buffer->GetSuballocationSize() : VK_WHOLE_SIZE;
					data.ResolvedChangeStamp = changeStamp;

					mSetDirty = true;
				}
				else
					isFlushRequired = true;
			}

			// Dynamic-offset buffers keep the offset out of the descriptor so it can change without a set rewrite
			if(dynamicOffsetIndex == ~0u && bufferInfo.offset != bufferOffset)
			{
				if(canWrite)
				{
					bufferInfo.offset = bufferOffset;
					mSetDirty = true;
				}
				else
					isFlushRequired = true;
			}

			if(resourceTracker != nullptr)
			{
				resourceTracker->TrackBufferUsage(resource, GpuAccessFlag::Read, bufferOffset);

				if(dynamicOffsetIndex != ~0u && outDynamicOffsets != nullptr)
					(*outDynamicOffsets)[firstDynamicOffsetIndex + dynamicOffsetIndex] = bufferOffset;
			}
		}
	}

	for(u32 sequentialBindingIndex = 0; sequentialBindingIndex < storageBufferBindingCount; sequentialBindingIndex++)
	{
		const u32 arraySize = setLayout.GetArraySize(GpuParameterType::StorageBuffer, sequentialBindingIndex);
		const u32 slot = setLayout.GetSlot(GpuParameterType::StorageBuffer, sequentialBindingIndex);

		const u32 usedBindingSequentialIndex = setLayout.GetUsedBindingSequentialIndex(slot);
		const GpuParameterObjectType type = types[usedBindingSequentialIndex];
		const bool isReadWrite = GpuObjectParameterTypeInformation::IsReadWriteBuffer(type);
		for(u32 arrayIndex = 0; arrayIndex < arraySize; ++arrayIndex)
		{
			const u32 sequentialResourceIndex = setLayout.GetSequentialResourceIndex(slot, arrayIndex);
			StorageBufferData& data = mStorageBufferData[sequentialResourceIndex];
			auto* const buffer = static_cast<VulkanGpuBuffer*>(data.Buffer.get());

			const u32 changeStamp = buffer != nullptr ? buffer->GetChangeStamp() : 0;

			VulkanBuffer* resource = buffer != nullptr ? buffer->GetVulkanResource() : nullptr;
			const u32 bufferOffset = resource != nullptr ? data.View.Offset : 0;
			if(resource == nullptr)
			{
				switch(type)
				{
				case GPOT_TYPED_BUFFER:
					resource = builtinResources.DummyReadBuffer->GetVulkanResource();
					break;
				case GPOT_RWTYPED_BUFFER:
					resource = builtinResources.DummyStorageBuffer->GetVulkanResource();
					break;
				case GPOT_STRUCTURED_BUFFER:
				case GPOT_RWSTRUCTURED_BUFFER:
				case GPOT_BYTE_ADDRESS_BUFFER:
				case GPOT_RWBYTE_ADDRESS_BUFFER:
					resource = builtinResources.DummyStructuredBuffer->GetVulkanResource();
					break;
				default:
					break;
				}

				if(resource == nullptr)
					continue;
			}

			B3D_ASSERT(mBuffers[sequentialResourceIndex] != VK_NULL_HANDLE);

			if(data.ResolvedChangeStamp != changeStamp)
			{
				if(canWrite)
				{
					const u32 usedResourceSequentialIndex = setLayout.GetUsedResourceSequentialIndex(slot, arrayIndex);
					const VkBuffer vkBuffer = resource->GetVulkanHandle();
					mBuffers[sequentialResourceIndex] = vkBuffer;

					VkBufferView view = VK_NULL_HANDLE;
					if(GpuObjectParameterTypeInformation::IsTypedBuffer(type))
					{
						if(buffer != nullptr)
							view = buffer->GetOrCreateView(data.View.Format);
						else
							view = resource->GetOrCreateView(VulkanUtility::GetBufferFormat(elementTypes[usedBindingSequentialIndex]));
					}

					if(view != VK_NULL_HANDLE)
					{
						mSetInformation.BufferViews[usedResourceSequentialIndex] = view;
						mSetInformation.WriteSetInfos[usedBindingSequentialIndex].pTexelBufferView = &mSetInformation.BufferViews[usedResourceSequentialIndex];
					}
					else // Structured storage buffer
					{
						// The view's own range, as SetStorageBuffer() writes it
						VkDeviceSize bufferRange = VK_WHOLE_SIZE;
						if(buffer != nullptr)
							bufferRange = data.View.Range == 0 ? buffer->GetSuballocationSize() : data.View.Range;

						VkDescriptorBufferInfo& bufferInfo = mSetInformation.BufferWriteInfos[usedResourceSequentialIndex];
						bufferInfo.buffer = vkBuffer;
						bufferInfo.offset = bufferOffset;
						bufferInfo.range = bufferRange;
						mSetInformation.WriteSetInfos[usedBindingSequentialIndex].pTexelBufferView = nullptr;
					}

					data.ResolvedChangeStamp = changeStamp;
					mSetDirty = true;
				}
				else
					isFlushRequired = true;
			}

			if(resourceTracker != nullptr)
				resourceTracker->TrackBufferUsage(resource, isReadWrite ? GpuAccessFlag::Read | GpuAccessFlag::Write : GpuAccessFlags(GpuAccessFlag::Read), bufferOffset);
		}
	}

	// Samplers and acceleration structures keep their native object for their whole life, so only Set* calls and syncs change their
	// descriptors. Slots without a sampler use the default sampler.
	for(u32 sequentialBindingIndex = 0; sequentialBindingIndex < samplerBindingCount; sequentialBindingIndex++)
	{
		const u32 arraySize = setLayout.GetArraySize(GpuParameterType::Sampler, sequentialBindingIndex);
		const u32 slot = setLayout.GetSlot(GpuParameterType::Sampler, sequentialBindingIndex);

		for(u32 arrayIndex = 0; arrayIndex < arraySize; arrayIndex++)
		{
			SamplerStateData& data = mSamplerStateData[setLayout.GetSequentialResourceIndex(slot, arrayIndex)];
			VulkanSampler* const resource = data.Sampler != nullptr ? static_cast<VulkanSamplerState&>(*data.Sampler).GetVulkanResource() : nullptr;

			if(data.IsDescriptorDirty)
			{
				if(canWrite)
				{
					VkSampler vkSampler;
					if(resource != nullptr)
						vkSampler = resource->GetVulkanHandle();
					else
						vkSampler = static_cast<VulkanSamplerState&>(*mGpuDevice.FindOrCreateSamplerState(SamplerStateCreateInformation())).GetVulkanResource()->GetVulkanHandle();

					mSetInformation.ImageWriteInfos[setLayout.GetUsedResourceSequentialIndex(slot, arrayIndex)].sampler = vkSampler;
					data.IsDescriptorDirty = false;
					mSetDirty = true;
				}
				else
					isFlushRequired = true;
			}

			// The device keeps the default sampler alive
			if(resourceTracker != nullptr && resource != nullptr)
				resourceTracker->TrackResourceUsage(resource, GpuAccessFlag::Read);
		}
	}

	for(u32 sequentialBindingIndex = 0; sequentialBindingIndex < accelerationStructureBindingCount; sequentialBindingIndex++)
	{
		const u32 arraySize = setLayout.GetArraySize(GpuParameterType::AccelerationStructure, sequentialBindingIndex);
		const u32 slot = setLayout.GetSlot(GpuParameterType::AccelerationStructure, sequentialBindingIndex);

		for(u32 arrayIndex = 0; arrayIndex < arraySize; arrayIndex++)
		{
			const u32 sequentialResourceIndex = setLayout.GetSequentialResourceIndex(slot, arrayIndex);
			AccelerationStructureData& data = mAccelerationStructureData[sequentialResourceIndex];
			VulkanAccelerationStructure* const resource = data.AccelerationStructure != nullptr ?
				static_cast<VulkanGpuAccelerationStructure&>(*data.AccelerationStructure).GetVulkanResource() : nullptr;

			if(data.IsDescriptorDirty)
			{
				if(canWrite)
				{
					// The descriptor write reads the handles from mAccelerationStructures directly. Empty slots hold null descriptors.
					mAccelerationStructures[sequentialResourceIndex] = resource != nullptr ? resource->GetVulkanHandle() : VK_NULL_HANDLE;
					data.IsDescriptorDirty = false;
					mSetDirty = true;
				}
				else
					isFlushRequired = true;
			}

			// Bottom levels a top level references are kept alive by the top level itself (see GpuAccelerationStructure)
			if(resourceTracker != nullptr && resource != nullptr)
				resourceTracker->TrackResourceUsage(resource, GpuAccessFlag::Read);
		}
	}

	for(u32 sequentialBindingIndex = 0; sequentialBindingIndex < storageTextureBindingCount; sequentialBindingIndex++)
	{
		const u32 arraySize = setLayout.GetArraySize(GpuParameterType::StorageTexture, sequentialBindingIndex);
		const u32 slot = setLayout.GetSlot(GpuParameterType::StorageTexture, sequentialBindingIndex);

		const u32 usedBindingSequentialIndex = setLayout.GetUsedBindingSequentialIndex(slot);
		const GpuParameterObjectType objectType = types[usedBindingSequentialIndex];
		for(u32 arrayIndex = 0; arrayIndex < arraySize; arrayIndex++)
		{
			const u32 sequentialResourceIndex = setLayout.GetSequentialResourceIndex(slot, arrayIndex);
			TextureData& data = mStorageTextureData[sequentialResourceIndex];
			auto* const texture = static_cast<VulkanTexture*>(data.Texture.get());

			const u32 changeStamp = texture != nullptr ? texture->GetChangeStamp() : 0;
			VulkanImage* const textureImage = texture != nullptr ? texture->GetVulkanResource() : nullptr;

			if(data.ResolvedChangeStamp != changeStamp)
			{
				if(canWrite)
				{
					// A view that doesn't fit the shader is replaced by the view of a dummy texture
					VulkanImage* viewImage = textureImage;
					VulkanImageView imageView;
					if(viewImage != nullptr)
					{
						imageView = viewImage->GetView(texture->GetProperties().ResolveSurface(data.Surface, true), false);

						if(!EnsureImageViewValidForShader(imageView, objectType))
							viewImage = nullptr;
					}

					if(viewImage == nullptr)
					{
						viewImage = static_cast<VulkanTextureManager&>(TextureManager::Instance()).GetDummyTexture(objectType)->GetVulkanResource();
						if(viewImage != nullptr)
							imageView = viewImage->GetView(VulkanTextureManager::GetDummyViewFormat(elementTypes[usedBindingSequentialIndex]), false);
					}

					if(viewImage != nullptr)
					{
						mStorageImages[sequentialResourceIndex] = viewImage->GetVulkanHandle();
						mSetInformation.ImageWriteInfos[setLayout.GetUsedResourceSequentialIndex(slot, arrayIndex)].imageView = imageView.Handle;

						mSetDirty = true;
					}

					data.ResolvedChangeStamp = changeStamp;
				}
				else
					isFlushRequired = true;
			}

			if(resourceTracker == nullptr)
				continue;

			// Images are tracked over the subresources their views select. Slots without a texture read a dummy texture.
			VulkanImage* trackedImage = textureImage;
			if(trackedImage == nullptr)
			{
				trackedImage = static_cast<VulkanTextureManager&>(TextureManager::Instance()).GetDummyTexture(objectType)->GetVulkanResource();
				if(trackedImage == nullptr)
					continue;
			}

			if(!resourceTracker->TrackShaderImageUsage(trackedImage, trackedImage->GetRange(data.Surface), GpuAccessFlag::Read | GpuAccessFlag::Write))
				return false;
		}
	}

	for(u32 sequentialBindingIndex = 0; sequentialBindingIndex < sampledTextureBindingCount; sequentialBindingIndex++)
	{
		const u32 arraySize = setLayout.GetArraySize(GpuParameterType::SampledTexture, sequentialBindingIndex);
		const u32 slot = setLayout.GetSlot(GpuParameterType::SampledTexture, sequentialBindingIndex);

		const u32 usedBindingSequentialIndex = setLayout.GetUsedBindingSequentialIndex(slot);
		const GpuParameterObjectType objectType = types[usedBindingSequentialIndex];
		for(u32 arrayIndex = 0; arrayIndex < arraySize; arrayIndex++)
		{
			const u32 sequentialResourceIndex = setLayout.GetSequentialResourceIndex(slot, arrayIndex);
			TextureData& data = mSampledTextureData[sequentialResourceIndex];
			auto* const texture = static_cast<VulkanTexture*>(data.Texture.get());

			const u32 changeStamp = texture != nullptr ? texture->GetChangeStamp() : 0;
			VulkanImage* const textureImage = texture != nullptr ? texture->GetVulkanResource() : nullptr;

			VkDescriptorImageInfo& imageInfo = mSetInformation.ImageWriteInfos[setLayout.GetUsedResourceSequentialIndex(slot, arrayIndex)];
			if(data.ResolvedChangeStamp != changeStamp)
			{
				if(canWrite)
				{
					// A view that doesn't fit the shader is replaced by the view of a dummy texture
					VulkanImage* viewImage = textureImage;
					VulkanImageView imageView;
					if(viewImage != nullptr)
					{
						imageView = texture->GetSampledView(data.Surface);

						if(!EnsureImageViewValidForShader(imageView, objectType))
							viewImage = nullptr;
					}

					if(viewImage == nullptr)
					{
						viewImage = static_cast<VulkanTextureManager&>(TextureManager::Instance()).GetDummyTexture(objectType)->GetVulkanResource();
						if(viewImage != nullptr)
							imageView = viewImage->GetView(VulkanTextureManager::GetDummyViewFormat(elementTypes[usedBindingSequentialIndex]), false);
					}

					if(viewImage != nullptr)
					{
						mSampledImages[sequentialResourceIndex] = viewImage->GetVulkanHandle();
						imageInfo.imageView = imageView.Handle;

						mSetDirty = true;
					}

					data.ResolvedChangeStamp = changeStamp;
				}
				else
					isFlushRequired = true;
			}

			// Images are tracked over the subresources their views select. Slots without a texture read a dummy texture.
			VulkanImage* trackedImage = textureImage;
			if(trackedImage == nullptr)
			{
				trackedImage = static_cast<VulkanTextureManager&>(TextureManager::Instance()).GetDummyTexture(objectType)->GetVulkanResource();
				if(trackedImage == nullptr)
					continue;
			}

			B3D_ASSERT(mSampledImages[sequentialResourceIndex] != VK_NULL_HANDLE);

			GpuTextureSubresourceRange range = trackedImage->GetRange(data.Surface);
			// GetRange() reports resource aspects, while sampled depth-stencil views select only the depth plane.
			if(range.AspectMask.IsSet(GpuTextureAspectFlag::Depth))
				range.AspectMask = GpuTextureAspectFlag::Depth;

			// The change stamp doesn't cover the layout: an image that is an attachment of the render pass is read in the layout of the
			// attachment, so the layout is resolved on every bind. A descriptor that references a dummy texture reads it as shader read only.
			GpuImageLayout layout = GpuImageLayout::ShaderReadOnly;
			if(textureImage != nullptr && mSampledImages[sequentialResourceIndex] == textureImage->GetVulkanHandle())
			{
				const GpuImageLayout restingLayout = texture->UsesGeneralLayout() ? GpuImageLayout::General : GpuImageLayout::ShaderReadOnly;
				layout = GpuBackendUtility::ResolveShaderImageLayout(attachments, textureImage, range, restingLayout);
			}

			const VkImageLayout vkImageLayout = VulkanUtility::ToVkImageLayout(layout);
			if(imageInfo.imageLayout != vkImageLayout)
			{
				if(canWrite)
				{
					imageInfo.imageLayout = vkImageLayout;
					mSetDirty = true;
				}
				else
					isFlushRequired = true;
			}

			if(resourceTracker != nullptr && !resourceTracker->TrackShaderImageUsage(trackedImage, range, GpuAccessFlag::Read))
				return false;
		}
	}

	if(!canWrite)
	{
#if B3D_BUILD_TYPE_DEVELOPMENT
		if(isFlushRequired || mSetDirty)
		{
			B3D_LOG(Error, LogRenderBackend, "Parameter set {0} is bound on a thread that does not own it, but was not flushed for the bind. Flush it with "
				"GpuParameterSet::Flush() on the owner thread first, for the render pass it is bound in.", GetSet());
		}
#else
		(void)isFlushRequired;
#endif

		return true;
	}

	if(!mSetDirty)
		return true;

	// If current set is bound, allocate new from pool
	if(mSetInformation.DescriptorSet->IsBound())
	{
		VulkanGpuParameterSetPool* vulkanPool = static_cast<VulkanGpuParameterSetPool*>(mOwnerPool);
		VulkanDescriptorLayout* layout = setLayout.GetLayout();

		VulkanDescriptorSet* oldSet = mSetInformation.DescriptorSet;
		VulkanDescriptorSet* newSet = vulkanPool->AllocateDescriptorSet(layout->GetVulkanHandle());

		if (newSet != nullptr)
		{
			mSetInformation.DescriptorSet = newSet;

			if (oldSet != nullptr)
				oldSet->Destroy();
		}
		else
		{
			B3D_LOG(Warning, LogRenderBackend, "Pool exhausted during descriptor set reallocation. Reusing bound set.");
		}
	}

	// Note: Currently I write to the entire set at once, but it might be beneficial to remember only the exact
	// entries that were updated, and only write to them individually.
	mSetInformation.DescriptorSet->Write(mSetInformation.WriteSetInfos);

	mSetDirty = false;
	return true;
}

bool VulkanGpuParameterSet::PrepareForBind(GpuResourceTracker& resourceTracker, TInlineArray<u32, 4>& outDynamicOffsets, VkDescriptorSet& outSet)
{
	Lock lock(mMutex);

	// Only the owner thread writes the set. Other threads, such as those recording a frame graph in parallel, bind it as it was flushed.
	if(!UpdateDescriptors(resourceTracker.GetRenderPassAttachments(), IsOwnedByThisThread(), &resourceTracker, &outDynamicOffsets))
		return false;

	VulkanDescriptorSet* const set = mSetInformation.DescriptorSet;

	resourceTracker.TrackResourceUsage(set, GpuAccessFlag::Read);
	outSet = set->GetVulkanHandle();

	return true;
}
