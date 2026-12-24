---
title: Textures
---

On the render thread, use @b3d::render::Texture to work with a texture's individual mip levels and array layers. Choose how shaders will use the texture when you create it. You can decide separately whether to allocate memory for the whole texture or commit it a page at a time.

| What you want to do | How to do it |
| --- | --- |
| Read or replace pixels | Use [TextureUtility](#reading-and-writing-texture-data) for a whole mip level of one array layer. |
| Upload unused mip levels while rendering | Use [asynchronous uploads](#asynchronous-uploads) for single-sample, GPU-resident textures created only for sampling. |
| Allocate memory as mip levels stream in | Create a [virtual texture](#virtual-textures) and commit pages before writing them. |
| Write texels from a shader | Create a [load-store texture](#load-store-textures) and bind a storage view. |

# Reading and writing texture data

Use @b3d::render::TextureUtility on the render thread to write, read or clear a subresource. A subresource is one mip level of one array layer. For a cubemap, each face is a layer.

## Writing data

Use @b3d::render::Texture::Create to create a texture on the primary GPU device and upload its first mip level. The texture takes its dimensions and format from the pixels. You can reuse the pixel buffer as soon as the call returns.

~~~~~~~~~~~~~{.cpp}
const TShared<render::Texture> texture = render::Texture::Create(pixelData);
~~~~~~~~~~~~~

Use @b3d::render::TextureUtility::Write to update an existing texture.

~~~~~~~~~~~~~{.cpp}
TShared<render::Texture> texture = ...;
PixelData pixelData = ...;

// Write data to mip level 0, array layer 0
render::TextureUtility::Write(texture, pixelData);

// Write to specific mip level and array layer
render::TextureUtility::Write(texture, pixelData, 2, 0); // mip 2, layer 0

// Record the staging copy into a command buffer of your own
TShared<render::GpuCommandBuffer> commandBuffer = ...;
render::TextureUtility::Write(texture, pixelData, 0, 0, render::TextureWriteFlag::Normal, commandBuffer);
~~~~~~~~~~~~~

If the CPU can access the memory of the texture, and the GPU isn't using it, **TextureUtility::Write()** writes the pixels directly. Otherwise it writes them to a staging buffer, and the GPU copies them to the texture. The copy is recorded into the command buffer you provide. If you don't provide one it goes through the device's [transfer queue](../Low_Level_rendering/gpuTransfers#transfer-queue), and runs before the next command buffer you submit that uses the texture, or at the latest at the end of the frame.

The @b3d::render::TextureWriteFlag flags control behavior when writing to a texture that is in GPU use:
 - @b3d::render::TextureWriteFlag::Normal - Default. The write runs after the GPU work submitted before it. If you have recorded a command buffer that uses the texture, but haven't submitted it yet, see [writing to a resource that is already recorded](../Low_Level_rendering/gpuTransfers#writing-to-a-resource-that-is-already-recorded).
 - @b3d::render::TextureWriteFlag::Discard - Use it when you don't need the previous contents of the texture. If the GPU is using the texture, the write can then go to newly allocated memory, while the GPU keeps using the old memory. This applies to the whole texture, so any mip levels and array layers you don't write are undefined as well. As with [buffers](../Low_Level_rendering/gpuBuffers#gpubufferutility), new memory is not guaranteed.
 - @b3d::render::TextureWriteFlag::NoOverwrite - Allows writing while the GPU is using the texture. The caller is responsible for not overlapping GPU regions and issuing appropriate barriers.

## Reading data

To read pixel data from a texture subresource:

~~~~~~~~~~~~~{.cpp}
TShared<render::Texture> texture = ...;
const TShared<PixelData> destination = texture->GetProperties().AllocBuffer(0, 0);

// Blocking read through the device's transfer queue. It sees the writes queued before it, and waits for the GPU to execute it.
render::TextureUtility::Read(texture, *destination);

// Read from specific mip level and array layer
const TShared<PixelData> mipPixels = texture->GetProperties().AllocBuffer(0, 2);
render::TextureUtility::Read(texture, *mipPixels, 2, 0);
~~~~~~~~~~~~~

For non-blocking reads that integrate with your rendering pipeline:

~~~~~~~~~~~~~{.cpp}
TShared<render::Texture> texture = ...;
TShared<render::GpuCommandBuffer> commandBuffer = ...;

// Queue async read operation
TAsyncOp<TShared<PixelData>> asyncOp = render::TextureUtility::ReadAsync(texture, *commandBuffer, 0, 0);

// ... submit command buffer and continue other work ...

// Later, check if complete and get result
if (asyncOp.HasCompleted())
{
	TShared<PixelData> result = asyncOp.GetReturnValue();
	// Use the pixel data
}
~~~~~~~~~~~~~

## Direct memory mapping

Textures created with @b3d::TextureUsageFlag::StoreOnCPUWithGPUAccess can be accessed by the CPU directly, on devices that support it. Use @b3d::render::Texture::IsMappable to check if a texture can be mapped.

@b3d::render::Texture::Map takes a mip level, array layer, and @b3d::GpuMapOptions, and returns a @b3d::render::GpuTextureMappedScope RAII wrapper. Unlike **GpuBufferMappedScope** which provides a raw `void*`, the texture mapped scope contains a @b3d::PixelData with format, dimensions, and pitch information, enabling format-aware pixel access.

~~~~~~~~~~~~~{.cpp}
TShared<render::Texture> texture = ...; // Must be StoreOnCPUWithGPUAccess

// Map returns RAII scope that auto-flushes on destruction
{
	render::GpuTextureMappedScope scope = texture->Map(0, 0, GpuMapOption::Write);
	if (scope.IsValid())
	{
		PixelData& pixelData = scope.GetPixelData();
		// Write directly to pixelData
		pixelData.SetColorAt(Color::kRed, 0, 0);
	}
} // Automatically flushes when scope exits
~~~~~~~~~~~~~

The texture cannot be moved or given new memory while the scope is open, so close the scope as soon as you are done with it.

Mapping a texture never waits for the GPU, unlike mapping a buffer in **GpuBufferMemory::Device**. Before you map a texture for writing, make sure that the GPU isn't using it. Before you map it for reading, make sure that the GPU isn't writing it. If the GPU is still using the texture in such a way, **Map()** logs an error and returns an empty scope. It doesn't check for writes that are still on the transfer queue, so make sure there are none.

## Flushing and invalidation

For non-coherent memory, render-thread textures provide @b3d::render::Texture::Flush and @b3d::render::Texture::Invalidate to synchronize between CPU and GPU. Unlike buffer flush/invalidate which takes byte offset and size, texture flush/invalidate operates on whole subresources specified by mip level and array layer:
 - @b3d::render::Texture::Flush - Makes CPU writes visible to the GPU.
 - @b3d::render::Texture::Invalidate - Makes GPU writes visible to the CPU. Must be called after issuing execution and memory barriers, before reading GPU-written data.

These are called automatically when using **GpuTextureMappedScope** — Flush on write-mapped scope destruction, Invalidate before read-mapped scope creation.

## Asynchronous uploads

To load mip levels from a file or memory without interrupting rendering, use the @b3d::GpuAsyncUploader. It supports single-sample textures that are only used for sampling. For render targets, depth-stencil textures, load-store textures and textures that can be mapped use [TextureUtility::Write](#writing-data) instead.

See [uploading textures](../Low_Level_rendering/gpuTransfers#uploading-textures) for an example. For a virtual texture, see also [streaming mip levels in](#streaming-mip-levels-in).

## Staging buffers

**TextureUtility::Write()** and **TextureUtility::Read()** create staging buffers for you. You can also create one yourself, for example to write the pixels straight into it.

The pixels in a staging buffer must be in the format and layout the GPU expects. Call @b3d::render::TextureUtility::CreateStagingPixelData to find out what that is. It returns a @b3d::PixelData that has the format, pitch and size of the staging buffer, but no pixels. Then create the buffer and queue the copy through the [transfer queue](../Low_Level_rendering/gpuTransfers#using-the-queue-directly):

~~~~~~~~~~~~~{.cpp}
TShared<render::Texture> texture = ...;
GpuTransferQueue& transferQueue = texture->GetDevice().GetTransferQueue();

// Create a CPU-writable staging buffer for mip level 0, layer 0
TShared<PixelData> layout = render::TextureUtility::CreateStagingPixelData(texture, 0, 0);
GpuStagingBuffer staging = transferQueue.CreateStagingWriteBuffer(layout->GetSize());

// Write data into the staging buffer, then copy it into the texture, either on the transfer queue or in a command buffer
{
	render::GpuBufferMappedScope scope = staging.GetBuffer()->Map(GpuMapOption::Write);
	memcpy(scope.GetMappedMemory(), pixelData, layout->GetSize());
}

transferQueue.QueueUpload(std::move(staging), texture, 0, 0);
~~~~~~~~~~~~~

## Buffer-texture copies

For explicit control over buffer-to-texture transfers, use the command buffer methods:

~~~~~~~~~~~~~{.cpp}
TShared<render::GpuCommandBuffer> commandBuffer = ...;
TShared<render::GpuBuffer> stagingBuffer = ...;
TShared<render::Texture> texture = ...;

// Copy from buffer to texture
commandBuffer->CopyBufferToTexture(stagingBuffer, texture, 0, 0, 0); // buffer offset, mip level, array layer

// Copy from texture to buffer
commandBuffer->CopyTextureToBuffer(texture, stagingBuffer, 0, 0, 0); // mip level, array layer, buffer offset
~~~~~~~~~~~~~

## Clearing textures

To clear all pixels of a texture subresource to a specific color:

~~~~~~~~~~~~~{.cpp}
TShared<render::Texture> texture = ...;

// Clear to black
render::TextureUtility::Clear(texture, Color::kBlack);

// Clear specific mip level and array layer
render::TextureUtility::Clear(texture, Color::kBlue, 2, 0);
~~~~~~~~~~~~~

# Virtual textures

A texture created with @b3d::TextureUsageFlag::Virtual reserves its address range without memory, and gets memory by page through @b3d::GpuDevice::GetPageMappingQueue, passing the texture's @b3d::GpuPageTable returned by @b3d::render::Texture::GetPageTable. Pages are committed, decommitted and flushed the same way as for virtual buffers, see the [virtual buffers](../Low_Level_rendering/gpuBuffers#virtual-buffers) section of the GPU buffers manual. Use virtual textures to stream mip levels: create the texture with its full mip chain, give memory only to the mip levels in use, and limit sampling to them with @b3d::render::Texture::SetResidentMipLevel. The texture keeps its views and bindings as mip levels stream in and out, unlike a texture that is recreated at a new size.

Virtual textures require @b3d::RSC_VIRTUAL_TEXTURES and a format the device supports for virtual textures. Use a single-sample 2D texture, cubemap, array or 3D texture in GPU memory. Create it without initial data, aliasing or transient allocation. The `gpu.VirtualMemory` config variable controls virtual textures and buffers together.

Check the device's @b3d::GpuVirtualMemoryCapabilities for additional requirements.

- 3D textures require `SupportsVolumeTextures`.
- Arrays and cubemaps whose mip chain reaches the mip tail require `SupportsMipmappedTextureArrays`.
- Render targets and depth-stencil textures require `SupportsRenderTargets`.

Virtual textures can have [storage views](#load-store-textures). Only virtual textures used exclusively for sampling qualify for [asynchronous uploads](#asynchronous-uploads).

~~~~~~~~~~~~~{.cpp}
TextureCreateInformation createInformation;
createInformation.Format = PF_BC7;
createInformation.Width = 4096;
createInformation.Height = 4096;
createInformation.MipMapCount = 12;
createInformation.Usage = TextureUsageFlag::Default | TextureUsageFlag::Virtual;

TShared<render::Texture> texture = gpuDevice->CreateTexture(createInformation);

GpuPageMappingQueue& pageMappingQueue = gpuDevice->GetPageMappingQueue();
GpuPageTable& pageTable = *texture->GetPageTable();
const GpuVirtualTextureLayout& layout = *texture->GetVirtualLayout();
~~~~~~~~~~~~~

## Page layout

@b3d::render::Texture::GetVirtualLayout returns the @b3d::GpuVirtualTextureLayout that maps pages to mip levels, array layers and tiles. Each mip level is split into tiles of @b3d::GpuVirtualTextureLayout::GetTileSize texels, one page each. Tiles of 3D textures span several depth slices. Mip levels smaller than a tile, from @b3d::GpuVirtualTextureLayout::GetFirstTailMipLevel on, are packed together into the pages of the mip tail.

Pages are ordered by array layer. Within a layer the tail comes first, followed by the mip levels from the coarsest to the finest, each with its tiles in raster order: by depth, then by row, then by column. A 3D texture has a single array layer, 0. Some devices have a single tail for all array layers (@b3d::GpuVirtualTextureLayout::HasSharedTail), which then comes before the first layer. Use these methods to find the pages to commit:
 - @b3d::GpuVirtualTextureLayout::GetMipLevelPages - Pages of one mip level of one array layer. For a mip level in the tail, the pages of the tail.
 - @b3d::GpuVirtualTextureLayout::GetMipChainPages - Pages of a mip level and all coarser mip levels of one array layer. A shared tail isn't included, unless the mip level is in the tail.
 - @b3d::GpuVirtualTextureLayout::GetTailPages - Pages of the tail of an array layer, or of the shared tail.
 - @b3d::GpuVirtualTextureLayout::GetPageIndex - Page of one tile.

@b3d::GpuVirtualTextureLayout::GetPageRuns splits a range of pages into runs that each cover consecutive tiles of a single mip level, or part of a tail.

## Streaming mip levels in

A new virtual texture starts with its sampling limit at the coarsest level, but even that level has no memory yet. Sampling uncommitted pages returns zero or undefined values depending on @b3d::GpuVirtualMemoryCapabilities::ReadsZeroFromUncommittedPages.

For package data, use [LoadStreamingData](../../User_Manuals/Resources/resourcePackages#streaming-data) with `StreamingDataLoadFlag::StreamIn`. It commits the pages, uploads the supplied levels and changes the sampling limit on success. Use `HasCompleted()` on the returned operation before starting another residency change and check `GetReturnValue().IsSuccessful()` before using the new levels.

For a render-thread upload, call @b3d::render::TextureUtility::TryCommitMipLevels with the texture, the first level and the number of levels to populate on every array layer. It queues the page mappings on the texture's device. Start with a range that includes the coarsest level. Each subsequent range ends just before the finest resident level. For example, on a texture with ten levels, commit levels 2 through 9 with `TextureUtility::TryCommitMipLevels(*texture, 2, 8)`, then levels 0 and 1 with `TextureUtility::TryCommitMipLevels(*texture, 0, 2)` after the first upload succeeds.

Committing memory leaves the sampling limit unchanged. Once the new levels have been written, call @b3d::render::Texture::SetResidentMipLevel. Development builds check that all pages the new limit exposes are committed.

~~~~~~~~~~~~~{.cpp}
// Add the next finer level on every layer.
if(!render::TextureUtility::TryCommitMipLevels(*texture, mipLevel, 1))
	return;

const u32 arrayLayerCount = texture->GetProperties().GetFaceCount();
for(u32 arrayLayer = 0; arrayLayer < arrayLayerCount; arrayLayer++)
	render::TextureUtility::Write(texture, *mipLevelData[arrayLayer], mipLevel, arrayLayer);

texture->SetResidentMipLevel(mipLevel);
~~~~~~~~~~~~~

For a sample-only texture, you can [upload asynchronously](#asynchronous-uploads) instead. Keep the pages mapped through completion. The uploader orders GPU copies after the mappings they need, so you can queue several batches without flushing between them.

~~~~~~~~~~~~~{.cpp}
if(!render::TextureUtility::TryCommitMipLevels(*texture, mipLevel, 1))
	return;

const u32 arrayLayerCount = texture->GetProperties().GetFaceCount();
GpuAsyncUploadBatch batch;
for(u32 arrayLayer = 0; arrayLayer < arrayLayerCount; arrayLayer++)
{
	const TShared<PixelData>& pixels = mipLevelData[arrayLayer];
	GpuUploadSource source(TShared<const void>(pixels, pixels->GetData()), pixels->GetSize());
	batch.AddTextureUpload(texture, arrayLayer, mipLevel, 1, pixels->GetFormat(), std::move(source));
}

texture->GetDevice().GetAsyncUploader().QueueBatch(std::move(batch), GpuUploadPriority::Normal, [texture, mipLevel](Result result)
{
	if(result.IsSuccessful())
		texture->SetResidentMipLevel(mipLevel);
});
~~~~~~~~~~~~~

Mip levels in the tail share their pages. Committing one backs the entire tail, but only the levels you write have valid contents. Keep the sampling limit at the finest level you have populated on every layer.

## What shaders see

The resident mip level clamps the level of detail of sampling: `Sample`, `SampleLevel`, `SampleGrad` and gathers never read a finer mip level. The mip levels, mip count and dimensions that shaders see stay those of the whole texture. Loads of a texel aren't clamped, so shaders that load from a virtual texture must clamp the mip level themselves, for example to a resident mip level passed in a uniform. Storage views address a single mip level and ignore the resident mip level.

Parameter sets bound after @b3d::render::Texture::SetResidentMipLevel sample with the new level. Bindless slots change at the end of the frame. A view with its own mip range (see @b3d::TextureSurface) is clamped to its last mip level if the resident mip level is past it, and development builds log an error when such a view is bound.

## Streaming mip levels out

First raise the minimum mip level that shaders can sample, then decommit pages that no remaining level needs. Both can happen in the same frame: decommitted memory stays mapped until the GPU finishes the frame, so work of the current frame that still samples with the old level, such as through a bindless slot, keeps reading valid data.

~~~~~~~~~~~~~{.cpp}
// Stops sampling mipLevel, which must be finer than the mip tail
texture->SetResidentMipLevel(mipLevel + 1);

for(u32 arrayLayer = 0; arrayLayer < arrayLayerCount; arrayLayer++)
	pageMappingQueue.Decommit(pageTable, layout.GetMipLevelPages(arrayLayer, mipLevel));
~~~~~~~~~~~~~

You can stream the level in again later. If the texture is bindless, start in a later frame: a write in the frame that stopped sampling the level has to wait for the work that may still read it. See [writing to bindless resources](../Low_Level_rendering/bindlessResources#writing-to-bindless-resources).

# Load-store textures

A load-store texture lets a shader read and write individual texels by coordinate. For example, a compute shader can write its output to an HLSL `RWTexture2D` or a GLSL `image2D`. These textures are also called storage textures or unordered-access textures.

Add @b3d::TextureUsageFlag::AllowUnorderedAccessOnTheGPU when creating the texture. Bind one mip level to the shader with @b3d::render::GpuParameterSet::SetStorageTexture.

~~~~~~~~~~~~~{.cpp}
TextureCreateInformation information = TextureCreateInformation::Create2D(PF_RGBA32F, 128, 128);
information.Usage |= TextureUsageFlag::AllowUnorderedAccessOnTheGPU;

TShared<render::Texture> texture = device.CreateTexture(information);
parameterSet->SetStorageTexture("myLoadStoreTex", texture, TextureSurface(0, 1));
~~~~~~~~~~~~~

A storage view accesses texels directly, without filtering or a sampler. For a later pass that needs filtering, bind the texture as a sampled texture after synchronizing the shader writes. See [barriers](../Low_Level_rendering/barriers).

For a virtual load-store texture, commit the pages the shader will access before dispatching it. Storage views ignore the sampling limit. Use [TextureUtility::Write](#writing-data) for CPU uploads to load-store textures.
