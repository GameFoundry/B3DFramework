---
title: GPU Buffers
---

GPU buffers allow you to provide data to a **GpuProgram** similar to a texture, but without the size limitations of textures, and with the ability to store complex data types. They are used for everything from vertex and index data to uniform parameters and arbitrary storage. The framework provides two levels of GPU buffer access:
 - @b3d::GpuBuffer - Main-thread type that maintains a CPU-side cache. Writes are synced to the render thread automatically.
 - @b3d::render::GpuBuffer - Render-thread type that represents the actual GPU-side buffer. Provides direct mapped memory access, flushing, and invalidation.

For most use cases you work with the main-thread **GpuBuffer**, which handles synchronization transparently. The render-thread variant is used inside renderer implementations and when working directly with command buffers.

# Creation
To create a **GpuBuffer** you fill out a @b3d::GpuBufferCreateInformation structure and call @b3d::GpuDevice::CreateGpuBuffer. The create information provides factory methods for the different buffer types:

| Factory | Purpose |
|---|---|
| @b3d::GpuBufferCreateInformation::CreateVertex | Vertex buffers |
| @b3d::GpuBufferCreateInformation::CreateIndex | Index buffers |
| @b3d::GpuBufferCreateInformation::CreateUniform | Uniform/constant buffers |
| @b3d::GpuBufferCreateInformation::CreateSimpleStorage | Storage buffers with primitive element format |
| @b3d::GpuBufferCreateInformation::CreateStructuredStorage | Storage buffers with arbitrary element size |
| @b3d::GpuBufferCreateInformation::CreateStagingWrite | CPU-writable staging buffers (copy source) |
| @b3d::GpuBufferCreateInformation::CreateStagingRead | CPU-readable staging buffers (copy destination) |

## Storage buffers
Simple storage buffers contain primitive elements (of **GpuBufferFormat** format), such as floats or ints, each with up to 4 components. In HLSL these buffers are represented using **Buffer** or **RWBuffer** types. In GLSL they are represented using **samplerBuffer** or **imageBuffer** types.

~~~~~~~~~~~~~{.cpp}
// Creates a simple storage buffer with 32 elements, each a 4-component float
GpuBufferCreateInformation createInformation = GpuBufferCreateInformation::CreateSimpleStorage(BF_32X4F, 32);

TShared<render::GpuBuffer> buffer = gpuDevice->CreateGpuBuffer(createInformation);
~~~~~~~~~~~~~

Structured storage buffers contain elements of arbitrary size and are usually used for storing structures of more complex data. In HLSL these buffers are represented using **StructuredBuffer** or **RWStructuredBuffer** types. In GLSL they are represented using the **buffer** block, also known as shared storage buffer object.

~~~~~~~~~~~~~{.cpp}
struct MyData
{
	float a;
	int b;
};

// Creates a structured storage buffer with 32 elements, each with enough size to store the MyData struct
GpuBufferCreateInformation createInformation = GpuBufferCreateInformation::CreateStructuredStorage(sizeof(MyData), 32);

TShared<render::GpuBuffer> buffer = gpuDevice->CreateGpuBuffer(createInformation);
~~~~~~~~~~~~~

Programs can also read and write a structured storage buffer as raw 32-bit words at byte addresses, through the HLSL **ByteAddressBuffer** and **RWByteAddressBuffer** types. Bind the buffer to such a parameter as to any other storage buffer. Only structured storage, vertex and index buffers can be bound this way: binding a simple storage buffer logs an error and leaves the parameter unchanged. Vertex and index buffers can also be read as raw words through the bindless heap, where a `ByteAddressBuffer` is their only view (see the [bindless resources](../Low_Level_rendering/bindlessResources) manual). Hit shaders use this to read the vertices and indices of the triangle a ray hit.

~~~~~~~~~~~~~{.cpp}
// HLSL: ByteAddressBuffer Words;
parameterSet->SetStorageBuffer("Words", buffer);
~~~~~~~~~~~~~

