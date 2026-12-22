//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DVulkanDeviceFeatures.h"
#include "GpuBackend/B3DGpuBackend.h"
#include "GpuBackend/B3DGpuBindlessHeap.h"

using namespace b3d;
using namespace b3d::render;

VulkanDeviceFeatures::VulkanDeviceFeatures(VkPhysicalDevice physicalDevice)
{
	vkGetPhysicalDeviceProperties(physicalDevice, &mProperties);
	vkGetPhysicalDeviceFeatures(physicalDevice, &mFeatures);

	if(mProperties.apiVersion < VK_API_VERSION_1_3)
		B3D_LOG(Fatal, LogRenderBackend, "The selected GPU does not support Vulkan 1.3. Update the graphics driver, select another GPU, or use a different backend.");

	// Set up extensions. Required: swapchain, maintenance1, maintenance2. Plus optional ones discovered
	// below (shader_viewport_index_layer).
	mExtensions[mExtensionCount++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
	mExtensions[mExtensionCount++] = VK_KHR_MAINTENANCE1_EXTENSION_NAME;
	mExtensions[mExtensionCount++] = VK_KHR_MAINTENANCE2_EXTENSION_NAME;

	bool supportsMutableDescriptorType = false;
	bool supportsRobustness2 = false;
	bool supportsAccelerationStructureExtension = false;
	bool supportsDeferredHostOperationsExtension = false;
	bool supportsRayQueryExtension = false;
	bool supportsRayTracingPipelineExtension = false;
	bool supportsImageViewMinLodExtension = false;
#ifdef VK_KHR_unified_image_layouts
	bool supportsUnifiedImageLayoutsExtension = false;
#endif

	// Enumerate supported extensions
	uint32_t availableExtensionCount = 0;
	vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &availableExtensionCount, nullptr);
	if(availableExtensionCount > 0)
	{
		Vector<VkExtensionProperties> availableExtensions(availableExtensionCount);
		if(vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &availableExtensionCount, availableExtensions.data()) == VK_SUCCESS)
		{
			for(auto entry : availableExtensions)
			{
				if(strcmp(entry.extensionName, VK_EXT_SHADER_VIEWPORT_INDEX_LAYER_EXTENSION_NAME) == 0)
				{
					mExtensions[mExtensionCount++] = VK_EXT_SHADER_VIEWPORT_INDEX_LAYER_EXTENSION_NAME;
				}
				else if(strcmp(entry.extensionName, VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME) == 0)
					supportsMutableDescriptorType = true;
				else if(strcmp(entry.extensionName, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME) == 0)
					supportsRobustness2 = true;
				else if(strcmp(entry.extensionName, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) == 0)
					supportsAccelerationStructureExtension = true;
				else if(strcmp(entry.extensionName, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME) == 0)
					supportsDeferredHostOperationsExtension = true;
				else if(strcmp(entry.extensionName, VK_KHR_RAY_QUERY_EXTENSION_NAME) == 0)
					supportsRayQueryExtension = true;
				else if(strcmp(entry.extensionName, VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME) == 0)
					supportsRayTracingPipelineExtension = true;
				else if(strcmp(entry.extensionName, VK_EXT_IMAGE_VIEW_MIN_LOD_EXTENSION_NAME) == 0)
					supportsImageViewMinLodExtension = true;
#ifdef VK_KHR_unified_image_layouts
				else if(strcmp(entry.extensionName, VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME) == 0)
					supportsUnifiedImageLayoutsExtension = true;
#endif
#if B3D_PROFILING_ENABLED
				else if(strcmp(entry.extensionName, VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) == 0)
					mSupportsCalibratedTimestampsEXT = true;
#ifdef VK_KHR_calibrated_timestamps
				else if(strcmp(entry.extensionName, VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) == 0)
					mUseCalibratedTimestampsKHR = true;
#endif
#endif
#if B3D_BUILD_TYPE_DEVELOPMENT
				else if(strcmp(entry.extensionName, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME) == 0)
				{
					mExtensions[mExtensionCount++] = VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME;
					mSupportsPipelineExecutableProperties = true;
				}
#endif
			}
		}
	}

