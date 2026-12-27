//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Utility/B3DModule.h"
#include "Utility/B3DConfigVariable.h"

namespace b3d
{
	class GpuCommandCapture;
	class GpuDevice;

	/** @addtogroup GpuBackend
	 *  @{
	 */

	/** Enables background uploads for supported package resources. */
	extern B3D_EXPORT TConfigVariable<bool> gGpuAsyncUploads;

	/** Soft limit on the combined size of outstanding source regions, in MiB. */
	extern B3D_EXPORT TConfigVariable<u32> gGpuAsyncUploadInFlightMb;

	/**
	 * Prefer using integrated GPU over discrete GPU when both are available. Shared by all backends - each defining its
	 * own copy would register duplicates, and only the first registered copy receives command line/config values.
	 */
	extern B3D_EXPORT TConfigVariable<bool> gGpuPreferIntegrated;

	/** Index of the GPU device to use. If negative, the best device is selected automatically. Shared by all backends. */
	extern B3D_EXPORT TConfigVariable<i32> gGpuPreferredDeviceIndex;

	/** Initial number of slots in the bindless resource heap, including the invalid slot. Clamped to gGpuBindlessResourceMaximumCapacity. Shared by all backends. */
	extern B3D_EXPORT TConfigVariable<u32> gGpuBindlessResourceCapacity;

	/** Number of slots the bindless resource heap may grow to. Clamped to the device limit. */
	extern B3D_EXPORT TConfigVariable<u32> gGpuBindlessResourceMaximumCapacity;

	/** Fraction of the bindless resource heap that must stay free. The heap grows at the end of a frame once fewer slots are free. */
	extern B3D_EXPORT TConfigVariable<float> gGpuBindlessResourceGrowthHeadroom;

	/** Number of slots in the bindless sampler heap, including the invalid slot and the global samplers. Clamped to the device limit. Shared by all backends. */
	extern B3D_EXPORT TConfigVariable<u32> gGpuBindlessSamplerCapacity;

	/**
	 * Fraction of the bindless sampler heap that, once allocated, makes new sampler slot allocations first evict cached samplers that nothing
	 * else references. Shared by all backends.
	 */
	extern B3D_EXPORT TConfigVariable<float> gGpuBindlessSamplerEvictionThreshold;

	/**
	 * Allows devices to report the ray tracing capabilities (RSC_ACCELERATION_STRUCTURES, RSC_RAY_QUERY and RSC_RAY_TRACING_PIPELINE) the
	 * GPU supports. When disabled, devices report none of them, as if the GPU had no ray tracing support. Enabled by default. Shared by all
	 * backends.
	 */
	extern B3D_EXPORT TConfigVariable<bool> gGpuRayTracing;

	/**
	 * Allows devices to report the virtual memory capabilities (RSC_VIRTUAL_BUFFERS and RSC_VIRTUAL_TEXTURES) the GPU supports. When
	 * disabled, devices report none of them, so code that uses virtual resources takes its fallback path. Enabled by default. Shared by all
	 * backends.
	 */
	extern B3D_EXPORT TConfigVariable<bool> gGpuVirtualMemory;

	/**
	 * Allows devices to use Resizable BAR on discrete GPUs (and report RSC_RESIZABLE_BAR), and so to place buffers the CPU writes in GPU
	 * memory. When disabled, devices behave as on GPUs without Resizable BAR. Unified memory is unaffected. Enabled by default. Shared by all
	 * backends.
	 */
	extern B3D_EXPORT TConfigVariable<bool> gGpuResizableBar;

	/**
	 * On unified memory devices, treats the memory the CPU writes directly as if the GPU read it at full speed, even where the GPU reads it
	 * more slowly (AMD integrated GPUs), so buffers in GpuBufferMemory::Device memory are mapped. Meant for testing that path. Disabled by
	 * default. Shared by all backends.
	 */
	extern B3D_EXPORT TConfigVariable<bool> gGpuForceDirectGpuBufferWrites;

#if B3D_BUILD_TYPE_DEVELOPMENT
	/**
	 * When enabled, backends log how long the driver takes to create each compute pipeline. With the driver's shader cache
	 * cleared this is the driver's shader compile time. Development builds only.
	 */
	extern B3D_EXPORT TConfigVariable<bool> gGpuDumpPipelineTimings;
#endif

	/**
	 * Identifier for the HLSL source authored by BSL and consumed directly by the DirectX backends. Also the
	 * common source form that BSL passes are cleaned up into before being cross compiled to the other dialects.
	 */
	inline constexpr const char* kGpuProgramLanguageHlsl = "hlsl";

	/**
	 * Identifier for the HLSL dialect that BSL passes are cross compiled to for the Vulkan backend, which compiles it to
	 * SPIR-V with DXC.
	 */
	inline constexpr const char* kGpuProgramLanguageVksl = "vksl";

	/**
	 * Identifier for native Metal Shading Language source consumed by the Metal backend. BSL passes are cross compiled to
	 * the same HLSL dialect as kGpuProgramLanguageVksl, with the @c METAL preprocessor define, which is translated to MSL
	 * during cross-compilation; low-level rendering code provides MSL source directly.
	 */
	inline constexpr const char* kGpuProgramLanguageMsl = "msl";

	/**
	 * Identifier for the null shading language consumed by the null backend. Produces no actual shader code; used
	 * for headless or testing devices.
	 */
	inline constexpr const char* kGpuProgramLanguageNullsl = "nullsl";

	/**
	 * Provides access to all available GPU devices.
	 *
	 * @note	Thread safe.
	 */
	class GpuBackend : public Module<GpuBackend>
	{
	public:
		~GpuBackend() override = default;

		/** Returns the name of the running backend, which is the name of the plugin providing it (e.g. "bsfVulkanGpuBackend"). */
		virtual const char* GetBackendName() const = 0;

		virtual u32 GetDeviceCount() const = 0;
		virtual TShared<GpuDevice> GetDevice(u32 index) const = 0;

		/************************************************************************/
		/* 								DEBUGGING/PROFILING						*/
		/************************************************************************/

		/** Captures all GPU commands following this point for analysis by an external tool (e.g. RenderDoc or nSight). */
		B3D_EXPORT virtual void StartGPUCommandCapture();

		/** Stops capture started by StartGPUCommandCapture() and makes the captured commands ready for analysis. */
		B3D_EXPORT virtual void StopGPUCommandCapture();

	protected:
		TShared<GpuCommandCapture> mGPUCommandCapture;
	};

	/** @} */
} // namespace b3d