## Memory types
@b3d::GpuBufferMemory picks the memory a buffer is placed in. The device picks the native memory for each type on its hardware. Whatever the memory, the CPU can write and read every buffer through @b3d::render::GpuBufferUtility, which accesses mapped memory directly and copies through staging buffers otherwise.
 - @b3d::GpuBufferMemory::Device - Memory the GPU accesses fastest, supporting every usage. The device maps it where that costs the GPU nothing (Resizable BAR, unified memory the GPU reads at full speed), unless shaders write the buffer. This is the default for every buffer except uniform buffers. Use it for vertex and index buffers, static data and data the GPU writes.
 - @b3d::GpuBufferMemory::Mapped - Mapped write-combined memory: GPU memory where the GPU reads it at full speed, otherwise system memory, which a discrete GPU reads over PCI Express. This is the default for uniform buffers. The main purpose of this type is to avoid a staging buffer copy. Use it for data that the CPU writes often (e.g. every frame) and the GPU reads rarely. Data that is written once by the CPU and then read once by the GPU is a perfect candidate. As soon as the GPU reads the data more than once consider `Device` memory, especially for larger buffers.
 - @b3d::GpuBufferMemory::MappedCached - Mapped memory the CPU caches, so CPU reads are fast. On discrete GPUs this is system memory, which the GPU reaches over PCI Express, so use it for data the CPU reads rather than data shaders read heavily, such as readback buffers.

| Memory | Discrete GPU | Discrete GPU with Resizable BAR | Unified memory, GPU reads mapped memory at full speed | Unified memory, GPU reads mapped memory slower |
|---|---|---|---|---|
| `Device` | GPU memory, unmapped | GPU memory, mapped | mapped | GPU memory, unmapped |
| `Device` with `GpuWrite` | GPU memory, unmapped | GPU memory, unmapped | unmapped | GPU memory, unmapped |
| `Mapped` | system memory, mapped write-combined | GPU memory, mapped write-combined | mapped write-combined | system memory, mapped write-combined |
| `MappedCached` | system memory, mapped CPU-cached | system memory, mapped CPU-cached | mapped CPU-cached | mapped CPU-cached |

Mapped GPU memory is limited: on integrated GPUs the part reserved for the GPU can be as small as 256 MB. Once it is close to full, `Device` buffers fall back to unmapped GPU memory, written and read through staging buffers, and `Mapped` buffers fall back to mapped write-combined system memory, so they stay mapped. With Resizable BAR that only happens once all GPU memory is close to full.

The @b3d::GpuBufferFlag flags describe how the GPU uses a buffer, independently of its memory:
 - @b3d::GpuBufferFlag::None - Shaders only read the buffer. GPU copies can still write it.
 - @b3d::GpuBufferFlag::GpuWrite - Shaders write the buffer (see load-store buffers below). With `Mapped` or `MappedCached`, shaders write the mapped memory directly.
 - @b3d::GpuBufferFlag::Bindless - The buffer is accessed through the bindless heap. Valid for simple storage, structured storage, vertex and index buffers.
 - @b3d::GpuBufferFlag::AccelerationStructureInput - The buffer holds geometry or instances an acceleration structure is built from: the vertices or indices of a geometry, or the instances of a top level structure. Valid for vertex, index and structured storage buffers, on devices with @b3d::RSC_ACCELERATION_STRUCTURES. See the [ray tracing](../Low_Level_rendering/rayTracing) manual.

Only `Device` buffers can be transient.

Two device capabilities describe the memory, for diagnostics:
 - @b3d::RSC_UNIFIED_MEMORY - The GPU and the CPU share one memory, as on integrated GPUs, Apple Silicon and consoles. Parts of it can still differ in speed for the GPU: some integrated GPUs read the part reserved for them faster than the rest of system memory, so the device keeps `Device` buffers unmapped there.
 - @b3d::RSC_RESIZABLE_BAR - The CPU can write all of a discrete GPU's memory, and the device uses that. The `gpu.ResizableBar` config variable turns it off.

## Mapping
@b3d::render::GpuBuffer::Map always succeeds on `Mapped` and `MappedCached` buffers. On `Device` buffers it succeeds only where the device mapped the buffer, and otherwise returns an empty scope, so check it and fall back to @b3d::render::GpuBufferUtility:

~~~~~~~~~~~~~{.cpp}
if(render::GpuBufferMappedScope mappedScope = buffer->Map(GpuMapOption::Write))
	GenerateVertices(mappedScope.GetMappedMemory());
else
	render::GpuBufferUtility::Write(buffer, 0, size, vertices.data());
~~~~~~~~~~~~~

The CPU writes `Device` and `Mapped` buffers through a write-combined mapping, so write them sequentially. Reads through that mapping are allowed but slow: CPU reads of GPU memory cross PCI Express uncached. @b3d::render::GpuBufferUtility::Read reads such buffers in the memory of a discrete GPU through a staging buffer for that reason.

## Reading back
The CPU reads GPU results back in one of three ways:
 - @b3d::render::GpuBufferUtility::Read or @b3d::render::GpuBufferUtility::ReadAsync on a buffer in any memory, which copy through a staging buffer where needed.
 - A GPU copy into a buffer created with @b3d::GpuBufferCreateInformation::CreateStagingRead, mapped once the copy completes.
 - A `MappedCached` buffer, which the GPU writes (a copy, or a shader with `GpuWrite`) and the CPU maps directly. Suits data read back every frame.

## Scratch buffers
Short-lived, single-use buffers (compute scratch, staging) can instead be created through @b3d::GpuWorkContext::CreateScratchGpuBuffer. Such buffers are backed by the work context's scratch (linear) allocator: allocation and free are extremely cheap, but the memory is reclaimed in bulk once the GPU work that used it completes, so the buffer must not be retained past the frame/operation that created it. See the [GPU work context](../Low_Level_rendering/gpuWorkContext) manual for what a work context is and how to obtain one.

~~~~~~~~~~~~~{.cpp}
GpuWorkContext& gpuContext = render::GetRenderer()->GetGpuContext();
TShared<render::GpuBuffer> scratchBuffer = gpuContext.CreateScratchGpuBuffer(GpuBufferCreateInformation::CreateSimpleStorage(BF_32X4F, 32));
~~~~~~~~~~~~~

## Providing the memory
The device allocates the memory of a buffer for you. If you want to decide where that memory comes from, pass a @b3d::GpuAllocation to @b3d::GpuDevice::CreateGpuBuffer. See the [GPU memory](../Low_Level_rendering/gpuMemory) manual.

## Virtual buffers
A buffer created with @b3d::GpuBufferFlag::Virtual reserves its address range without memory, and gets memory by page through @b3d::GpuDevice::GetPageMappingQueue, passing the buffer's @b3d::GpuPageTable returned by @b3d::render::GpuBuffer::GetPageTable. A page is @b3d::kGpuPageSize (64 KiB) bytes, and @b3d::GetGpuPageCount returns the number of pages that hold a size. Use virtual buffers for buffers whose used size changes: create the buffer at the largest size it may need, and give memory only to the pages in use. The buffer keeps its address, its contents and its bindings as it grows or shrinks, unlike a buffer that is recreated at the new size. Textures can be virtual too, see the [virtual textures](../Low_Level_rendering/textures#virtual-textures) section of the textures manual.

Virtual buffers require @b3d::RSC_VIRTUAL_BUFFERS. They must be in `GpuBufferMemory::Device` memory, with a single suballocation and no initial data, and cannot be transient or hold acceleration structures. @b3d::GpuDeviceCapabilities::VirtualMemory holds the limits of virtual resources, such as the total size they may reserve. The `gpu.VirtualMemory` config variable turns virtual buffers off, so devices behave as if the GPU had no support.

~~~~~~~~~~~~~{.cpp}
GpuBufferCreateInformation createInformation = GpuBufferCreateInformation::CreateStructuredStorage(sizeof(MyData), maximumElementCount, GpuBufferFlag::Virtual);
TShared<render::GpuBuffer> buffer = gpuDevice->CreateGpuBuffer(createInformation);

GpuPageMappingQueue& pageMappingQueue = gpuDevice->GetPageMappingQueue();
GpuPageTable& pageTable = *buffer->GetPageTable();
~~~~~~~~~~~~~

GPU work and the CPU may only access pages that have memory. GPU reads of other pages are undefined, and may be fatal, unless @b3d::GpuVirtualMemoryCapabilities::ReadsZeroFromUncommittedPages is set.