#if B3D_PROFILING_ENABLED
	if(mUseCalibratedTimestampsKHR)
		mExtensions[mExtensionCount++] = "VK_KHR_calibrated_timestamps";
	else if(mSupportsCalibratedTimestampsEXT)
		mExtensions[mExtensionCount++] = VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME;
#endif

	VkPhysicalDeviceTimelineSemaphoreFeatures timelineFeatureProbe = {};
	timelineFeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES;

	VkPhysicalDeviceSeparateDepthStencilLayoutsFeatures separateDepthStencilLayoutsFeatureProbe = {};
	separateDepthStencilLayoutsFeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SEPARATE_DEPTH_STENCIL_LAYOUTS_FEATURES;
	timelineFeatureProbe.pNext = &separateDepthStencilLayoutsFeatureProbe;

	VkPhysicalDeviceDescriptorIndexingFeatures descriptorIndexingFeatureProbe = {};
	descriptorIndexingFeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES;
	separateDepthStencilLayoutsFeatureProbe.pNext = &descriptorIndexingFeatureProbe;

	VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT mutableDescriptorTypeFeatureProbe = {};
	mutableDescriptorTypeFeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT;
	if(supportsMutableDescriptorType)
		descriptorIndexingFeatureProbe.pNext = &mutableDescriptorTypeFeatureProbe;

	VkPhysicalDeviceRobustness2FeaturesEXT robustness2FeatureProbe = {};
	robustness2FeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT;
	if(supportsRobustness2)
	{
		robustness2FeatureProbe.pNext = descriptorIndexingFeatureProbe.pNext;
		descriptorIndexingFeatureProbe.pNext = &robustness2FeatureProbe;
	}

	// Ray tracing is probed only when it is allowed, so the device reports none of it otherwise
	const bool probesRayTracing = gGpuRayTracing.Get() && supportsAccelerationStructureExtension && supportsDeferredHostOperationsExtension;

	VkPhysicalDeviceBufferDeviceAddressFeatures bufferDeviceAddressFeatureProbe = {};
	bufferDeviceAddressFeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;

	VkPhysicalDeviceAccelerationStructureFeaturesKHR accelerationStructureFeatureProbe = {};
	accelerationStructureFeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;

	VkPhysicalDeviceRayQueryFeaturesKHR rayQueryFeatureProbe = {};
	rayQueryFeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;

	VkPhysicalDeviceRayTracingPipelineFeaturesKHR rayTracingPipelineFeatureProbe = {};
	rayTracingPipelineFeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR;

	if(probesRayTracing)
	{
		bufferDeviceAddressFeatureProbe.pNext = &accelerationStructureFeatureProbe;
		accelerationStructureFeatureProbe.pNext = descriptorIndexingFeatureProbe.pNext;
		descriptorIndexingFeatureProbe.pNext = &bufferDeviceAddressFeatureProbe;

		if(supportsRayQueryExtension)
		{
			rayQueryFeatureProbe.pNext = descriptorIndexingFeatureProbe.pNext;
			descriptorIndexingFeatureProbe.pNext = &rayQueryFeatureProbe;
		}

		if(supportsRayTracingPipelineExtension)
		{
			rayTracingPipelineFeatureProbe.pNext = descriptorIndexingFeatureProbe.pNext;
			descriptorIndexingFeatureProbe.pNext = &rayTracingPipelineFeatureProbe;
		}
	}

	// Virtual textures clamp the minimum level of detail of their views to the resident mip level
	const bool probesImageViewMinLod = supportsImageViewMinLodExtension && gGpuVirtualMemory.Get() && mFeatures.sparseResidencyImage2D == VK_TRUE;

	VkPhysicalDeviceImageViewMinLodFeaturesEXT imageViewMinLodFeatureProbe = {};
	imageViewMinLodFeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_VIEW_MIN_LOD_FEATURES_EXT;
	if(probesImageViewMinLod)
	{
		imageViewMinLodFeatureProbe.pNext = descriptorIndexingFeatureProbe.pNext;
		descriptorIndexingFeatureProbe.pNext = &imageViewMinLodFeatureProbe;
	}

