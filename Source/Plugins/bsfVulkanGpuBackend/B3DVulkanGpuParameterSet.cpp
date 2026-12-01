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

/** Returns the native handle of @p accelerationStructure, or a null handle if it is null. */
static VkAccelerationStructureKHR GetAccelerationStructureHandle(const TShared<GpuAccelerationStructure>& accelerationStructure)
{
	if(accelerationStructure == nullptr)
		return VK_NULL_HANDLE;

	return static_cast<VulkanGpuAccelerationStructure&>(*accelerationStructure).GetVulkanResource()->GetVulkanHandle();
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
	const u32 samplerCount = vulkanGpuPipelineParameterSetLayout.GetResourceCount(GpuParameterType::Sampler);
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
		.Reserve<VkSampler>(samplerCount)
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
	mSamplers = mAllocator.Allocate<VkSampler>(samplerCount, true);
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
							VulkanGpuBuffer* const buffer = builtinResources.DummyUniformBuffer.get();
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

	GpuParameterSet::Initialize();
}

bool VulkanGpuParameterSet::SetUniformBuffer(u32 slot,const TShared<GpuBuffer>& uniformBuffer, u32 arrayIndex, u32 offset)
{
	if (!GpuParameterSet::SetUniformBuffer(slot, uniformBuffer, arrayIndex, offset))
		return false;

	VulkanGpuPipelineParameterSetLayout& pipelineParameterInformationSet = static_cast<VulkanGpuPipelineParameterSetLayout&>(*mParameterSetLayout);
	const u32 usedResourceSequentialIndex = pipelineParameterInformationSet.GetUsedResourceSequentialIndex(slot, arrayIndex);
	if(usedResourceSequentialIndex == ~0u)
	{
		B3D_LOG(Error, LogRenderBackend, "Provided set/slot combination is not used by the GPU program: {0},{1}.", mSet, slot);
		return false;
	}

	const u32 sequentialResourceIndex = pipelineParameterInformationSet.GetSequentialResourceIndex(slot, arrayIndex);

	Lock lock(mMutex);

	auto* vulkanUniformBuffer = static_cast<VulkanGpuBuffer*>(uniformBuffer.get());

	VulkanBuffer* vulkanBuffer;
	VkDeviceSize bufferSize;
	if(vulkanUniformBuffer != nullptr)
	{
		vulkanBuffer = vulkanUniformBuffer->GetVulkanResource();
		bufferSize = vulkanUniformBuffer->GetSuballocationSize();
	}
	else
	{
		vulkanBuffer = nullptr;
		bufferSize = VK_WHOLE_SIZE;
	}

	VkBuffer vkBuffer = VK_NULL_HANDLE;
	if(vulkanBuffer != nullptr)
	{
		vkBuffer = vulkanBuffer->GetVulkanHandle();
	}
	else
	{
		const VulkanBuiltinResources& builtinResources = (mGpuDevice.GetBuiltinResources());
		vkBuffer = builtinResources.DummyUniformBuffer->GetVulkanResource()->GetVulkanHandle();
	}

	if(vkBuffer != mUniformBuffers[sequentialResourceIndex])
	{
		mSetInformation.BufferWriteInfos[usedResourceSequentialIndex].buffer = vkBuffer;
		mSetInformation.BufferWriteInfos[usedResourceSequentialIndex].range = bufferSize;
		mUniformBuffers[sequentialResourceIndex] = vkBuffer;

		mSetDirty = true;
	}

	return true;
}

bool VulkanGpuParameterSet::SetSampledTexture(u32 slot, const TShared<Texture>& texture, const TextureSurface& surface, u32 arrayIndex)
{
	if (!GpuParameterSet::SetSampledTexture(slot, texture, surface, arrayIndex))
		return false;

	VulkanGpuPipelineParameterSetLayout& pipelineParameterInformationSet = static_cast<VulkanGpuPipelineParameterSetLayout&>(*mParameterSetLayout);

	const u32 usedBindingSequentialIndex = pipelineParameterInformationSet.GetUsedBindingSequentialIndex(slot);
	const u32 usedResourceSequentialIndex = pipelineParameterInformationSet.GetUsedResourceSequentialIndex(slot, arrayIndex);

	if(usedResourceSequentialIndex == ~0u || usedBindingSequentialIndex == ~0u)
	{
		B3D_LOG(Error, LogRenderBackend, "Provided set/slot combination is not used by the GPU program: {0},{1}.", mSet, slot);
		return false;
	}

	const u32 sequentialResourceIndex = pipelineParameterInformationSet.GetSequentialResourceIndex(slot, arrayIndex);

	Lock lock(mMutex);

	VulkanTexture* vulkanTexture = static_cast<VulkanTexture*>(texture.get());

	VulkanImage* vulkanImage;
	if(vulkanTexture != nullptr)
		vulkanImage = vulkanTexture->GetVulkanResource();
	else
		vulkanImage = nullptr;

	const TArrayView<const GpuParameterObjectType> types = pipelineParameterInformationSet.GetTypes();
	const GpuParameterObjectType objectType = types[usedBindingSequentialIndex];

	VulkanImageView imageView;
	VkImage vkImage = VK_NULL_HANDLE;
	if(vulkanImage != nullptr)
	{
		imageView = vulkanTexture->GetSampledView(surface);
		vkImage = vulkanImage->GetVulkanHandle();

		if(!EnsureImageViewValidForShader(imageView, objectType))
			vulkanImage = nullptr;
	}

	if(vulkanImage == nullptr)
	{
		auto& vkTexManager = static_cast<VulkanTextureManager&>(TextureManager::Instance());

		const TArrayView<const GpuBufferFormat> elementTypes = pipelineParameterInformationSet.GetElementTypes();

		vulkanImage = vkTexManager.GetDummyTexture(types[usedBindingSequentialIndex])->GetVulkanResource();
		VkFormat format = VulkanTextureManager::GetDummyViewFormat(elementTypes[usedBindingSequentialIndex]);

		imageView = vulkanImage->GetView(format, false);
		vkImage = vulkanImage->GetVulkanHandle();
	}

	if(vkImage != mSampledImages[sequentialResourceIndex] || imageView.Handle != mSetInformation.ImageWriteInfos[usedResourceSequentialIndex].imageView)
	{
		mSetInformation.ImageWriteInfos[usedResourceSequentialIndex].imageView = imageView.Handle;
		mSampledImages[sequentialResourceIndex] = vkImage;

		mSetDirty = true;
	}

	return true;
}

