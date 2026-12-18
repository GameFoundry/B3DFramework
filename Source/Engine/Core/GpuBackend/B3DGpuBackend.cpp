//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DGpuBackend.h"
#include "B3DGpuCommandCapture.h"

namespace b3d
{
	TConfigVariable<bool> gGpuAsyncUploads("gpu.AsyncUploads",
		"Load textures and meshes from packages in the background. Disable to use the ordinary transfer queue.", true, ConfigVariableFlag::ReadOnly);
	TConfigVariable<u32> gGpuAsyncUploadInFlightMb("gpu.AsyncUploadInFlightMb",
		"Maximum MiB of uploads being read or copied at once. An oversized upload runs alone.", 64);
	TConfigVariable<bool> gGpuPreferIntegrated("gpu.PreferIntegrated",
		"Prefer using integrated GPU over discrete GPU when both are available.", false, ConfigVariableFlag::ReadOnly);
	TConfigVariable<i32> gGpuPreferredDeviceIndex("gpu.PreferredDeviceIndex",
		"Specifies the index of the GPU to use. If < 0 is provided, best GPU is selected automatically.", -1,
		ConfigVariableFlag::ReadOnly);
	TConfigVariable<u32> gGpuBindlessResourceCapacity("gpu.BindlessResourceCapacity",
		"Initial number of slots in the bindless resource heap. Clamped to gpu.BindlessResourceMaximumCapacity.", 64 * 1024, ConfigVariableFlag::ReadOnly);
	TConfigVariable<u32> gGpuBindlessResourceMaximumCapacity("gpu.BindlessResourceMaximumCapacity",
		"Number of slots the bindless resource heap may grow to. Clamped to the device limit.", 1024 * 1024, ConfigVariableFlag::ReadOnly);
	TConfigVariable<float> gGpuBindlessResourceGrowthHeadroom("gpu.BindlessResourceGrowthHeadroom",
		"Fraction of the bindless resource heap that must stay free. The heap doubles at the end of a frame once fewer slots are free.", 0.25f);
	TConfigVariable<u32> gGpuBindlessSamplerCapacity("gpu.BindlessSamplerCapacity",
		"Number of slots in the bindless sampler heap. Clamped to the device limit.", 1024, ConfigVariableFlag::ReadOnly);
	TConfigVariable<float> gGpuBindlessSamplerEvictionThreshold("gpu.BindlessSamplerEvictionThreshold",
		"Fraction of the bindless sampler heap that, once allocated, makes new sampler slots first evict cached samplers nothing else references.", 0.9f);
	TConfigVariable<bool> gGpuRayTracing("gpu.RayTracing",
		"Allows devices to report the GPU's ray tracing support. When disabled, devices report none, as if the GPU had none.", true, ConfigVariableFlag::ReadOnly);
	TConfigVariable<bool> gGpuVirtualMemory("gpu.VirtualMemory",
		"Allows devices to report the GPU's virtual buffer and texture support. When disabled, devices report none, so code using virtual "
		"resources takes its fallback path.", true, ConfigVariableFlag::ReadOnly);
	TConfigVariable<bool> gGpuResizableBar("gpu.ResizableBar",
		"Allows discrete GPUs to use Resizable BAR, to place buffers the CPU writes in GPU memory. When disabled, devices behave as on GPUs "
		"without Resizable BAR.", true, ConfigVariableFlag::ReadOnly);
	TConfigVariable<bool> gGpuForceDirectGpuBufferWrites("gpu.ForceDirectGpuBufferWrites",
		"On unified memory devices, maps buffers the CPU writes even where the GPU reads the memory the CPU can see more slowly. For testing.",
		false, ConfigVariableFlag::ReadOnly);

#if B3D_BUILD_TYPE_DEVELOPMENT
	TConfigVariable<bool> gGpuDumpPipelineTimings("gpu.DumpPipelineTimings",
		"Log the driver pipeline-compile time (ms) at compute pipeline creation. Clear the driver shader caches first for "
		"cold (true compile) numbers; a warm cache returns in <1 ms.",
		false, ConfigVariableFlag::ReadOnly);
#endif
} // namespace b3d

using namespace b3d;

void GpuBackend::StartGPUCommandCapture()
{
	if (mGPUCommandCapture)
		mGPUCommandCapture->Start();
}

void GpuBackend::StopGPUCommandCapture()
{
	if (mGPUCommandCapture)
		mGPUCommandCapture->Stop();
}