### Committing pages
@b3d::GpuPageMappingQueue::TryCommit gives memory from the device's page pool to the pages of a range that have none, and returns false if the pool is out of memory. The contents of the new memory are undefined. The memory is visible to command buffers submitted after the call. Its mappings execute on the GPU ahead of the next submission, which waits for them if it uses the buffer. Commit the pages a frame needs early in the frame, before recording the work that uses them, then call @b3d::GpuPageMappingQueue::Flush once, so the mappings execute while the GPU is still busy with the previous frame. Every flush has a fixed cost, so group the commits under one flush.

~~~~~~~~~~~~~{.cpp}
const u32 usedPageCount = GetGpuPageCount(elementCount * sizeof(MyData));
if(!pageMappingQueue.TryCommit(pageTable, GpuPageRange(0, usedPageCount)))
	B3D_LOG(Warning, LogRenderer, "Out of GPU memory for {0} elements.", elementCount);

pageMappingQueue.Flush();
~~~~~~~~~~~~~

Until the mappings execute, the CPU cannot map the new pages, so @b3d::render::GpuBufferUtility::Write and @b3d::render::GpuBufferUtility::Read go through a staging buffer, after the mappings. @b3d::GpuPageMappingQueue::TryCommitImmediately instead maps the memory before it returns, so the CPU can write mapped pages right away. It is only supported on a limited set of devices (@b3d::GpuVirtualMemoryCapabilities::SupportsImmediateMapping), and it also fails if earlier mappings of the same buffer are still queued. In both cases fall back to `TryCommit`:

~~~~~~~~~~~~~{.cpp}
const GpuPageRange pages(0, usedPageCount);
if(!pageMappingQueue.TryCommitImmediately(pageTable, pages) && !pageMappingQueue.TryCommit(pageTable, pages))
	B3D_LOG(Warning, LogRenderer, "Out of GPU memory for {0} elements.", elementCount);
~~~~~~~~~~~~~

@b3d::GpuPageTable::IsCommitted and @b3d::GpuPageTable::GetCommittedPageCount report which pages have memory.

### Decommitting pages
@b3d::GpuPageMappingQueue::Decommit removes the memory of a range of pages. The memory stays mapped until the GPU finishes the current frame, so work submitted in this frame may still access the pages, and work of later frames must not. Until then, committing the same pages again gives them their old memory back, contents included. After that, the memory goes back to the page pool. Destroying the buffer returns all of its memory the same way.

~~~~~~~~~~~~~{.cpp}
// Shrinks the buffer to the pages that hold elementCount elements
const u32 usedPageCount = GetGpuPageCount(elementCount * sizeof(MyData));
pageMappingQueue.Decommit(pageTable, GpuPageRange(usedPageCount, pageTable.GetPageCount() - usedPageCount));
~~~~~~~~~~~~~

### Explicit memory
@b3d::GpuPageMappingQueue::TryCommit also accepts memory you allocate, as a @b3d::GpuPageAllocation, for example to share memory between virtual resources. Allocate it from the page pool that @b3d::GpuMemoryManager::GetPagePool returns for the buffer's memory type, with @b3d::IGpuPagePool::TryAllocate, which can return several runs of pages. The page table doesn't own the memory. Pages that already have memory, or whose memory removal is still pending, can't be given explicit memory. After decommitting the pages, keep the memory alive until the GPU finishes the frame of the decommit, then return it with @b3d::IGpuPagePool::Free.

~~~~~~~~~~~~~{.cpp}
GpuMemoryManager& memoryManager = gpuDevice->GetMemoryManager();
IGpuPagePool& pagePool = *memoryManager.GetPagePool(memoryManager.GetMemoryRequirements(createInformation).MemoryType);

TInlineArray<GpuPageAllocation, 4> allocations;
if(pagePool.TryAllocate(pageCount, allocations))
{
	u32 pageIndex = firstPageIndex;
	for(const GpuPageAllocation& allocation : allocations)
	{
		pageMappingQueue.TryCommit(pageTable, pageIndex, allocation);
		pageIndex += allocation.Pages.PageCount;
	}
}
~~~~~~~~~~~~~