bool VulkanGpuParameterSet::SetStorageTexture(u32 slot, const TShared<Texture>& texture, const TextureSurface& surface, u32 arrayIndex)
{
	if (!GpuParameterSet::SetStorageTexture(slot, texture, surface, arrayIndex))
		return false;

	VulkanGpuPipelineParameterSetLayout& pipelineParameterInformationSet = static_cast<VulkanGpuPipelineParameterSetLayout&>(*mParameterSetLayout);
	const u32 usedBindingSequentialIndex = pipelineParameterInformationSet.GetUsedBindingSequentialIndex(slot);
	const u32 usedResourceSequentialIndex = pipelineParameterInformationSet.GetUsedResourceSequentialIndex(slot, arrayIndex);

	if(usedBindingSequentialIndex == ~0u || usedResourceSequentialIndex == ~0u)
	{
		B3D_LOG(Error, LogRenderBackend, "Provided set/slot combination is not used by the GPU program: {0},{1}.", mSet, slot);
		return false;
	}

	const u32 sequentialResourceIndex = pipelineParameterInformationSet.GetSequentialResourceIndex(slot, arrayIndex);

	Lock lock(mMutex);

	VulkanTexture* vulkanTexture = static_cast<VulkanTexture*>(texture.get());

	VulkanImage* vulkanImage;
	if(vulkanTexture != nullptr)
		vulkanImage = vulkanTexture->GetVulkanResource();
	else
		vulkanImage = nullptr;

	const TArrayView<const GpuParameterObjectType> types = pipelineParameterInformationSet.GetTypes();
	const GpuParameterObjectType objectType = types[usedBindingSequentialIndex];

	VulkanImageView imageView;
	VkImage vkImage = VK_NULL_HANDLE;
	if(vulkanImage != nullptr)
	{
		imageView = vulkanImage->GetView(texture->GetProperties().ResolveSurface(surface, true), false);
		vkImage = vulkanImage->GetVulkanHandle();

		if(!EnsureImageViewValidForShader(imageView, objectType))
			vulkanImage = nullptr;
	}

	if(vulkanImage == nullptr)
	{
		auto& vkTexManager = static_cast<VulkanTextureManager&>(TextureManager::Instance());

		const TArrayView<const GpuBufferFormat> elementTypes = pipelineParameterInformationSet.GetElementTypes();

		vulkanImage = vkTexManager.GetDummyTexture(types[usedBindingSequentialIndex])->GetVulkanResource();
		VkFormat format = VulkanTextureManager::GetDummyViewFormat(elementTypes[usedBindingSequentialIndex]);

		imageView = vulkanImage->GetView(format, false);
		vkImage = vulkanImage->GetVulkanHandle();
	}

	if(vkImage != mStorageImages[sequentialResourceIndex] || imageView.Handle != mSetInformation.ImageWriteInfos[usedResourceSequentialIndex].imageView)
	{
		mSetInformation.ImageWriteInfos[usedResourceSequentialIndex].imageView = imageView.Handle;
		mStorageImages[sequentialResourceIndex] = vkImage;

		mSetDirty = true;
	}

	return true;
}