#ifdef VK_KHR_unified_image_layouts
	VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR unifiedImageLayoutsFeatureProbe = {};
	unifiedImageLayoutsFeatureProbe.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR;
	if(supportsUnifiedImageLayoutsExtension)
	{
		unifiedImageLayoutsFeatureProbe.pNext = descriptorIndexingFeatureProbe.pNext;
		descriptorIndexingFeatureProbe.pNext = &unifiedImageLayoutsFeatureProbe;
	}
#endif

	VkPhysicalDeviceFeatures2 features2 = {};
	features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
	features2.pNext = &timelineFeatureProbe;

	vkGetPhysicalDeviceFeatures2(physicalDevice, &features2);

	if(timelineFeatureProbe.timelineSemaphore != VK_TRUE)
		B3D_LOG(Fatal, LogRenderBackend, "The Vulkan device does not support the Vulkan 1.2 timelineSemaphore feature required for queue synchronization. Update the graphics driver or use a different backend.");

	if(separateDepthStencilLayoutsFeatureProbe.separateDepthStencilLayouts != VK_TRUE)
		B3D_LOG(Fatal, LogRenderBackend, "The Vulkan device does not support the Vulkan 1.2 separateDepthStencilLayouts feature required for independent depth and stencil synchronization. Update the graphics driver or use a different backend.");

	// The bindless heaps are a set of update-after-bind arrays, with resources of every class in one mutable binding
	mSupportsBindlessResources = supportsMutableDescriptorType && mutableDescriptorTypeFeatureProbe.mutableDescriptorType == VK_TRUE &&
		descriptorIndexingFeatureProbe.runtimeDescriptorArray == VK_TRUE &&
		descriptorIndexingFeatureProbe.descriptorBindingPartiallyBound == VK_TRUE &&
		descriptorIndexingFeatureProbe.descriptorBindingVariableDescriptorCount == VK_TRUE &&
		descriptorIndexingFeatureProbe.descriptorBindingUpdateUnusedWhilePending == VK_TRUE &&
		descriptorIndexingFeatureProbe.descriptorBindingSampledImageUpdateAfterBind == VK_TRUE &&
		descriptorIndexingFeatureProbe.descriptorBindingUniformTexelBufferUpdateAfterBind == VK_TRUE &&
		descriptorIndexingFeatureProbe.descriptorBindingStorageBufferUpdateAfterBind == VK_TRUE &&
		descriptorIndexingFeatureProbe.shaderUniformTexelBufferArrayDynamicIndexing == VK_TRUE &&
		descriptorIndexingFeatureProbe.shaderSampledImageArrayNonUniformIndexing == VK_TRUE &&
		descriptorIndexingFeatureProbe.shaderUniformTexelBufferArrayNonUniformIndexing == VK_TRUE &&
		descriptorIndexingFeatureProbe.shaderStorageBufferArrayNonUniformIndexing == VK_TRUE &&
		mFeatures.shaderSampledImageArrayDynamicIndexing == VK_TRUE &&
		mFeatures.shaderStorageBufferArrayDynamicIndexing == VK_TRUE &&
		mProperties.limits.maxBoundDescriptorSets > kGpuBindlessParameterSet;

	if(mSupportsBindlessResources)
		mExtensions[mExtensionCount++] = VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME;

	// Acceleration structure builds read their inputs through device addresses. Empty acceleration structure slots hold null descriptors,
	// since an empty structure only exists after a build. Pipelines also need ray query, because DXC declares RayQueryKHR in ray
	// generation programs that trace against an acceleration structure.
	const bool hasNullDescriptor = supportsRobustness2 && robustness2FeatureProbe.nullDescriptor == VK_TRUE;
	mSupportsAccelerationStructures = probesRayTracing && accelerationStructureFeatureProbe.accelerationStructure == VK_TRUE && bufferDeviceAddressFeatureProbe.bufferDeviceAddress == VK_TRUE &&
		hasNullDescriptor;
	mIsBufferDeviceAddressEnabled = mSupportsAccelerationStructures;

	// Retired bindless slots use null descriptors too, which only development builds clear
	mSupportsNullDescriptor = mSupportsAccelerationStructures || (B3D_BUILD_TYPE_DEVELOPMENT && mSupportsBindlessResources && hasNullDescriptor);
	if(mSupportsNullDescriptor)
		mExtensions[mExtensionCount++] = VK_EXT_ROBUSTNESS_2_EXTENSION_NAME;

	// Bindless top level acceleration structures are written into the heap after it is bound
	mSupportsAccelerationStructureUpdateAfterBind = mSupportsAccelerationStructures && mSupportsBindlessResources &&
		accelerationStructureFeatureProbe.descriptorBindingAccelerationStructureUpdateAfterBind == VK_TRUE;
	mSupportsRayQuery = mSupportsAccelerationStructures && supportsRayQueryExtension && rayQueryFeatureProbe.rayQuery == VK_TRUE;
	mSupportsRayTracingPipeline = mSupportsRayQuery && supportsRayTracingPipelineExtension && rayTracingPipelineFeatureProbe.rayTracingPipeline == VK_TRUE;

	if(mSupportsAccelerationStructures)
	{
		mExtensions[mExtensionCount++] = VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME;
		mExtensions[mExtensionCount++] = VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME;
	}

	if(mSupportsRayQuery)
		mExtensions[mExtensionCount++] = VK_KHR_RAY_QUERY_EXTENSION_NAME;

	if(mSupportsRayTracingPipeline)
		mExtensions[mExtensionCount++] = VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME;

	mSupportsImageViewMinLod = probesImageViewMinLod && imageViewMinLodFeatureProbe.minLod == VK_TRUE;
	if(mSupportsImageViewMinLod)
		mExtensions[mExtensionCount++] = VK_EXT_IMAGE_VIEW_MIN_LOD_EXTENSION_NAME;

