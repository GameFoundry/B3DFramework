//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DD3D12Prerequisites.h"
#include "B3DD3D12GpuMemoryManager.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuDeviceCapabilities.h"
#include "GpuBackend/B3DGpuBackend.h"

#if B3D_BUILD_TYPE_DEVELOPMENT
#include <atomic>
#include <thread>
#endif

namespace b3d
{
	class D3D12GpuBackend;

	namespace render
	{
		/** @addtogroup D3D12GpuBackend
		 *  @{
		 */

		/** Represents a single GPU device usable by DirectX 12. */
		class D3D12GpuDevice : public GpuDevice, private IGpuSubmitThreadBackend
		{
		public:
			static constexpr const char* kGpuProgramLanguageName = kGpuProgramLanguageHlsl;

			/** Creates a D3D12 device for @p adapter. */
			D3D12GpuDevice(IDXGIAdapter4* adapter);
			~D3D12GpuDevice() override;

			/**
			 * @name GpuDevice Interface
			 * @{
			 */

			bool IsInitialized() const override { return true; }
			bool Initialize() override { return true; } // Initialized on construction

			const GpuDeviceCapabilities& GetCapabilities() const override { return mCapabilities; }
			const VideoModeInfo& GetVideoModeInfo() const override { return *mVideoModeInfo; }

			bool IsGpuProgramLanguageSupported(const StringView& language) const override { return language == kGpuProgramLanguageName; }

			u32 GetQueueCount(GpuQueueType type) const override { return (u32)mQueueInfos[(u32)type].Queues.size(); }
			TShared<GpuQueue> GetQueue(GpuQueueType type, u32 index) const override;
			void WaitUntilIdle() override;
			void BeginFrame() override;

			TShared<GpuCommandBufferPool> CreateGpuCommandBufferPool(const GpuCommandBufferPoolCreateInformation& createInformation) override;
			TShared<GpuQueryPool> CreateQueryPool(const GpuQueryPoolCreateInformation& createInformation) override;
			TShared<EventQuery> CreateEventQuery() override;
			TShared<GpuProgram> CreateGpuProgram(const GpuProgramCreateInformation& createInformation, GpuObjectCreateFlags flags = GpuObjectCreateFlag::None) override;
			TShared<GpuGraphicsPipelineState> CreateGpuGraphicsPipelineState(const GpuGraphicsPipelineStateCreateInformation& createInformation, GpuObjectCreateFlags flags = GpuObjectCreateFlag::None) override;
			TShared<GpuComputePipelineState> CreateGpuComputePipelineState(const GpuComputePipelineStateCreateInformation& createInformation, GpuObjectCreateFlags flags = GpuObjectCreateFlag::None) override;
			TShared<GpuPipelineParameterLayout> CreateGpuPipelineParameterLayout(const GpuPipelineParameterLayoutCreateInformation& createInformation) override;
			TShared<GpuPipelineParameterSetLayout> CreateGpuPipelineParameterSetLayout(const GpuProgramParameterDescription& parameterDescription, const TShared<GpuResourceTableLayout>& resourceTableLayout, u32 tableIndex) override;
			u32 GetParameterSlot(ShaderRegisterClass registerClass, u32 registerIndex) const override;
			TUnique<GpuParameterSetPool> CreateParameterSetPool(const GpuParameterSetPoolCreateInformation& createInformation) override;
			TShared<GpuTimelineFence> CreateTimelineFence() override;
			bool GetAccelerationStructureSizes(const GpuAccelerationStructureInputs& inputs, GpuAccelerationStructureSizes& outSizes) const override;
			bool WriteRayTracingInstances(TArrayView<const GpuRayTracingInstance> instances, void* destination) const override;
			bool WriteAccelerationStructureReferences(TArrayView<const render::GpuAccelerationStructure* const> bottomLevels, void* destination) const override;
			bool GetSerializedAccelerationStructureInformation(TArrayView<const u8> data, GpuSerializedAccelerationStructureInformation& outInformation) const override;

			void ConvertProjectionMatrix(const Matrix4& input, Matrix4& outMatrix) override;
			GpuUniformBufferInformation GenerateUniformBufferInformation(const String& name, TArray<GpuUniformBufferMemberInformation>& inOutUniforms) override;
			float ConvertTimestampToMilliseconds(u64 timestamp) override;
#if B3D_PROFILING_ENABLED
			TOptional<GpuClockCalibration> GetClockCalibration(GpuQueueType queueType) const override;
#endif

			/** @} */

			/** Returns the D3D12 device object. */
			ID3D12Device* GetD3D12Device() const { return mDevice.Get(); }

			/** Returns the interface used for enhanced-layout resource creation. */
			ID3D12Device10* GetD3D12Device10() const { return mEnhancedDevice.Get(); }

			/** Returns true if the device is the primary GPU. */
			bool IsPrimary() const { return mIsPrimary; }

			/** Returns the adapter of the device. */
			IDXGIAdapter4* GetDXGIAdapter() const { return mAdapter.Get(); }

