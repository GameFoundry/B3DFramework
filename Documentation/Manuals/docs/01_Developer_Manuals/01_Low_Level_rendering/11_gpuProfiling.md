---
title: GPU profiling
---

GPU operations cannot be profiled using the CPU profiler as they are executed asynchronously. This means when you call a method that executes on the GPU (such as those on **GpuCommandBuffer**, as well as GPU resource read/write operations) it will return almost immediately, meaning the timing information reported by the CPU profiler will not be representative of the time it actually took to execute the operation.

Therefore GPU profiling is instead handled by @b3d::GpuProfiler, globally accessible from @b3d::GetGpuProfiler. It allows you to track execution times of GPU operations, as well as other helpful information.

# Sampling

Call @b3d::render::GpuCommandBuffer::BeginProfiling once before recording samples on a command buffer. Pair it with @b3d::render::GpuCommandBuffer::EndProfiling after the last sample ends. The frame graph already does this for each submission.

Use @b3d::GpuProfilingScope around the commands you want to measure. The scope ends at the closing brace, including on early return. If the sample starts inside a render pass, end it inside the same pass. If it starts outside a pass, end it outside a pass.

~~~~~~~~~~~~~{.cpp}
TShared<GpuCommandBuffer> commandBuffer = commandBufferPool->FindOrCreate(GpuCommandBufferCreateInformation::Create("MyCommandBuffer"));

commandBuffer->BeginProfiling("MyProfilingScope");
{
	const GpuProfilingScope sample(*commandBuffer, "DrawSample");
	commandBuffer->DrawIndexed(0, indexCount, 0, vertexCount);
}
commandBuffer->EndProfiling();
~~~~~~~~~~~~~

For explicit boundaries, use @b3d::GpuCommandBufferProfiler::BeginSample and @b3d::GpuCommandBufferProfiler::EndSample on the profiler returned by BeginProfiling. Guard direct profiler access and result queries with `B3D_PROFILING_ENABLED` and check for a null profiler before using it.

Each sample includes elapsed GPU time and counters such as draw calls, vertices and primitives.

# Reporting

After you call **GpuCommandBuffer::EndProfiling()**, the profiler automatically submits the results for resolution. The profiling results will be generated once the command buffer has finished executing on the GPU. Since GPU execution is asynchronous, the results might not be available immediately. You can retrieve the results by calling @b3d::GpuProfiler::GetResults with the profiling scope name you provided to **BeginProfiling()**. If results are available, this method returns a @b3d::GpuProfilerResults structure. If no results are available yet, it returns an empty optional.

~~~~~~~~~~~~~{.cpp}
#if B3D_PROFILING_ENABLED
TOptional<GpuProfilerResults> results = GetGpuProfiler().GetResults("MyProfilingScope");

if(results.has_value())
{
	for(const GpuProfilerSample& sample : results->Samples)
	{
		B3D_LOG(Verbose, LogUncategorized, "Sample {0} took {1}ms to execute {2} draw calls.", sample.Name, sample.TimeMs, sample.DrawCallCount);
	}
}
#endif
~~~~~~~~~~~~~

Retrieving the results removes them from the profiler. Each **GetResults()** call returns the latest available results for the specified profiling scope. If you don't retrieve results for multiple frames, the system will start discarding the oldest results.

The [profiling stream](../../User_Manuals/Utilities/profiling) independently receives each resolved command buffer during capture, including older submissions with the same scope name. Calling **GetResults()** leaves trace delivery intact. Use **TimeMs** for elapsed time. During a trace, **BeginNs** and **EndNs** give the GPU execution interval on the CPU trace clock when calibration is available. The command buffer event's timestamp records when the CPU finished recording commands.