## Suballocations
Buffers can contain multiple suballocations — logically separate regions within one physical buffer. This is more efficient than creating a separate **GpuBuffer** for each entry, because suballocated buffers can be bound using dynamic offsets on the command buffer. To create a buffer with suballocations, pass a `suballocationCount` when creating a uniform buffer:

~~~~~~~~~~~~~{.cpp}
// Creates a uniform buffer with space for 64 suballocations
GpuBufferCreateInformation createInformation = GpuBufferCreateInformation::CreateUniform(uniformSize, GpuBufferMemory::Mapped, 64);
TShared<render::GpuBuffer> buffer = gpuDevice->CreateGpuBuffer(createInformation);
~~~~~~~~~~~~~

Each suballocation may be larger than the requested size due to GPU alignment requirements (typically 256 bytes for uniform buffers). Use @b3d::render::GpuBuffer::GetSuballocationSize to query the actual aligned size.

A @b3d::render::GpuBufferSuballocation is a lightweight handle referencing a specific suballocation within a buffer. It provides the buffer pointer, the byte offset, and the suballocation size.

To select a suballocation per draw, mark the BSL uniform-buffer declaration with `[dynamicOffset]`, or set `UsesDynamicOffset` on hand-built @b3d::GpuUniformBufferInformation entries. Dynamic offsets are not supported on storage buffers or arrays of buffer resources; arrays of values inside a uniform buffer are allowed.

# Reading and writing

## Main-thread GpuBuffer
The main-thread @b3d::GpuBuffer maintains a CPU-side cache. All reads and writes operate on this cache, and changes are automatically synced to the render proxy:
 - @b3d::GpuBuffer::Write - Copies data from CPU memory into the cache.
 - @b3d::GpuBuffer::WriteTyped - Writes data with proper padding/alignment for GPU types (e.g. pads each row of a 3x3 matrix to 16 bytes).
 - @b3d::GpuBuffer::ZeroOut - Clears a region of the cache.
 - @b3d::GpuBuffer::Read - Reads from the cache. Only reflects CPU-written data, not GPU writes.
 - @b3d::GpuBuffer::Map - Maps a region for direct pointer access. Returns a @b3d::GpuBufferMappedScope RAII wrapper that marks the data dirty on destruction, triggering a sync.

~~~~~~~~~~~~~{.cpp}
TShared<GpuBuffer> buffer = ...;

// Write data directly
MyData data[32];
// ... populate data
buffer->Write(0, sizeof(data), data);

// Or map for direct access
{
	GpuBufferMappedScope mappedScope = buffer->Map(0, sizeof(data), GpuMapOption::Write);
	memcpy(mappedScope.GetMappedMemory(), data, sizeof(data));
} // Automatically marks dirty on scope exit, triggering render proxy sync
~~~~~~~~~~~~~

## Render-thread GpuBuffer
The render-thread @b3d::render::GpuBuffer provides direct access to GPU memory. Unlike the main-thread variant, you must manage flushing and invalidation manually:
 - @b3d::render::GpuBuffer::Write - Writes data directly to mapped GPU memory. Requires the buffer to be mapped (see mapping above).
 - @b3d::render::GpuBuffer::WriteTyped - Writes with padding/alignment for GPU types.
 - @b3d::render::GpuBuffer::ZeroOut - Clears a region of the buffer.
 - @b3d::render::GpuBuffer::Read - Reads directly from mapped GPU memory, which is slow unless the buffer is `MappedCached`. If the GPU wrote to the buffer, you must issue execution and memory barriers, then call @b3d::render::GpuBuffer::Invalidate before reading.
 - @b3d::render::GpuBuffer::IsMappable - Checks whether the buffer has CPU-visible memory without requesting access.
 - @b3d::render::GpuBuffer::WillMapWait - Checks whether mapping the buffer would wait for the GPU. If it would, prefer using @b3d::render::GpuBufferUtility::Write to write via a staging buffer.
 - @b3d::render::GpuBuffer::Flush - Makes CPU writes visible to the GPU. Only needed for non-coherent memory.
 - @b3d::render::GpuBuffer::Invalidate - Makes GPU writes visible to the CPU. Only needed for non-coherent memory.
 - @b3d::render::GpuBuffer::Map - Maps a region and returns a @b3d::render::GpuBufferMappedScope that automatically invalidates on read mappings and flushes on write mappings when the scope exits. The scope is empty if the buffer isn't mapped. While the scope is open the buffer cannot be relocated, so close the scope as soon as you are done with it.