bool VulkanGpuParameterSet::SetStorageBuffer(u32 slot, const TShared<GpuBuffer>& buffer, u32 arrayIndex, GpuBufferViewInformation view)
{
	if (!GpuParameterSet::SetStorageBuffer(slot, buffer, arrayIndex, view))
		return false;

	VulkanGpuPipelineParameterSetLayout& pipelineParameterInformationSet = static_cast<VulkanGpuPipelineParameterSetLayout&>(*mParameterSetLayout);
	const u32 usedBindingSequentialIndex = pipelineParameterInformationSet.GetUsedBindingSequentialIndex(slot);
	const u32 usedResourceSequentialIndex = pipelineParameterInformationSet.GetUsedResourceSequentialIndex(slot, arrayIndex);

	if(usedBindingSequentialIndex == ~0u || usedResourceSequentialIndex == ~0u)
	{
		B3D_LOG(Error, LogRenderBackend, "Provided set/slot combination is not used by the GPU program: {0},{1}.", mSet, slot);
		return false;
	}

	const u32 sequentialResourceIndex = pipelineParameterInformationSet.GetSequentialResourceIndex(slot, arrayIndex);

	Lock lock(mMutex);

	VulkanGpuBuffer* vulkanBuffer = static_cast<VulkanGpuBuffer*>(buffer.get());

	VulkanBuffer* bufferResource = nullptr;
	u32 bufferSize = 0;
	u32 bufferOffset = 0;
	if(vulkanBuffer != nullptr)
	{
		bufferResource = vulkanBuffer->GetVulkanResource();
		bufferOffset = view.Offset;
		bufferSize = view.Range == 0 ? vulkanBuffer->GetSuballocationSize() : view.Range;
	}

	VkWriteDescriptorSet& writeSetInfo = mSetInformation.WriteSetInfos[usedBindingSequentialIndex];

	const bool useView = writeSetInfo.descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	VkBufferView vkBufferView = VK_NULL_HANDLE;
	if(bufferResource == nullptr)
	{
		const VulkanBuiltinResources& builtinResources = (mGpuDevice.GetBuiltinResources());
		if(useView)
		{
			const bool isLoadStore = writeSetInfo.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
			if(isLoadStore)
				bufferResource = builtinResources.DummyStorageBuffer->GetVulkanResource();
			else
				bufferResource = builtinResources.DummyReadBuffer->GetVulkanResource();

			const TArrayView<const GpuBufferFormat> elementTypes = pipelineParameterInformationSet.GetElementTypes();
			const VkFormat format = VulkanUtility::GetBufferFormat(elementTypes[usedBindingSequentialIndex]);
			vkBufferView = bufferResource->GetOrCreateView(format);
		}
		else
		{
			bufferResource = builtinResources.DummyStructuredBuffer->GetVulkanResource();
		}
	}
	else
	{
		if(useView)
		{
			const GpuBufferFormat format = mStorageBufferData[sequentialResourceIndex].View.Format;
			vkBufferView = vulkanBuffer->GetOrCreateView(format);
		}
	}

	const VkBuffer vkBuffer = bufferResource->GetVulkanHandle();

	// Compared with the descriptor written last, since the base class already stored the new view. Texel buffer views cover the whole
	// buffer, while storage buffer descriptors hold their own offset and range.
	VkDescriptorBufferInfo& bufferInfo = mSetInformation.BufferWriteInfos[usedResourceSequentialIndex];
	const VkDeviceSize bufferRange = bufferSize == 0 ? VK_WHOLE_SIZE : bufferSize;

	bool isBufferViewChanged;
	if(useView)
		isBufferViewChanged = mSetInformation.BufferViews[usedResourceSequentialIndex] != vkBufferView;
	else
		isBufferViewChanged = bufferInfo.offset != bufferOffset || bufferInfo.range != bufferRange;

	if(mBuffers[sequentialResourceIndex] != vkBuffer || isBufferViewChanged)
	{
		if(useView)
		{
			mSetInformation.BufferViews[usedResourceSequentialIndex] = vkBufferView;
			writeSetInfo.pTexelBufferView = &mSetInformation.BufferViews[usedResourceSequentialIndex];
		}
		else // Structured storage buffer
		{
			bufferInfo.buffer = vkBuffer;
			bufferInfo.offset = bufferOffset;
			bufferInfo.range = bufferRange;

			writeSetInfo.pTexelBufferView = nullptr;
		}

		mBuffers[sequentialResourceIndex] = vkBuffer;
		mSetDirty = true;
	}

	return true;
}

bool VulkanGpuParameterSet::SetSamplerState(u32 slot, const TShared<SamplerState>& sampler, u32 arrayIndex)
{
	if (!GpuParameterSet::SetSamplerState(slot, sampler, arrayIndex))
		return false;

	VulkanGpuPipelineParameterSetLayout& pipelineParameterInformationSet = static_cast<VulkanGpuPipelineParameterSetLayout&>(*mParameterSetLayout);
	const u32 usedResourceSequentialIndex = pipelineParameterInformationSet.GetUsedResourceSequentialIndex(slot, arrayIndex);
	if(usedResourceSequentialIndex == ~0u)
	{
		B3D_LOG(Error, LogRenderBackend, "Provided set/slot combination is not used by the GPU program: {0},{1}.", mSet, slot);
		return false;
	}

	const u32 sequentialResourceIndex = pipelineParameterInformationSet.GetSequentialResourceIndex(slot, arrayIndex);

	Lock lock(mMutex);

	VulkanSamplerState* vulkanSampler = static_cast<VulkanSamplerState*>(sampler.get());

	TShared<VulkanSamplerState> defaultSampler;
	VulkanSampler* samplerRes;
	if(vulkanSampler != nullptr)
		samplerRes = vulkanSampler->GetVulkanResource();
	else
	{
		defaultSampler = std::static_pointer_cast<VulkanSamplerState>(mGpuDevice.FindOrCreateSamplerState(SamplerStateCreateInformation()));
		samplerRes = defaultSampler->GetVulkanResource();
	}

	VkSampler vkSampler = samplerRes->GetVulkanHandle();
	if(mSamplers[sequentialResourceIndex] != vkSampler)
	{
		mSetInformation.ImageWriteInfos[usedResourceSequentialIndex].sampler = vkSampler;
		mSamplers[sequentialResourceIndex] = vkSampler;

		mSetDirty = true;
	}

	return true;
}

bool VulkanGpuParameterSet::SetAccelerationStructure(u32 slot, const TShared<GpuAccelerationStructure>& accelerationStructure, u32 arrayIndex)
{
	if(!GpuParameterSet::SetAccelerationStructure(slot, accelerationStructure, arrayIndex))
		return false;

	VulkanGpuPipelineParameterSetLayout& pipelineParameterInformationSet = static_cast<VulkanGpuPipelineParameterSetLayout&>(*mParameterSetLayout);
	if(pipelineParameterInformationSet.GetUsedResourceSequentialIndex(slot, arrayIndex) == ~0u)
	{
		B3D_LOG(Error, LogRenderBackend, "Provided set/slot combination is not used by the GPU program: {0},{1}.", mSet, slot);
		return false;
	}

	const u32 sequentialResourceIndex = pipelineParameterInformationSet.GetSequentialResourceIndex(slot, arrayIndex);

	Lock lock(mMutex);

	// The descriptor write reads the handles from mAccelerationStructures directly
	const VkAccelerationStructureKHR handle = GetAccelerationStructureHandle(GetAccelerationStructure(slot, arrayIndex));
	if(mAccelerationStructures[sequentialResourceIndex] != handle)
	{
		mAccelerationStructures[sequentialResourceIndex] = handle;
		mSetDirty = true;
	}

	return true;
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
	UpdateDescriptors(attachments, true);
}

