---
title: Profiling
---

The framework lets you measure how long your code takes to run on the CPU and GPU and how much memory your application uses. Each named measurement of an operation is called a **sample**. You can record these samples together with memory usage and log messages in a **trace**, either on the machine running the application or on a separate host.

# CPU scopes

Suppose you want to measure how much time you spend updating particles each frame. Include `Profiling/B3DProfilerCPU.h` and create a @b3d::CpuProfilingScope at the start of your update function.

~~~~~~~~~~~~~{.cpp}
void UpdateParticles()
{
	const CpuProfilingScope sample("Update particles");

	SimulateParticles();
	SortParticles();
}
~~~~~~~~~~~~~

The sample starts when you construct the scope and ends when the object is destroyed, including on an early return. To measure only part of a function, enclose the scope and the code you want to measure in braces. The name must remain valid until the sample ends.

While tracing, each call to **UpdateParticles()** produces a CPU sample named **Update particles**. It records the elapsed time on the calling thread, including any time spent waiting, and the number of allocations and frees on that thread.

The framework automatically profiles the main and render threads each frame under the names **Main** and **Render**. A CPU scope only records a sample on a thread being profiled.

On a worker thread of your own, call `GetProfilerCPU().BeginThread("Particle job")` before creating any scopes and `GetProfilerCPU().EndThread()` after they have all ended. To associate a job with the frame that queued it, call `GetProfilerCPU().GetFrame()` on the submitting thread and pass that value to the worker as the second argument to @b3d::ProfilerCPU::BeginThread.

# GPU scopes

When you issue a draw call, the CPU records commands that the GPU executes asynchronously. A CPU scope around the draw call measures the time spent recording it. To measure how long the GPU takes to draw the particles, use @b3d::GpuProfilingScope from `Profiling/B3DProfilerGPU.h`.

The frame graph automatically profiles each pass. To measure an individual draw, create a scope using the command buffer from your raster pass callback. The following example assumes you have already bound the pipeline and buffers.

~~~~~~~~~~~~~{.cpp}
{
	auto& commandBuffer = passContext.GetCommandBuffer();
	const GpuProfilingScope sample(commandBuffer, "Draw particles");
	commandBuffer.DrawIndexed(0, indexCount, 0, vertexCount, 1, 0);
}
~~~~~~~~~~~~~

If you record a command buffer yourself, call @b3d::render::GpuCommandBuffer::BeginProfiling once before the first scope and @b3d::render::GpuCommandBuffer::EndProfiling after the last scope ends. The name you pass to **BeginProfiling()** identifies the group of samples in the trace. Keep both ends of a scope inside the same render pass or both outside a pass.

The results become available once the GPU has executed the commands. Devices without timestamp query support omit GPU samples. See [GPU profiling](../../Developer_Manuals/Low_Level_rendering/gpuProfiling) for details on retrieving results directly from the framework.

# Tracing to a file

Run a development build of your application with `--trace-file` followed by the path to the output file. For example, run the following command from the **LowLevelRendering** example's executable directory.

~~~text
.\LowLevelRendering.exe --trace-file=run.jsonl --exit-after-n-frames=100 --headless --unattended
~~~

This records 100 frames without opening a window. For an interactive capture, pass just `--trace-file=run.jsonl` and close the application normally when you are finished. The application replaces any existing file at that path.

## File structure

The trace uses JSON Lines. Each line is a separate UTF-8 JSON object describing one event. Open `run.jsonl` and search for `"name":"Box"` to find the samples for the pass that draws the box. Here is a CPU sample from one run.

~~~json
{"version":1,"timestampNs":822618328669100,"thread":3,"frame":1,"type":"cpu","name":"Box","depth":2,"durationNs":430300,"allocations":27,"frees":5,"counterTicks":0}
~~~

In frame 1 the **Box** pass took 430,300 nanoseconds, or 0.4303 ms, to record on thread 3. In your own application, search for the names you supplied to the scopes, such as **Update particles** or **Draw particles**.

Every event has a format `version` (currently 1), a `type`, a process-local timestamp in nanoseconds (`timestampNs`), a `thread` identifier and a `frame` number. Frame zero indicates startup or an event without an associated frame. The remaining fields depend on the event type.

| Type | Contents |
| --- | --- |
| `cpu` | The sample's `name`, `depth`, elapsed time in `durationNs`, `allocations`, `frees` and `counterTicks`. The timestamp marks the start of the sample. |
| `gpu` | The command buffer profiling name and a `samples` array. Each sample contains a name, `durationNs`, device timestamps (`beginTicks` and `endTicks`), calibrated times when available (`beginNs` and `endNs`), render counters such as `draws` and `vertices`, and a `children` array. |
| `memory` | A snapshot of memory usage in bytes, described below. |
| `log` | The log `message`, `category`, numeric `verbosity` and wall clock time in `unixSeconds`. |

## Showing CPU and GPU work on a timeline

