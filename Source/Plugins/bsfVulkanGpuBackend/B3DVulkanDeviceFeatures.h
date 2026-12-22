//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DVulkanPrerequisites.h"

namespace b3d
{
	namespace render
	{
		/** @addtogroup Vulkan
		 *  @{
		 */

		/**
		 * Extensions and features of a Vulkan physical device, and the subset the engine enables on its logical device. Logs a fatal error if a
		 * required feature is missing. Non-copyable, as the create information it fills points into it.
		 */
		class VulkanDeviceFeatures
		{
		public:
			explicit VulkanDeviceFeatures(VkPhysicalDevice physicalDevice);

			VulkanDeviceFeatures(const VulkanDeviceFeatures&) = delete;
			VulkanDeviceFeatures& operator=(const VulkanDeviceFeatures&) = delete;

			/**
			 * Sets the enabled extensions, core features and feature chain of @p outCreateInformation. They remain valid while this object
			 * lives.
			 */
			void FillDeviceCreateInformation(VkDeviceCreateInfo& outCreateInformation) const;

			/** Returns a set of properties describing the physical device. */
			const VkPhysicalDeviceProperties& GetPhysicalDeviceProperties() const { return mProperties; }

			/** Returns the core features the physical device supports. All of them are enabled on the logical device. */
			const VkPhysicalDeviceFeatures& GetPhysicalDeviceFeatures() const { return mFeatures; }

			/** Returns true if the device supports the bindless heaps: update-after-bind arrays, with resources of every class in one mutable binding. */
			bool SupportsBindlessResources() const { return mSupportsBindlessResources; }

			/** Returns true if VK_EXT_robustness2 nullDescriptor is enabled. */
			bool SupportsNullDescriptor() const { return mSupportsNullDescriptor; }

			/** Returns true if the bufferDeviceAddress feature is enabled. Acceleration structures need it. */
			bool IsBufferDeviceAddressEnabled() const { return mIsBufferDeviceAddressEnabled; }

			/** Returns true if the accelerationStructure feature is enabled. */
			bool SupportsAccelerationStructures() const { return mSupportsAccelerationStructures; }

			/** Returns true if top level acceleration structures can be written into the bindless heaps after they are bound. */
			bool SupportsAccelerationStructureUpdateAfterBind() const { return mSupportsAccelerationStructureUpdateAfterBind; }

			/** Returns true if the rayQuery feature is enabled. */
			bool SupportsRayQuery() const { return mSupportsRayQuery; }

			/** Returns true if the rayTracingPipeline feature is enabled. */
			bool SupportsRayTracingPipeline() const { return mSupportsRayTracingPipeline; }

			/** Returns true if the minLod feature of VK_EXT_image_view_min_lod is enabled. Virtual textures need it. */
			bool SupportsImageViewMinLod() const { return mSupportsImageViewMinLod; }

			/** Returns true if the unifiedImageLayouts feature is enabled, so accessing an image in the general layout is as fast as in any other layout. */
			bool SupportsUnifiedImageLayouts() const { return mSupportsUnifiedImageLayouts; }

#if B3D_BUILD_TYPE_DEVELOPMENT
			/** Returns true if VK_KHR_pipeline_executable_properties is enabled, for the gpu.DumpPipelineStats occupancy dump. */
			bool SupportsPipelineExecutableProperties() const { return mSupportsPipelineExecutableProperties; }
#endif
#if B3D_PROFILING_ENABLED
			/** Returns true if either calibrated timestamp extension is enabled. */
			bool SupportsCalibratedTimestamps() const { return mUseCalibratedTimestampsKHR || mSupportsCalibratedTimestampsEXT; }

			/** Returns whether the KHR entry points were enabled in preference to EXT. */
			bool UsesCalibratedTimestampsKHR() const { return mUseCalibratedTimestampsKHR; }
#endif

		private:
			VkPhysicalDeviceProperties mProperties;
			VkPhysicalDeviceFeatures mFeatures;
			bool mSupportsBindlessResources = false;
			bool mSupportsNullDescriptor = false;
			bool mIsBufferDeviceAddressEnabled = false;
			bool mSupportsAccelerationStructures = false;
			bool mSupportsAccelerationStructureUpdateAfterBind = false;
			bool mSupportsRayQuery = false;
			bool mSupportsRayTracingPipeline = false;
			bool mSupportsImageViewMinLod = false;
			bool mSupportsUnifiedImageLayouts = false;
#if B3D_PROFILING_ENABLED
			bool mUseCalibratedTimestampsKHR = false;
			bool mSupportsCalibratedTimestampsEXT = false;
#endif
#if B3D_BUILD_TYPE_DEVELOPMENT
			bool mSupportsPipelineExecutableProperties = false;
#endif

			const char* mExtensions[16];
			u32 mExtensionCount = 0;

			/** First structure of the enabled-feature pNext chain, which links the structures below that are enabled. */
			void* mEnabledFeatureChain = nullptr;
			VkPhysicalDeviceTimelineSemaphoreFeatures mTimelineFeatures = {};
			VkPhysicalDeviceSeparateDepthStencilLayoutsFeatures mSeparateDepthStencilLayoutsFeatures = {};
			VkPhysicalDeviceVulkan13Features mVulkan13Features = {};
			VkPhysicalDeviceDescriptorIndexingFeatures mDescriptorIndexingFeatures = {};
			VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT mMutableDescriptorTypeFeatures = {};
			VkPhysicalDeviceRobustness2FeaturesEXT mRobustness2Features = {};
#if B3D_BUILD_TYPE_DEVELOPMENT
			VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR mPipelineExecutableFeatures = {};
#endif
			VkPhysicalDeviceBufferDeviceAddressFeatures mBufferDeviceAddressFeatures = {};
			VkPhysicalDeviceAccelerationStructureFeaturesKHR mAccelerationStructureFeatures = {};
			VkPhysicalDeviceRayQueryFeaturesKHR mRayQueryFeatures = {};
			VkPhysicalDeviceRayTracingPipelineFeaturesKHR mRayTracingPipelineFeatures = {};
			VkPhysicalDeviceImageViewMinLodFeaturesEXT mImageViewMinLodFeatures = {};
#ifdef VK_KHR_unified_image_layouts
			VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR mUnifiedImageLayoutsFeatures = {};
#endif
		};

		/** @} */
	} // namespace render
} // namespace b3d