bool VulkanGpuParameterSet::UpdateDescriptors(TArrayView<const GpuRenderPassAttachmentUsage> attachments, bool canWrite)
{
	if(mSetDirty && !canWrite)
		return true;

	VulkanGpuPipelineParameterSetLayout& pipelineParameterInformationSet = static_cast<VulkanGpuPipelineParameterSetLayout&>(*mParameterSetLayout);

	const u32 uniformBufferBindingCount = pipelineParameterInformationSet.GetBindingCount(GpuParameterType::UniformBuffer);
	const u32 sampledTextureBindingCount = pipelineParameterInformationSet.GetBindingCount(GpuParameterType::SampledTexture);
	const u32 storageTextureBindingCount = pipelineParameterInformationSet.GetBindingCount(GpuParameterType::StorageTexture);
	const u32 storageBufferBindingCount = pipelineParameterInformationSet.GetBindingCount(GpuParameterType::StorageBuffer);
	const u32 samplerBindingCount = pipelineParameterInformationSet.GetBindingCount(GpuParameterType::Sampler);
	const u32 accelerationStructureBindingCount = pipelineParameterInformationSet.GetBindingCount(GpuParameterType::AccelerationStructure);

	FrameAllocatorScope frameScope;

	// Checks if internal resource handles changed from what was previously written in the descriptor set. This can happen due to resource
	// writes, as internally the system might find it more performant to discard used resources and create new ones. Without canWrite the
	// first change found is reported.
	for(u32 sequentialBindingIndex = 0; sequentialBindingIndex < uniformBufferBindingCount; sequentialBindingIndex++)
	{
		const u32 arraySize = pipelineParameterInformationSet.GetArraySize(GpuParameterType::UniformBuffer, sequentialBindingIndex);
		const u32 slot = pipelineParameterInformationSet.GetSlot(GpuParameterType::UniformBuffer, sequentialBindingIndex);

		for(u32 arrayIndex = 0; arrayIndex < arraySize; arrayIndex++)
		{
			const u32 sequentialResourceIndex = pipelineParameterInformationSet.GetSequentialResourceIndex(slot, arrayIndex);
			const u32 usedResourceSequentialIndex = pipelineParameterInformationSet.GetUsedResourceSequentialIndex(slot, arrayIndex);

			VulkanBuffer* resource = nullptr;
			VkDeviceSize bufferSize = VK_WHOLE_SIZE;
			u32 bufferOffset = 0;

			if(mUniformBufferData[sequentialResourceIndex].Buffer != nullptr)
			{
				VulkanGpuBuffer *const element = static_cast<VulkanGpuBuffer*>(mUniformBufferData[sequentialResourceIndex].Buffer.get());
				resource = element->GetVulkanResource();
				bufferSize = element->GetSuballocationSize();
				bufferOffset = mUniformBufferData[sequentialResourceIndex].Offset;
			}

			if(resource == nullptr)
			{
				const VulkanBuiltinResources& builtinResources = mGpuDevice.GetBuiltinResources();
				resource = builtinResources.DummyUniformBuffer->GetVulkanResource();

				if(resource == nullptr)
					continue;
			}

			B3D_ASSERT(mUniformBuffers[sequentialResourceIndex] != VK_NULL_HANDLE);

			VkDescriptorBufferInfo& bufferInfo = mSetInformation.BufferWriteInfos[usedResourceSequentialIndex];

			VkBuffer vkBuffer = resource->GetVulkanHandle();
			if(mUniformBuffers[sequentialResourceIndex] != vkBuffer)
			{
				if(!canWrite)
					return true;

				mUniformBuffers[sequentialResourceIndex] = vkBuffer;
				bufferInfo.buffer = vkBuffer;
				bufferInfo.range = bufferSize;

				mSetDirty = true;
			}

			// Dynamic-offset buffers keep the offset out of the descriptor so it can change without a set rewrite
			if(pipelineParameterInformationSet.GetDynamicOffsetIndex(slot) == ~0u && bufferInfo.offset != bufferOffset)
			{
				if(!canWrite)
					return true;

				bufferInfo.offset = bufferOffset;
				mSetDirty = true;
			}
		}
	}

	for(u32 sequentialBindingIndex = 0; sequentialBindingIndex < storageBufferBindingCount; sequentialBindingIndex++)
	{
		const u32 arraySize = pipelineParameterInformationSet.GetArraySize(GpuParameterType::StorageBuffer, sequentialBindingIndex);
		const u32 slot = pipelineParameterInformationSet.GetSlot(GpuParameterType::StorageBuffer, sequentialBindingIndex);

		for(u32 arrayIndex = 0; arrayIndex < arraySize; ++arrayIndex)
		{
			const u32 sequentialResourceIndex = pipelineParameterInformationSet.GetSequentialResourceIndex(slot, arrayIndex);
			const u32 usedBindingSequentialIndex = pipelineParameterInformationSet.GetUsedBindingSequentialIndex(slot);
			const u32 usedResourceSequentialIndex = pipelineParameterInformationSet.GetUsedResourceSequentialIndex(slot, arrayIndex);

			TArrayView<const GpuParameterObjectType> types = pipelineParameterInformationSet.GetTypes();
			GpuParameterObjectType type = types[usedBindingSequentialIndex];

			VulkanBuffer* resource = nullptr;
			VkDeviceSize bufferSize = VK_WHOLE_SIZE;
			u32 bufferOffset = 0;

			if(mStorageBufferData[sequentialResourceIndex].Buffer != nullptr)
			{
				auto* element = static_cast<VulkanGpuBuffer*>(mStorageBufferData[sequentialResourceIndex].Buffer.get());
				resource = element->GetVulkanResource();

				bufferSize = element->GetSuballocationSize();
				bufferOffset = mStorageBufferData[sequentialResourceIndex].View.Offset;
			}

			if(resource == nullptr)
			{
				const VulkanBuiltinResources& builtinResources = mGpuDevice.GetBuiltinResources();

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

			VkBuffer vkBuffer = resource->GetVulkanHandle();
			if(mBuffers[sequentialResourceIndex] != vkBuffer)
			{
				if(!canWrite)
					return true;

				mBuffers[sequentialResourceIndex] = vkBuffer;

				VkBufferView view = VK_NULL_HANDLE;
				if(GpuObjectParameterTypeInformation::IsTypedBuffer(type))
				{
					if(mStorageBufferData[sequentialResourceIndex].Buffer != nullptr)
					{
						auto* element = static_cast<VulkanGpuBuffer*>(mStorageBufferData[sequentialResourceIndex].Buffer.get());
						view = element->GetOrCreateView(mStorageBufferData[sequentialResourceIndex].View.Format);
					}
					else
					{
						TArrayView<const GpuBufferFormat> elementTypes = pipelineParameterInformationSet.GetElementTypes();
						view = resource->GetOrCreateView(VulkanUtility::GetBufferFormat(elementTypes[usedBindingSequentialIndex]));
					}
				}

				if(view)
				{
					const u32 usedResourceSequentialFirstArrayEntryIndex = pipelineParameterInformationSet.GetUsedResourceSequentialIndex(slot, arrayIndex);

					mSetInformation.BufferViews[usedResourceSequentialIndex] = view;
					mSetInformation.WriteSetInfos[usedBindingSequentialIndex].pTexelBufferView = &mSetInformation.BufferViews[usedResourceSequentialFirstArrayEntryIndex];
				}
				else // Structured storage buffer
				{
					mSetInformation.BufferWriteInfos[usedResourceSequentialIndex].buffer = vkBuffer;
					mSetInformation.BufferWriteInfos[usedResourceSequentialIndex].offset = bufferOffset;
					mSetInformation.BufferWriteInfos[usedResourceSequentialIndex].range = bufferSize;
					mSetInformation.WriteSetInfos[usedBindingSequentialIndex].pTexelBufferView = nullptr;
				}

				mSetDirty = true;
			}
		}
	}

	for(u32 sequentialBindingIndex = 0; sequentialBindingIndex < samplerBindingCount; sequentialBindingIndex++)
	{
		const u32 arraySize = pipelineParameterInformationSet.GetArraySize(GpuParameterType::Sampler, sequentialBindingIndex);
		const u32 slot = pipelineParameterInformationSet.GetSlot(GpuParameterType::Sampler, sequentialBindingIndex);

		for(u32 arrayIndex = 0; arrayIndex < arraySize; arrayIndex++)
		{
			const u32 sequentialResourceIndex = pipelineParameterInformationSet.GetSequentialResourceIndex(slot, arrayIndex);

			if(mSamplerStates[sequentialResourceIndex] == nullptr)
				continue;

			VulkanSamplerState* element = static_cast<VulkanSamplerState*>(mSamplerStates[sequentialResourceIndex].get());
			VulkanSampler* resource = element->GetVulkanResource();
			if(resource == nullptr)
				continue;

			B3D_ASSERT(mSamplers[sequentialResourceIndex] != VK_NULL_HANDLE);

			VkSampler vkSampler = resource->GetVulkanHandle();
			if(mSamplers[sequentialResourceIndex] != vkSampler)
			{
				if(!canWrite)
					return true;

				mSamplers[sequentialResourceIndex] = vkSampler;

				const u32 usedResourceSequentialIndex = pipelineParameterInformationSet.GetUsedResourceSequentialIndex(slot, arrayIndex);
				mSetInformation.ImageWriteInfos[usedResourceSequentialIndex].sampler = vkSampler;

				mSetDirty = true;
			}
		}
	}

	for(u32 sequentialBindingIndex = 0; sequentialBindingIndex < storageTextureBindingCount; sequentialBindingIndex++)
	{
		const u32 arraySize = pipelineParameterInformationSet.GetArraySize(GpuParameterType::StorageTexture, sequentialBindingIndex);
		const u32 slot = pipelineParameterInformationSet.GetSlot(GpuParameterType::StorageTexture, sequentialBindingIndex);

		const u32 usedBindingSequentialIndex = pipelineParameterInformationSet.GetUsedBindingSequentialIndex(slot);
		for(u32 arrayIndex = 0; arrayIndex < arraySize; arrayIndex++)
		{
			const u32 sequentialResourceIndex = pipelineParameterInformationSet.GetSequentialResourceIndex(slot, arrayIndex);

			VulkanImage* vulkanImage = nullptr;
			TextureSurface surface = mStorageTextureData[sequentialResourceIndex].Surface;
			if(mStorageTextureData[sequentialResourceIndex].Texture != nullptr)
			{
				auto* element = static_cast<VulkanTexture*>(mStorageTextureData[sequentialResourceIndex].Texture.get());
				vulkanImage = element->GetVulkanResource();
				surface = element->GetProperties().ResolveSurface(surface, true);
			}

			const TArrayView<const GpuParameterObjectType> types = pipelineParameterInformationSet.GetTypes();
			const GpuParameterObjectType objectType = types[usedBindingSequentialIndex];

			VulkanImageView imageView;
			if(vulkanImage != nullptr)
			{
				imageView = vulkanImage->GetView(surface, false);

				if(!EnsureImageViewValidForShader(imageView, objectType))
					vulkanImage = nullptr;
			}

			if(vulkanImage == nullptr)
			{
				auto& vkTexManager = static_cast<VulkanTextureManager&>(TextureManager::Instance());

				vulkanImage = vkTexManager.GetDummyTexture(objectType)->GetVulkanResource();

				if(vulkanImage == nullptr)
					continue;

				const TArrayView<const GpuBufferFormat> elementTypes = pipelineParameterInformationSet.GetElementTypes();
				const VkFormat format = VulkanTextureManager::GetDummyViewFormat(elementTypes[usedBindingSequentialIndex]);

				imageView = vulkanImage->GetView(format, false);
			}

			B3D_ASSERT(mStorageImages[sequentialResourceIndex] != VK_NULL_HANDLE);

			VkImage vkImage = vulkanImage->GetVulkanHandle();
			if(mStorageImages[sequentialResourceIndex] != vkImage)
			{
				if(!canWrite)
					return true;

				mStorageImages[sequentialResourceIndex] = vkImage;

				const u32 usedResourceSequentialIndex = pipelineParameterInformationSet.GetUsedResourceSequentialIndex(slot, arrayIndex);
				mSetInformation.ImageWriteInfos[usedResourceSequentialIndex].imageView = imageView.Handle;

				mSetDirty = true;
			}
		}
	}

	for(u32 sequentialBindingIndex = 0; sequentialBindingIndex < sampledTextureBindingCount; sequentialBindingIndex++)
	{
		const u32 arraySize = pipelineParameterInformationSet.GetArraySize(GpuParameterType::SampledTexture, sequentialBindingIndex);
		const u32 slot = pipelineParameterInformationSet.GetSlot(GpuParameterType::SampledTexture, sequentialBindingIndex);

		const u32 usedBindingSequentialIndex = pipelineParameterInformationSet.GetUsedBindingSequentialIndex(slot);

		for(u32 arrayIndex = 0; arrayIndex < arraySize; arrayIndex++)
		{
			const u32 sequentialResourceIndex = pipelineParameterInformationSet.GetSequentialResourceIndex(slot, arrayIndex);
			const u32 usedResourceSequentialIndex = pipelineParameterInformationSet.GetUsedResourceSequentialIndex(slot, arrayIndex);

			VulkanTexture* element = static_cast<VulkanTexture*>(mSampledTextureData[sequentialResourceIndex].Texture.get());
			VulkanImage* vulkanImage = nullptr;
			GpuImageLayout gpuLayout = GpuImageLayout::ShaderReadOnly;
			if(element != nullptr)
			{
				vulkanImage = element->GetVulkanResource();
				gpuLayout = element->UsesGeneralLayout() ? GpuImageLayout::General : GpuImageLayout::ShaderReadOnly;
			}

			const TextureSurface& surface = mSampledTextureData[sequentialResourceIndex].Surface;
			const TArrayView<const GpuParameterObjectType> types = pipelineParameterInformationSet.GetTypes();
			const GpuParameterObjectType objectType = types[usedBindingSequentialIndex];

			VulkanImageView imageView;
			if(vulkanImage != nullptr)
			{
				imageView = element->GetSampledView(surface);

				if(!EnsureImageViewValidForShader(imageView, objectType))
					vulkanImage = nullptr;
			}

			if(vulkanImage == nullptr)
			{
				auto& vkTexManager = static_cast<VulkanTextureManager&>(TextureManager::Instance());

				vulkanImage = vkTexManager.GetDummyTexture(objectType)->GetVulkanResource();
				gpuLayout = GpuImageLayout::ShaderReadOnly;

				if(vulkanImage == nullptr)
					continue;

				const TArrayView<const GpuBufferFormat> elementTypes = pipelineParameterInformationSet.GetElementTypes();
				const VkFormat format = VulkanTextureManager::GetDummyViewFormat(elementTypes[usedBindingSequentialIndex]);

				imageView = vulkanImage->GetView(format, false);
			}

			GpuTextureSubresourceRange range = vulkanImage->GetRange(surface);
			// GetRange() reports resource aspects, while sampled depth-stencil views select only the depth plane.
			if(range.AspectMask.IsSet(GpuTextureAspectFlag::Depth))
				range.AspectMask = GpuTextureAspectFlag::Depth;

			const GpuImageLayout resolvedLayout = GpuBackendUtility::ResolveShaderImageLayout(attachments, vulkanImage, range, gpuLayout);

			B3D_ASSERT(mSampledImages[sequentialResourceIndex] != VK_NULL_HANDLE);

			VkDescriptorImageInfo& imageInfo = mSetInformation.ImageWriteInfos[usedResourceSequentialIndex];

			// The view changes without the image when the resident mip level of a virtual texture changes
			VkImage vkImage = vulkanImage->GetVulkanHandle();
			const VkImageLayout vkImageLayout = VulkanUtility::ToVkImageLayout(resolvedLayout);
			if(mSampledImages[sequentialResourceIndex] != vkImage || imageInfo.imageView != imageView.Handle || imageInfo.imageLayout != vkImageLayout)
			{
				if(!canWrite)
					return true;

				mSampledImages[sequentialResourceIndex] = vkImage;
				imageInfo.imageView = imageView.Handle;
				imageInfo.imageLayout = vkImageLayout;

				mSetDirty = true;
			}
		}
	}

	for(u32 sequentialBindingIndex = 0; sequentialBindingIndex < accelerationStructureBindingCount; sequentialBindingIndex++)
	{
		const u32 arraySize = pipelineParameterInformationSet.GetArraySize(GpuParameterType::AccelerationStructure, sequentialBindingIndex);
		const u32 slot = pipelineParameterInformationSet.GetSlot(GpuParameterType::AccelerationStructure, sequentialBindingIndex);

		for(u32 arrayIndex = 0; arrayIndex < arraySize; arrayIndex++)
		{
			const u32 sequentialResourceIndex = pipelineParameterInformationSet.GetSequentialResourceIndex(slot, arrayIndex);

			const VkAccelerationStructureKHR handle = GetAccelerationStructureHandle(GetAccelerationStructure(slot, arrayIndex));
			if(mAccelerationStructures[sequentialResourceIndex] != handle)
			{
				if(!canWrite)
					return true;

				mAccelerationStructures[sequentialResourceIndex] = handle;
				mSetDirty = true;
			}
		}
	}

	if(!mSetDirty)
		return false;

	// If current set is bound, allocate new from pool
	if(mSetInformation.DescriptorSet->IsBound())
	{
		VulkanGpuParameterSetPool* vulkanPool = static_cast<VulkanGpuParameterSetPool*>(mOwnerPool);
		VulkanDescriptorLayout* layout = pipelineParameterInformationSet.GetLayout();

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
	VulkanGpuPipelineParameterSetLayout& pipelineParameterInformationSet = static_cast<VulkanGpuPipelineParameterSetLayout&>(*mParameterSetLayout);

	const u32 uniformBufferBindingCount = pipelineParameterInformationSet.GetBindingCount(GpuParameterType::UniformBuffer);
	const u32 sampledTextureBindingCount = pipelineParameterInformationSet.GetBindingCount(GpuParameterType::SampledTexture);
	const u32 storageTextureBindingCount = pipelineParameterInformationSet.GetBindingCount(GpuParameterType::StorageTexture);
	const u32 storageBufferBindingCount = pipelineParameterInformationSet.GetBindingCount(GpuParameterType::StorageBuffer);
	const u32 samplerBindingCount = pipelineParameterInformationSet.GetBindingCount(GpuParameterType::Sampler);
	const u32 accelerationStructureBindingCount = pipelineParameterInformationSet.GetBindingCount(GpuParameterType::AccelerationStructure);

	const u32 firstDynamicOffset = (u32)outDynamicOffsets.Size();
	outDynamicOffsets.Resize(firstDynamicOffset + pipelineParameterInformationSet.GetDynamicOffsetCount(), 0);

	Lock lock(mMutex);

	// Only the owner thread writes the set. Other threads, such as those recording a frame graph in parallel, bind it as it was flushed.
	if(IsOwnedByThisThread())
		UpdateDescriptors(resourceTracker.GetRenderPassAttachments(), true);
#if B3D_BUILD_TYPE_DEVELOPMENT
	else if(UpdateDescriptors(resourceTracker.GetRenderPassAttachments(), false))
	{
		B3D_LOG(Error, LogRenderBackend, "Parameter set {0} is bound on a thread that does not own it, but was not flushed for the bind. Flush it with "
			"GpuParameterSet::Flush() on the owner thread first, for the render pass it is bound in.", GetSet());
	}
#endif

	// Registers the resources the descriptors reference with the command buffer
	const VulkanBuiltinResources& builtinResources = mGpuDevice.GetBuiltinResources();
	for(u32 sequentialBindingIndex = 0; sequentialBindingIndex < uniformBufferBindingCount; sequentialBindingIndex++)
	{
		const u32 arraySize = pipelineParameterInformationSet.GetArraySize(GpuParameterType::UniformBuffer, sequentialBindingIndex);
		const u32 slot = pipelineParameterInformationSet.GetSlot(GpuParameterType::UniformBuffer, sequentialBindingIndex);

		for(u32 arrayIndex = 0; arrayIndex < arraySize; arrayIndex++)
		{
			const u32 sequentialResourceIndex = pipelineParameterInformationSet.GetSequentialResourceIndex(slot, arrayIndex);
			const UniformBufferData& data = mUniformBufferData[sequentialResourceIndex];

			VulkanBuffer* resource = data.Buffer != nullptr ? static_cast<VulkanGpuBuffer*>(data.Buffer.get())->GetVulkanResource() : nullptr;
			const u32 bufferOffset = resource != nullptr ? data.Offset : 0;
			if(resource == nullptr)
				resource = builtinResources.DummyUniformBuffer->GetVulkanResource();

			if(resource == nullptr)
				continue;

			resourceTracker.TrackBufferUsage(resource, GpuAccessFlag::Read, bufferOffset);

			const u32 dynamicOffsetIndex = pipelineParameterInformationSet.GetDynamicOffsetIndex(slot);
			if(dynamicOffsetIndex != ~0u)
				outDynamicOffsets[firstDynamicOffset + dynamicOffsetIndex] = bufferOffset;
		}
	}

	for(u32 sequentialBindingIndex = 0; sequentialBindingIndex < storageBufferBindingCount; sequentialBindingIndex++)
	{
		const u32 arraySize = pipelineParameterInformationSet.GetArraySize(GpuParameterType::StorageBuffer, sequentialBindingIndex);
		const u32 slot = pipelineParameterInformationSet.GetSlot(GpuParameterType::StorageBuffer, sequentialBindingIndex);

		const GpuParameterObjectType type = pipelineParameterInformationSet.GetTypes()[pipelineParameterInformationSet.GetUsedBindingSequentialIndex(slot)];
		const bool isReadWrite = GpuObjectParameterTypeInformation::IsReadWriteBuffer(type);
		for(u32 arrayIndex = 0; arrayIndex < arraySize; ++arrayIndex)
		{
			const u32 sequentialResourceIndex = pipelineParameterInformationSet.GetSequentialResourceIndex(slot, arrayIndex);
			const StorageBufferData& data = mStorageBufferData[sequentialResourceIndex];

			VulkanBuffer* resource = data.Buffer != nullptr ? static_cast<VulkanGpuBuffer*>(data.Buffer.get())->GetVulkanResource() : nullptr;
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

			resourceTracker.TrackBufferUsage(resource, isReadWrite ? GpuAccessFlag::Read | GpuAccessFlag::Write : GpuAccessFlags(GpuAccessFlag::Read), bufferOffset);
		}
	}

	for(u32 sequentialBindingIndex = 0; sequentialBindingIndex < samplerBindingCount; sequentialBindingIndex++)
	{
		const u32 arraySize = pipelineParameterInformationSet.GetArraySize(GpuParameterType::Sampler, sequentialBindingIndex);
		const u32 slot = pipelineParameterInformationSet.GetSlot(GpuParameterType::Sampler, sequentialBindingIndex);

		for(u32 arrayIndex = 0; arrayIndex < arraySize; arrayIndex++)
		{
			const u32 sequentialResourceIndex = pipelineParameterInformationSet.GetSequentialResourceIndex(slot, arrayIndex);
			if(mSamplerStates[sequentialResourceIndex] == nullptr)
				continue;

			VulkanSampler* resource = static_cast<VulkanSamplerState*>(mSamplerStates[sequentialResourceIndex].get())->GetVulkanResource();
			if(resource != nullptr)
				resourceTracker.TrackResourceUsage(resource, GpuAccessFlag::Read);
		}
	}

	// Bottom levels a top level references are kept alive by the top level itself (see GpuAccelerationStructure)
	for(u32 sequentialBindingIndex = 0; sequentialBindingIndex < accelerationStructureBindingCount; sequentialBindingIndex++)
	{
		const u32 arraySize = pipelineParameterInformationSet.GetArraySize(GpuParameterType::AccelerationStructure, sequentialBindingIndex);
		const u32 slot = pipelineParameterInformationSet.GetSlot(GpuParameterType::AccelerationStructure, sequentialBindingIndex);

		for(u32 arrayIndex = 0; arrayIndex < arraySize; arrayIndex++)
		{
			const TShared<GpuAccelerationStructure> accelerationStructure = GetAccelerationStructure(slot, arrayIndex);
			if(accelerationStructure != nullptr)
				resourceTracker.TrackResourceUsage(static_cast<VulkanGpuAccelerationStructure&>(*accelerationStructure).GetVulkanResource(), GpuAccessFlag::Read);
		}
	}

	// Images are tracked over the subresources their views select. Slots without a texture read a dummy texture.
	const auto fnTrackImages = [&pipelineParameterInformationSet, &resourceTracker](GpuParameterType parameterType, u32 bindingCount, const TextureData* textureData,
		GpuAccessFlags access)
	{
		for(u32 sequentialBindingIndex = 0; sequentialBindingIndex < bindingCount; sequentialBindingIndex++)
		{
			const u32 arraySize = pipelineParameterInformationSet.GetArraySize(parameterType, sequentialBindingIndex);
			const u32 slot = pipelineParameterInformationSet.GetSlot(parameterType, sequentialBindingIndex);

			for(u32 arrayIndex = 0; arrayIndex < arraySize; arrayIndex++)
			{
				const TextureData& data = textureData[pipelineParameterInformationSet.GetSequentialResourceIndex(slot, arrayIndex)];

				VulkanImage* vulkanImage = data.Texture != nullptr ? static_cast<VulkanTexture*>(data.Texture.get())->GetVulkanResource() : nullptr;
				if(vulkanImage == nullptr)
				{
					const GpuParameterObjectType objectType = pipelineParameterInformationSet.GetTypes()[pipelineParameterInformationSet.GetUsedBindingSequentialIndex(slot)];
					vulkanImage = static_cast<VulkanTextureManager&>(TextureManager::Instance()).GetDummyTexture(objectType)->GetVulkanResource();
					if(vulkanImage == nullptr)
						continue;
				}

				GpuTextureSubresourceRange range = vulkanImage->GetRange(data.Surface);
				// GetRange() reports resource aspects, while sampled depth-stencil views select only the depth plane.
				if(parameterType == GpuParameterType::SampledTexture && range.AspectMask.IsSet(GpuTextureAspectFlag::Depth))
					range.AspectMask = GpuTextureAspectFlag::Depth;

				if(!resourceTracker.TrackShaderImageUsage(vulkanImage, range, access))
					return false;
			}
		}

		return true;
	};

	if(!fnTrackImages(GpuParameterType::StorageTexture, storageTextureBindingCount, mStorageTextureData, GpuAccessFlag::Read | GpuAccessFlag::Write))
		return false;

	if(!fnTrackImages(GpuParameterType::SampledTexture, sampledTextureBindingCount, mSampledTextureData, GpuAccessFlag::Read))
		return false;

	VulkanDescriptorSet* const set = mSetInformation.DescriptorSet;

	resourceTracker.TrackResourceUsage(set, GpuAccessFlag::Read);
	outSet = set->GetVulkanHandle();

	return true;
}