The framework pairs CPU and GPU clock readings so it can express GPU execution times in the same nanoseconds as the CPU trace. On platforms where the clocks can drift apart, it refreshes this calibration periodically. To display both tracks, choose one time origin for the entire capture and subtract it from each of the following times. Keep the timestamps as 64-bit integers until after subtraction to avoid losing precision.

| Track | Start | End |
| --- | --- | --- |
| CPU | `timestampNs` | `timestampNs + durationNs` |
| GPU | `beginNs` | `endNs` |

Use the times on each GPU sample, including entries in `children`. The outer GPU event's `timestampNs` marks when the CPU finished recording the command buffer. The GPU may execute it later, and results can arrive several frames out of order.

The calibrated times are estimates. Their accuracy depends on how closely the device can sample the two clocks. When calibration is unavailable, the framework omits `beginNs` and `endNs`. You can still display the duration, but the raw device ticks alone cannot position the sample on the CPU timeline.

# Tracing to a host

When running on a remote machine or a console, you can send the trace over TCP to your development PC. Start the supplied receiver on the PC first. From the engine root, run the following command, replacing `192.168.1.20` with the PC's IPv4 address.

~~~text
python Framework/Scripts/B3DReceiveTrace.py --bind 192.168.1.20 --port 19800 --output live.jsonl
~~~

Launch your application on the target with the same address and port.

~~~text
--trace-host=192.168.1.20 --trace-port=19800
~~~

The receiver accepts one connection and writes the same JSON Lines format to `live.jsonl`. Choose a new file name for each run, as the receiver refuses to overwrite an existing file. If both programs run on the same machine, omit `--bind` and `--trace-host` to use `127.0.0.1`.

You can also specify `--trace-file` to keep a local copy. If the network connection fails, local recording continues. Use a trusted development network. The connection is unencrypted and unauthenticated, and the trace can contain application data.

# Profiling memory usage

Use a CPU sample's `allocations` and `frees` to find code that frequently allocates temporary storage. For example, if **Update particles** allocates and frees an array every frame, try reusing the array and compare the counts and elapsed time.

To see how many bytes the application holds, look for `memory` events. The framework records one at the start of the first frame while tracing and roughly once a second thereafter. You can also query these values directly in your application.

| Field | What it measures | Framework query |
| --- | --- | --- |
| `allocatorBytes` | Live engine heap storage across all threads, including alignment overhead and blocks held by pools and frame allocators. | `MemoryCounter::GetAllocatedBytes()` |
| `residentBytes` | Physical memory used by the process, as reported by the platform. | @b3d::Platform::GetProcessMemoryUsage |
| `gpuMemoryBytes` | Memory usage reported by the primary GPU's backend. | @b3d::GpuMemoryManager::GetDeviceMemoryUsage |

The platform and GPU queries return an empty optional when a measurement is unavailable. The corresponding field is then absent from the trace. Compare each value separately over time. The same allocation can contribute to several values, particularly on platforms where the CPU and GPU share memory.

# Explicit and precise CPU samples

If a measurement needs to start and end at points that don't correspond to a C++ scope, use @b3d::GetProfilerCPU() to control the boundaries explicitly. @b3d::ProfilerCPU::BeginSample and @b3d::ProfilerCPU::EndSample record the same measurements as **CpuProfilingScope**.

~~~~~~~~~~~~~{.cpp}
#if B3D_PROFILING_ENABLED
GetProfilerCPU().BeginSample("Sort particles");
#endif

SortParticles();

#if B3D_PROFILING_ENABLED
GetProfilerCPU().EndSample("Sort particles");
#endif
~~~~~~~~~~~~~

Use the same name on both calls and make sure every execution path ends the sample on the thread that started it.

For a **precise sample**, replace both calls with @b3d::ProfilerCPU::BeginSamplePrecise and @b3d::ProfilerCPU::EndSamplePrecise. In addition to elapsed time and allocation counts, the profiler records the difference between two hardware timer readings in `counterTicks`. Ordinary samples leave this field at zero. The counter frequency is platform dependent and the counter can advance while the thread is descheduled.

# Profiling overhead

Each CPU sample takes time to read the timers and record the result. Precise samples require additional hardware counter reads. When profiling a loop that updates thousands of particles, start with a single scope around the loop. Measuring each iteration separately can significantly increase the time spent in the loop and the size of the trace.

Each GPU scope writes two timestamps. To record when earlier commands finish, the GPU may have to wait for work that would normally overlap. Start with one scope around an entire pass. If you need more detail, add scopes inside that pass and compare the total pass time before and after the change. A large increase can mean the measurements themselves are slowing the pass down.

Without a trace destination or an in-process consumer, the framework skips CPU timing and periodic memory snapshots. Shipping builds compile out CPU and GPU profiling, trace recording and the trace command-line options. You can leave both scope types in your code. Guard direct calls to **GetProfilerCPU()** and **MemoryCounter** with `#if B3D_PROFILING_ENABLED`.