#ifdef VK_KHR_unified_image_layouts
	mSupportsUnifiedImageLayouts = supportsUnifiedImageLayoutsExtension && unifiedImageLayoutsFeatureProbe.unifiedImageLayouts == VK_TRUE;
	if(mSupportsUnifiedImageLayouts)
		mExtensions[mExtensionCount++] = VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME;
#endif

	// Build the enabled-feature pNext chain
	mTimelineFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES;
	mTimelineFeatures.pNext = mEnabledFeatureChain;
	mTimelineFeatures.timelineSemaphore = VK_TRUE;
	mEnabledFeatureChain = &mTimelineFeatures;

	mSeparateDepthStencilLayoutsFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SEPARATE_DEPTH_STENCIL_LAYOUTS_FEATURES;
	mSeparateDepthStencilLayoutsFeatures.pNext = mEnabledFeatureChain;
	mSeparateDepthStencilLayoutsFeatures.separateDepthStencilLayouts = VK_TRUE;
	mEnabledFeatureChain = &mSeparateDepthStencilLayoutsFeatures;

	// Vulkan 1.3 requires every device to support these, so they need no probe
	mVulkan13Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
	mVulkan13Features.pNext = mEnabledFeatureChain;
	mVulkan13Features.synchronization2 = VK_TRUE;
	mVulkan13Features.maintenance4 = VK_TRUE;
	mVulkan13Features.shaderDemoteToHelperInvocation = VK_TRUE;
	mEnabledFeatureChain = &mVulkan13Features;

	if(mSupportsBindlessResources)
	{
		mDescriptorIndexingFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES;
		mDescriptorIndexingFeatures.pNext = mEnabledFeatureChain;
		mDescriptorIndexingFeatures.runtimeDescriptorArray = VK_TRUE;
		mDescriptorIndexingFeatures.descriptorBindingPartiallyBound = VK_TRUE;
		mDescriptorIndexingFeatures.descriptorBindingVariableDescriptorCount = VK_TRUE;
		mDescriptorIndexingFeatures.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;
		mDescriptorIndexingFeatures.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
		mDescriptorIndexingFeatures.descriptorBindingUniformTexelBufferUpdateAfterBind = VK_TRUE;
		mDescriptorIndexingFeatures.descriptorBindingStorageBufferUpdateAfterBind = VK_TRUE;
		mDescriptorIndexingFeatures.shaderUniformTexelBufferArrayDynamicIndexing = VK_TRUE;
		mDescriptorIndexingFeatures.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
		mDescriptorIndexingFeatures.shaderUniformTexelBufferArrayNonUniformIndexing = VK_TRUE;
		mDescriptorIndexingFeatures.shaderStorageBufferArrayNonUniformIndexing = VK_TRUE;
		mEnabledFeatureChain = &mDescriptorIndexingFeatures;

		mMutableDescriptorTypeFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT;
		mMutableDescriptorTypeFeatures.pNext = mEnabledFeatureChain;
		mMutableDescriptorTypeFeatures.mutableDescriptorType = VK_TRUE;
		mEnabledFeatureChain = &mMutableDescriptorTypeFeatures;
	}

	if(mSupportsNullDescriptor)
	{
		mRobustness2Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT;
		mRobustness2Features.pNext = mEnabledFeatureChain;
		mRobustness2Features.nullDescriptor = VK_TRUE;
		mEnabledFeatureChain = &mRobustness2Features;
	}

