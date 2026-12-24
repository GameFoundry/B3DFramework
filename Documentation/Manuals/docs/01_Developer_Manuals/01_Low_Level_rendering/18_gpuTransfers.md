---
title: GPU Transfers
---

The CPU can't always write directly to a texture or a buffer. Its memory might only be accessible to the GPU, or the GPU might still be using it. In those cases the CPU writes the data to a **staging buffer**, which is memory it can always access, and the GPU then copies the data to its destination. We call such a copy a **transfer**.

The framework has three systems that perform transfers. You will rarely use them directly, as other parts of the framework do it for you:

| System | What it does | Who uses it |
|---|---|---|
| [Transfer queue](#transfer-queue) | Performs writes and reads made while rendering. | @b3d::render::GpuBufferUtility and @b3d::render::TextureUtility |
| [Asynchronous uploads](#asynchronous-uploads) | Loads larger amounts of data, without interrupting rendering. | The resource system, when loading textures and meshes |
| [Defragmentation](#defragmentation) | Moves textures and buffers around, so that free memory isn't split up. | The device, every frame, if enabled |

This manual explains what each of them does, and what you need to be aware of when they work on your resources.

# Transfer queue
When you write to a texture or a buffer that the CPU can't access right away, the write becomes a transfer on the device's @b3d::GpuTransferQueue. The next command buffer that uses the resource will see the new data:

~~~~~~~~~~~~~{.cpp}
GpuWorkContext& gpuContext = render::GetRenderer()->GetGpuContext();

// Queues a transfer, if the buffer can't be written directly
render::GpuBufferUtility::Write(buffer, 0, dataSize, data);

// The transfer runs first, if the command buffer uses the buffer
gpuContext.SubmitCommandBuffer(commandBuffer);
~~~~~~~~~~~~~

If no command buffer uses the resource, the transfer runs at the end of the frame. Transfers to the same resource always run in the order you made them.

> Command buffers don't know which [bindless resources](../Low_Level_rendering/bindlessResources) they use. A command buffer with programs that read the bindless heap counts as using all of them, so transfers to such resources run before it. See [writing to bindless resources](../Low_Level_rendering/bindlessResources#writing-to-bindless-resources) for what to be aware of when you write to one more than once.

## Writing to a resource that is already recorded
Transfers are ordered by when a command buffer is submitted, not by when it is recorded. If you record a command buffer that uses a buffer, and write to the buffer before submitting, the command buffer will see the new data. This is usually not what you want, so development builds log a warning.

To keep the order in which you made the calls, provide the command buffer when writing. The copy is then recorded into it, after the commands already in there:

~~~~~~~~~~~~~{.cpp}
// Commands recorded so far see the old data, and those recorded from here on see the new data
render::GpuBufferUtility::Write(buffer, 0, dataSize, data, render::GpuBufferWriteFlag::Normal, commandBuffer);
~~~~~~~~~~~~~

## Using the queue directly
You can also use the transfer queue yourself, for example to generate data straight into a staging buffer instead of copying it there. Retrieve it by calling @b3d::GpuDevice::GetTransferQueue. You can use it from any thread.

Call @b3d::GpuTransferQueue::CreateStagingWriteBuffer to create a @b3d::GpuStagingBuffer. Fill it with data, then pass it to @b3d::GpuTransferQueue::QueueUpload together with the buffer or texture to copy it to. Each staging buffer can only be used once, and its memory is freed automatically once the copy is done.

~~~~~~~~~~~~~{.cpp}
GpuTransferQueue& transferQueue = gpuDevice->GetTransferQueue();

GpuStagingBuffer staging = transferQueue.CreateStagingWriteBuffer(dataSize);
if(render::GpuBufferMappedScope mappedScope = staging.GetBuffer()->Map(GpuMapOption::Write))
	GenerateData(mappedScope.GetMappedMemory());

transferQueue.QueueUpload(std::move(staging), buffer, 0, dataSize);
~~~~~~~~~~~~~

To record the copy into a command buffer instead, call @b3d::GpuTransferQueue::RecordUpload.

@b3d::GpuTransferQueue::QueueRead reads data back from the GPU, without blocking and without a command buffer. The read sees all the transfers queued before it. The returned @b3d::TAsyncOp completes once the GPU has performed the copy.

~~~~~~~~~~~~~{.cpp}
TAsyncOp<TShared<MemoryDataStream>> read = transferQueue.QueueRead(buffer, 0, dataSize);
~~~~~~~~~~~~~

Queued transfers normally run when they're needed. If you want the GPU to start on them earlier, call @b3d::GpuTransferQueue::SubmitQueuedTransfers. It doesn't wait for them to finish.

# Asynchronous uploads
Loading a large texture or mesh through the transfer queue would interrupt rendering. The render thread would have to wait for the file to be read, and the GPU would have to stop drawing to copy the data. @b3d::GpuAsyncUploader reads the file in the background instead, and on devices with a separate queue for copies the GPU keeps rendering while it copies the data.

Textures and meshes with [streaming data](../../User_Manuals/Resources/resourcePackages#streaming-data) are loaded this way by the resource system. If you're writing your own loader you can use the uploader directly, by calling @b3d::GpuDevice::GetAsyncUploader on the render thread.

Add one or more uploads to a @b3d::GpuAsyncUploadBatch. Each upload has a destination and a @b3d::GpuUploadSource, which is either a part of a file or a block of memory. This example fills a buffer from the start of a file:

~~~~~~~~~~~~~{.cpp}
GpuAsyncUploadBatch batch;
batch.AddBufferUpload(buffer, 0, GpuUploadSource(filePath, 0, buffer->GetTotalSize()));

gpuDevice->GetAsyncUploader().QueueBatch(std::move(batch), GpuUploadPriority::Normal, [buffer](Result result)
{
	if(result.IsSuccessful())
		B3D_LOG(Info, LogRenderer, "Uploaded {0} bytes.", buffer->GetTotalSize());
	else
		B3D_LOG(Error, LogRenderer, "Upload failed. {0}", result.GetFullErrorMessage());
});
~~~~~~~~~~~~~

The callback runs on the render thread once the whole batch is done. If it was successful, the GPU can use all of the uploaded data. Until then:
 - Don't change the file or the memory you're uploading from.
 - Don't write to the part of the resource you're uploading to, or use it in any command buffer. This includes reading it through the bindless heap.

You can upload to buffers in `GpuBufferMemory::Device` memory, and to single-sample textures that are only used for sampling. Resources created by a frame graph aren't supported. If the resource is virtual, commit the pages you're uploading to first.

Use @b3d::GpuUploadPriority::High if something is waiting for the data. Such batches start before any waiting batches with normal priority.

## Uploading textures
@b3d::GpuAsyncUploadBatch::AddTextureUpload uploads one or more mip levels of a single texture face. In the file the levels must be stored one after another, starting with the largest, with no padding between rows or levels. @b3d::PixelUtility::GetMipLevelRangeMemorySize returns their total size:

~~~~~~~~~~~~~{.cpp}
TextureCreateInformation createInformation = TextureCreateInformation::Create2D(PF_RGBA8, 1024, 1024);
createInformation.MipMapCount = 4;

const TShared<render::Texture> texture = gpuDevice->CreateTexture(createInformation);

// Upload mip levels 2 to 4 of the first face
const u32 byteCount = PixelUtility::GetMipLevelRangeMemorySize(1024, 1024, 1, PF_RGBA8, 2, 3);

GpuAsyncUploadBatch batch;
batch.AddTextureUpload(texture, 0, 2, 3, PF_RGBA8, GpuUploadSource(filePath, fileOffset, byteCount));

gpuDevice->GetAsyncUploader().QueueBatch(std::move(batch), GpuUploadPriority::Normal, [texture](Result result)
{
	if(result.IsSuccessful())
	{
		// Mip levels 2 to 4 are ready for sampling
	}
});
~~~~~~~~~~~~~

The format you provide is the format of the data in the file. If it's different from the format of the texture the data is converted, unless either of the formats is block-compressed, in which case they must match.

Smaller mip levels are ready for use before the larger ones are loaded. In the example you could bind the texture using `TextureSurface(2, 3)`, which limits sampling to levels 2 to 4, while levels 0 and 1 upload in a second batch. Virtual textures can do this without changing the binding, see [streaming mip levels in](../Low_Level_rendering/textures#streaming-mip-levels-in).

# Defragmentation
As resources get created and destroyed, free GPU memory gets split into many small gaps between the remaining ones. A new resource might then not fit in any of them, even though there is enough free memory in total. **Defragmentation** solves this by moving resources closer together, which joins the gaps into larger ones.

It is performed by @b3d::GpuMemoryDefragmenter and is off by default. You can control it through these config variables:
 - `gpu.Defragmentation` - Turns defragmentation on.
 - `gpu.DefragmentationBytesPerFrame` - Maximum number of bytes to move each frame.
 - `gpu.DefragmentationMovesPerFrame` - Maximum number of resources to move each frame.

Once enabled it needs no help from you. A resource that moves is still the same object with the same bindless index, only the memory behind it is different.

## How resources move
To move a resource, the GPU copies its contents to the new memory. There are two ways this can happen:
 - In the background - The GPU copies the resource while the frame is rendering, and the device starts using the copy at the end of the first frame in which it is ready. If you write to the resource before that, the copy is out of date and the move is cancelled. Buffers that shaders don't write to move this way, and on some devices so do textures only used for sampling.
 - At the end of the frame - The device gives the resource its new memory, and uses the transfer queue to copy the contents. All other resources move this way.

Some resources never move. These are render targets, depth-stencil textures, multisampled textures, resources whose memory you [provided yourself](../Low_Level_rendering/gpuMemory#providing-the-memory), resources created by a frame graph, and everything placed in memory that is always CPU-accessible.

Writes made through @b3d::render::GpuBufferUtility::Write and @b3d::render::TextureUtility::Write always end up in the right memory, and don't wait for a move to finish. Mapping a buffer by calling @b3d::render::GpuBuffer::Map is also safe, but it might have to wait. See [render-thread GpuBuffer](../Low_Level_rendering/gpuBuffers#render-thread-gpubuffer).

## Keeping a resource in place
A texture or a buffer stays in place for as long as you have it mapped. If you're instead storing its native resource, for example to pass it to an external library, you must prevent the resource from moving. Do this by acquiring a @b3d::GpuRelocationLock, through @b3d::render::GpuBuffer::LockRelocation or @b3d::render::Texture::LockRelocation:

~~~~~~~~~~~~~{.cpp}
// Lock first, so that the resource can't move before you retrieve it
GpuRelocationLock lock = buffer->LockRelocation();
IGpuResource* nativeResource = buffer->GetGpuResource();

// ... use the native resource ...

lock.Release();
~~~~~~~~~~~~~

The lock also keeps the resource alive, and prevents discard writes from giving it new memory. It is released when it goes out of scope, or when you call @b3d::GpuRelocationLock::Release. You can acquire and release locks on any thread. A lock doesn't make the GPU wait for anything, so you still need to synchronize access to the resource yourself.

## Statistics
To see what defragmentation is doing, call @b3d::GpuMemoryDefragmenter::GetStatistics:

~~~~~~~~~~~~~{.cpp}
const GpuDefragmentationStatistics& statistics = gpuDevice->GetMemoryDefragmenter().GetStatistics();
B3D_LOG(Info, LogRenderer, "Defragmentation moved {0} resources ({1} bytes) in the last pass.", statistics.LastPassMoveCount, statistics.LastPassMovedByteCount);
~~~~~~~~~~~~~
