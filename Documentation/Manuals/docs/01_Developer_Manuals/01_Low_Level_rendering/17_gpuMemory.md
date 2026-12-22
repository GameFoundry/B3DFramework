---
title: GPU Memory
---

Every texture and buffer needs GPU memory. When you create one through @b3d::GpuDevice, the device finds memory for it, and frees that memory once the resource is destroyed and the GPU no longer uses it. For most code this is all you need to know.

This manual explains where that memory comes from, how to provide it yourself, and when it can be used again. It's mainly of interest if you want to decide where your resources are placed, or if you're writing a GPU backend.

# Where memory comes from
Requesting memory from the graphics driver is slow, so the framework requests it in large blocks called **heaps**, and places many resources in each heap. How a resource gets its place in a heap depends on how long you need it for:

| Resource | Memory | How to create it |
|---|---|---|
| Kept until you destroy it | Persistent | @b3d::GpuDevice::CreateTexture and @b3d::GpuDevice::CreateGpuBuffer. This is the default. |
| Buffer needed for a single frame or operation | Scratch | @b3d::GpuWorkContext::CreateScratchGpuBuffer. See [scratch buffers](../Low_Level_rendering/gpuBuffers#scratch-buffers). |
| Used only by the GPU, for a part of a frame | Transient | Through a frame graph. See [transient resources](../Low_Level_rendering/transientResources). |
| Changes in size while it's being used | Pages | See [virtual buffers](../Low_Level_rendering/gpuBuffers#virtual-buffers) and [virtual textures](../Low_Level_rendering/textures#virtual-textures). |

All of this memory is owned by the device's @b3d::GpuMemoryManager, which you can retrieve by calling @b3d::GpuDevice::GetMemoryManager. The rest of this manual is about persistent memory, unless noted otherwise.

# Providing the memory
To choose the memory of a resource yourself, allocate it and pass it as a @b3d::GpuAllocation when creating the resource. Buffers and textures work the same way.

Start by asking the memory manager what the resource needs, by calling @b3d::GpuMemoryManager::GetMemoryRequirements. The returned @b3d::GpuMemoryRequirements holds the size and alignment of the memory, and its @b3d::GpuMemoryType. Devices have several types of memory, for example one that only the GPU can access and another that the CPU can write as well. What each type stands for depends on the GPU backend, so you only ever pass the type back to the memory manager. If @b3d::GpuMemoryType::IsSupported returns false the device cannot create the resource.

Each memory type has its own allocator, returned by @b3d::GpuMemoryManager::GetPersistentAllocator. Use it to allocate the memory:

~~~~~~~~~~~~~{.cpp}
GpuBufferCreateInformation createInformation = GpuBufferCreateInformation::CreateStructuredStorage(sizeof(MyData), 32);

GpuMemoryManager& memoryManager = gpuDevice->GetMemoryManager();
GpuMemoryRequirements requirements = memoryManager.GetMemoryRequirements(createInformation);
IGpuAllocator& allocator = memoryManager.GetPersistentAllocator(requirements.MemoryType);

TShared<render::GpuBuffer> buffer;

GpuAllocation allocation;
if(allocator.TryAllocate(requirements.Size, (u32)requirements.Alignment, allocation))
	buffer = gpuDevice->CreateGpuBuffer(createInformation, allocation);
~~~~~~~~~~~~~

The buffer now owns the memory and frees it when it is destroyed. It also stays in that memory for as long as it exists: discard writes don't give it new memory, and [defragmentation](../Low_Level_rendering/gpuTransfers#defragmentation) doesn't move it.

## Allocation states
The allocation above is an owned one. An allocation is always in one of four states:
 - Owned - Memory is allocated, and the resource takes ownership of it. The resource frees the memory when it is destroyed. This is what a successful @b3d::IGpuAllocator::TryAllocate returns.
 - Pending - Names the allocator to use, but the memory hasn't been allocated yet. The resource allocates the memory from that allocator when it needs it, so it can still move or be given new memory later. Create it by calling @b3d::GpuAllocation::CreatePending. The allocator must be of the memory type the resource needs.
 - Non-owning - Memory is allocated, but the resource never frees it. You are responsible for keeping the memory alive while the resource exists, and for freeing it afterwards. Create it by copying an owned allocation and setting **GpuAllocation::Allocator** of the copy to null.
 - Empty - Refers to no memory. Creating a resource with it fails with an error.

~~~~~~~~~~~~~{.cpp}
// Pending: the buffer allocates its own memory, from the allocator you provide
TShared<render::GpuBuffer> buffer = gpuDevice->CreateGpuBuffer(createInformation, GpuAllocation::CreatePending(allocator));
~~~~~~~~~~~~~

# Freeing memory
The GPU executes commands some time after the CPU records them. If the memory of a resource was given to another resource before those commands execute, they would read or overwrite the wrong data.

Textures and buffers handle this for you. You can release one as soon as you have recorded the last command that uses it, and its memory is freed once the GPU has finished with it.

This isn't the case for memory you free yourself, after using it in a non-owning allocation. When you call @b3d::IGpuAllocator::Free on a persistent allocator, the memory can be used again right away. Only call it once the resource is destroyed and the GPU has finished all the work that used it.

## Completion trackers
Scratch memory holds many small, short-lived buffers, so tracking the use of each one would be wasteful. It is freed in bulk instead. When the allocator is done with a block of memory it stores a **marker**, a number that identifies the current point in time. It uses the block again once a @b3d::IGpuCompletionTracker reports that the GPU has passed that marker.

There are two types of trackers:
 - @b3d::GpuFrameCompletionTracker - Uses the index of the current frame as the marker. The renderer has one, returned by @b3d::render::Renderer::GetFrameCompletionTracker, and moves it to the next frame in @b3d::render::Renderer::EndFrame. A frame is considered complete once **RenderThread::kMaximumFramesInFlight** frames have ended since it began, as the renderer never lets the GPU fall further behind than that.
 - @b3d::GpuFenceCompletionTracker - Used by [work contexts](../Low_Level_rendering/gpuWorkContext) you create yourself, which aren't tied to frames. A marker is complete once the GPU has executed all the work submitted up to that point.

# Allocators
You always work with allocators through the @b3d::IGpuAllocator interface. If you're writing a GPU backend, you can use one of the provided implementations:
 - @b3d::TGpuTlsfAllocator - Used for persistent memory. It can allocate and free memory of any size in any order, and joins neighboring free ranges back together. It creates new heaps when the existing ones are full, and supports defragmentation.
 - @b3d::TGpuLinearAllocator - Used for scratch memory. It places allocations one after another in a page, and reuses the page as a whole. This makes allocating very cheap, but you cannot free a single allocation.

The backend provides a class that creates and destroys native heaps, as described by @b3d::GpuHeapBackend. When creating a @b3d::TGpuTlsfAllocator it also picks a @b3d::GpuAllocatorFreeDeferralMode:
 - @b3d::GpuAllocatorFreeDeferralMode::ResourceLifecycle - Freed memory can be used again right away. Use it if the backend tracks which resources the GPU is using, and only frees memory the GPU has finished with. All of the provided backends do this.
 - @b3d::GpuAllocatorFreeDeferralMode::FrameTracker - Freed memory can be used again once the GPU finishes the current frame, according to a completion tracker. Use it if the backend doesn't track its resources. The backend must call @b3d::IGpuAllocator::ReclaimUnused every frame.