Mapping a buffer in **GpuBufferMemory::Device** waits for transfers queued to it and for GPU work that writes it. If the buffer is being moved by [defragmentation](../Low_Level_rendering/gpuTransfers#defragmentation), a write also waits for the GPU to finish copying it, and cancels the move. You must synchronize with all other GPU work yourself, such as draws that read the buffer.

~~~~~~~~~~~~~{.cpp}
TShared<render::GpuBuffer> buffer = ...;

// Map, write, and auto-flush
{
	render::GpuBufferMappedScope mappedScope = buffer->Map(0, dataSize, GpuMapOption::Write);
	memcpy(mappedScope.GetMappedMemory(), data, dataSize);
} // Automatically flushes on scope exit

// You can also map a suballocation directly
render::GpuBufferSuballocation suballocation = ...;
{
	render::GpuBufferMappedScope mappedScope = suballocation.Map(GpuMapOption::Write);
	memcpy(mappedScope.GetMappedMemory(), data, suballocation.GetSize());
}
~~~~~~~~~~~~~

# GpuBufferUtility
@b3d::render::GpuBufferUtility provides high-level operations that handle staging buffers internally. This is the preferred way to write to and read from GPU-only buffers, as it transparently creates staging buffers and copy commands when needed.
 - @b3d::render::GpuBufferUtility::Write - Writes data into a buffer. If the buffer is not CPU-writable or is currently used by the GPU, it internally creates a staging buffer and copies it into the buffer, through the provided command buffer or, if none is provided, through the device's [transfer queue](../Low_Level_rendering/gpuTransfers#transfer-queue).
 - @b3d::render::GpuBufferUtility::Read - Reads data from a buffer through the transfer queue, staging the copy if the buffer isn't directly readable. Blocks until the GPU has executed the read. Writes queued on the transfer queue run first.
 - @b3d::render::GpuBufferUtility::ReadAsync - Non-blocking read via a command buffer or a frame graph. Returns a @b3d::TAsyncOp that is signaled when the data is ready.

~~~~~~~~~~~~~{.cpp}
TShared<render::GpuBuffer> gpuOnlyBuffer = ...; // In GpuBufferMemory::Device memory, which may not be mapped

// GpuBufferUtility handles staging internally
GpuBufferUtility::Write(gpuOnlyBuffer, 0, dataSize, sourceData);

// Read with blocking. It sees the write above.
Vector<u8> readBack(dataSize);
GpuBufferUtility::Read(gpuOnlyBuffer, 0, dataSize, readBack.data());

// Non-blocking read via command buffer
TAsyncOp<TShared<MemoryDataStream>> asyncRead = GpuBufferUtility::ReadAsync(gpuOnlyBuffer, 0, dataSize, *commandBuffer);
// ... later, when the command buffer completes, the async op is signaled
~~~~~~~~~~~~~

The @b3d::render::GpuBufferWriteFlag flags control behavior when writing to a buffer in GPU use:
 - @b3d::render::GpuBufferWriteFlag::Normal - Default. The write runs after the GPU work submitted before it. If you have recorded a command buffer that uses the buffer, but haven't submitted it yet, see [writing to a resource that is already recorded](../Low_Level_rendering/gpuTransfers#writing-to-a-resource-that-is-already-recorded).
 - @b3d::render::GpuBufferWriteFlag::Discard - Use it when you don't need the previous contents of the buffer. If the GPU is using the buffer, the write can then go to newly allocated memory, while the GPU keeps using the old memory. Anything you don't write is undefined.
 - @b3d::render::GpuBufferWriteFlag::NoOverwrite - Allows writing while the GPU is using the buffer. The caller is responsible for not writing to regions the GPU is operating on.

`Discard` is not a guarantee that the buffer gets new memory. A buffer always keeps its memory if it is bindless, if you have it mapped, if it has a @b3d::GpuRelocationLock, or if you provided its memory yourself. It also keeps it if earlier writes to it are still queued, or if you provide a command buffer. In those cases the write behaves the same as `Normal`.

To load larger amounts of data, such as when reading from a file, use [asynchronous uploads](../Low_Level_rendering/gpuTransfers#asynchronous-uploads) instead. They don't interrupt rendering.

# Binding
Once created, a buffer can be bound to a GPU program through **GpuParameterSet** by calling @b3d::GpuParameterSet::SetStorageBuffer.

~~~~~~~~~~~~~{.cpp}
TShared<render::GpuParameterSet> parameterSet = ...;
parameterSet->SetStorageBuffer("myBuffer", buffer);
~~~~~~~~~~~~~

# Load-store buffers
Same as with textures, buffers can also be used for GPU program load-store operations. You simply need to set the @b3d::GpuBufferFlag::GpuWrite flag in the create information before creating the buffer.

~~~~~~~~~~~~~{.cpp}
GpuBufferCreateInformation createInformation = GpuBufferCreateInformation::CreateStructuredStorage(sizeof(MyData), 32);
createInformation.Flags |= GpuBufferFlag::GpuWrite;

TShared<render::GpuBuffer> buffer = commandBuffer->GetGpuDevice().CreateGpuBuffer(createInformation);
~~~~~~~~~~~~~

After that the buffer can be bound as normal, as shown above. This is different from load-store textures which have a separate set of methods for binding in **GpuParameterSet**.

# Buffer pools
When you need many small buffer allocations of the same type, creating a separate **GpuBuffer** for each is wasteful. Buffer pools suballocate from larger backing buffers, reducing GPU resource overhead. Two pool types are provided:

## TransientGpuBufferPool
> Unrelated to the GPU-only resources described in the [transient resources](../Low_Level_rendering/transientResources) manual.

@b3d::render::TransientGpuBufferPool is a per-frame allocator where suballocations are automatically recycled after all in-flight frames complete (typically 3 frames). No manual release is needed — just call @b3d::render::TransientGpuBufferPool::AdvanceFrame once per frame after submitting all command buffers.

~~~~~~~~~~~~~{.cpp}
TransientGpuBufferPool stagingPool;
stagingPool.Initialize(gpuDevice, GpuBufferCreateInformation::CreateUniform(bufferSize), 256);

// Each frame:
render::GpuBufferSuballocation suballocation = stagingPool.Allocate();
{
	render::GpuBufferMappedScope mappedScope = suballocation.Map(GpuMapOption::Write);
	memcpy(mappedScope.GetMappedMemory(), data, suballocation.GetSize());
}

// At the end of the frame, after submitting command buffers:
stagingPool.AdvanceFrame(); // Recycles allocations from 3 frames ago
~~~~~~~~~~~~~

## GpuBufferPool
@b3d::render::GpuBufferPool is a persistent allocator where allocations must be explicitly released. It supports two lifetime modes:
 - Manual: call @b3d::render::GpuBufferPool::Allocate to get a @b3d::render::GpuBufferSuballocation and @b3d::render::GpuBufferPool::Release when done.
 - Tracked: call @b3d::render::GpuBufferPool::AllocateTracked to get a @b3d::render::TrackedGpuBufferSuballocation that automatically releases when destroyed (RAII).

~~~~~~~~~~~~~{.cpp}
GpuBufferPool uniformPool;
uniformPool.Initialize(gpuDevice, GpuBufferCreateInformation::CreateUniform(bufferSize), 1024);

// Manual lifetime
render::GpuBufferSuballocation suballocation = uniformPool.Allocate();
// ... use suballocation ...
uniformPool.Release(suballocation);

// Or tracked lifetime (auto-releases on destruction)
TUnique<TrackedGpuBufferSuballocation> tracked = uniformPool.AllocateTracked();
// ... use tracked (it inherits from GpuBufferSuballocation) ...
// Released automatically when tracked goes out of scope
~~~~~~~~~~~~~

Both pool types automatically grow by allocating new backing **GpuBuffer** objects when all existing suballocations are in use. Call @b3d::render::GpuBufferPool::Destroy or @b3d::render::TransientGpuBufferPool::Destroy to release all GPU resources when shutting down.