			/** Returns the descriptor manager that can be used for allocating descriptors. */
			D3D12DescriptorManager& GetDescriptorManager() const { return *mDescriptorManager; }

			/** Returns a manager that owns the lifetime of manager-allocated D3D12 GPU resources. */
			D3D12ResourceManager& GetResourceManager() const { return *mResourceManager; }

			/** Returns the manager that owns the device's GPU memory. */
			D3D12GpuMemoryManager& GetMemoryManager() const { return static_cast<D3D12GpuMemoryManager&>(*mMemoryManager); }

			/**
			 * Drains any warnings/errors stored in the D3D12 debug layer's info queue into the engine log. No-op
			 * when the debug layer is disabled. Thread safe (the info queue is internally synchronized).
			 */
			void LogDebugLayerMessages();

			/**
			 * Logs DRED (Device Removed Extended Data) auto-breadcrumbs after a device removal: which command list
			 * hung, at which command, plus a page-fault GPU VA when one was recorded. Requires DRED to have been
			 * enabled before device creation.
			 */
			void LogDeviceRemovalBreadcrumbs();

			/** Returns the GPU timestamp frequency for this device. */
			u64 GetTimestampFrequency() const { return mTimestampFrequency; }

		private:
			friend class b3d::D3D12GpuBackend;

			/**
			 * @name IGpuSubmitThreadBackend implementation
			 * @{
			 */

			void ExecuteSubmit(GpuQueue& queue, const TShared<GpuCommandBuffer>& commandBuffer, const GpuQueueFenceValues& queueWaits,
				TArrayView<const GpuTimelineFenceAndValue> waitFences, TArrayView<const GpuTimelineFenceAndValue> signalFences) override;
			void RefreshCompletionState(GpuQueue& queue, bool forceWait, u64 lastFenceValue) override;
			u64 GetLastSubmittedFenceValue(const GpuQueue& queue) const override;
			u64 GetNextSubmitFenceValue(const GpuQueue& queue) const override;
			void ExecuteWaitUntilIdle() override;
			void ExecuteWaitUntilIdle(GpuQueue& queue) override;
			void ExecuteWaitUntilSubmission(GpuQueue& queue, u64 fenceValue) override;

			/** @} */

			TShared<SamplerState> CreateSamplerState(const SamplerStateCreateInformation& createInformation, GpuObjectCreateFlags flags = GpuObjectCreateFlag::None) override;
			TShared<Texture> CreateTextureInternal(const TextureCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags) override;
			TShared<GpuBuffer> CreateGpuBufferInternal(const GpuBufferCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags) override;
			TShared<GpuAccelerationStructure> CreateGpuAccelerationStructureInternal(const GpuAccelerationStructureCreateInformation& createInformation) override;
			TShared<GpuRayTracingPipelineState> CreateGpuRayTracingPipelineStateInternal(const GpuRayTracingPipelineStateCreateInformation& createInformation, GpuObjectCreateFlags flags) override;
			TShared<GpuShaderBindingTable> CreateGpuShaderBindingTableInternal(const GpuShaderBindingTableCreateInformation& createInformation) override;
			GpuVertexInput* CreateVertexInput(u32 id, const GpuVertexInputLayout& layout) override;

			/** Initializes the capabilities of the device. */
			void InitializeCapabilities();

			/** Marks the device as a primary device. */
			void SetIsPrimary() { mIsPrimary = true; }

			ComPtr<ID3D12Device> mDevice;
			ComPtr<ID3D12Device10> mEnhancedDevice;
			ComPtr<IDXGIAdapter4> mAdapter;
			bool mIsPrimary = false;
			bool mSupportsBindlessResources = false;
			D3D12_TILED_RESOURCES_TIER mTiledResourcesTier = D3D12_TILED_RESOURCES_TIER_NOT_SUPPORTED;

			D3D12DescriptorManager* mDescriptorManager = nullptr;
			D3D12ResourceManager* mResourceManager = nullptr;

			/** Copy queue that executes page mappings (see D3D12GpuPageMappingQueue), outside the engine's queues. Null without RSC_VIRTUAL_BUFFERS. */
			ComPtr<ID3D12CommandQueue> mPageMappingCommandQueue;

			u64 mTimestampFrequency = 0;
			bool mLoggedDeviceRemoval = false; /**< Ensures DRED breadcrumbs are logged only once per removal. */

#if B3D_BUILD_TYPE_DEVELOPMENT
			std::thread mDeviceRemovalWatchdog; /**< Polls for device removal and dumps the DRED breadcrumbs. */
			std::atomic<bool> mWatchdogShouldExit{false};
#endif

			/** Contains data about a set of queues of a specific type. */
			struct QueueInfo
			{
				Vector<TShared<D3D12GpuQueue>> Queues; /**< Queues exposed for one queue type. */
			};

			QueueInfo mQueueInfos[GQT_COUNT];
			GpuDeviceCapabilities mCapabilities;
			TShared<VideoModeInfo> mVideoModeInfo;

		};

		/** @} */
	} // namespace render
} // namespace b3d