#if B3D_BUILD_TYPE_DEVELOPMENT
	if(mSupportsPipelineExecutableProperties)
	{
		mPipelineExecutableFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR;
		mPipelineExecutableFeatures.pNext = mEnabledFeatureChain;
		mPipelineExecutableFeatures.pipelineExecutableInfo = VK_TRUE;
		mEnabledFeatureChain = &mPipelineExecutableFeatures;
	}
#endif

	if(mIsBufferDeviceAddressEnabled)
	{
		mBufferDeviceAddressFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;
		mBufferDeviceAddressFeatures.pNext = mEnabledFeatureChain;
		mBufferDeviceAddressFeatures.bufferDeviceAddress = VK_TRUE;
		mEnabledFeatureChain = &mBufferDeviceAddressFeatures;
	}

	if(mSupportsAccelerationStructures)
	{
		mAccelerationStructureFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
		mAccelerationStructureFeatures.pNext = mEnabledFeatureChain;
		mAccelerationStructureFeatures.accelerationStructure = VK_TRUE;
		mAccelerationStructureFeatures.descriptorBindingAccelerationStructureUpdateAfterBind = mSupportsAccelerationStructureUpdateAfterBind ? VK_TRUE : VK_FALSE;
		mEnabledFeatureChain = &mAccelerationStructureFeatures;
	}

	if(mSupportsRayQuery)
	{
		mRayQueryFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
		mRayQueryFeatures.pNext = mEnabledFeatureChain;
		mRayQueryFeatures.rayQuery = VK_TRUE;
		mEnabledFeatureChain = &mRayQueryFeatures;
	}

	if(mSupportsRayTracingPipeline)
	{
		mRayTracingPipelineFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR;
		mRayTracingPipelineFeatures.pNext = mEnabledFeatureChain;
		mRayTracingPipelineFeatures.rayTracingPipeline = VK_TRUE;
		mRayTracingPipelineFeatures.rayTraversalPrimitiveCulling = rayTracingPipelineFeatureProbe.rayTraversalPrimitiveCulling;
		mEnabledFeatureChain = &mRayTracingPipelineFeatures;
	}

	if(mSupportsImageViewMinLod)
	{
		mImageViewMinLodFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_VIEW_MIN_LOD_FEATURES_EXT;
		mImageViewMinLodFeatures.pNext = mEnabledFeatureChain;
		mImageViewMinLodFeatures.minLod = VK_TRUE;
		mEnabledFeatureChain = &mImageViewMinLodFeatures;
	}

#ifdef VK_KHR_unified_image_layouts
	if(mSupportsUnifiedImageLayouts)
	{
		mUnifiedImageLayoutsFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR;
		mUnifiedImageLayoutsFeatures.pNext = mEnabledFeatureChain;
		mUnifiedImageLayoutsFeatures.unifiedImageLayouts = VK_TRUE;
		mEnabledFeatureChain = &mUnifiedImageLayoutsFeatures;
	}
#endif
}

void VulkanDeviceFeatures::FillDeviceCreateInformation(VkDeviceCreateInfo& outCreateInformation) const
{
	outCreateInformation.pNext = mEnabledFeatureChain;
	outCreateInformation.pEnabledFeatures = &mFeatures;
	outCreateInformation.enabledExtensionCount = mExtensionCount;
	outCreateInformation.ppEnabledExtensionNames = mExtensions;
}
