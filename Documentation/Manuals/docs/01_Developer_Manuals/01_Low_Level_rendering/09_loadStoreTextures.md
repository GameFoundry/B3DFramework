---
title: Textures
---

This manual covers working with textures at the render-thread level, including load-store textures and direct texture data manipulation.

# Load-store textures

We discussed textures in detail previously, but we haven't yet mentioned load-store textures. These are a type of textures that can be used in a GPU program for arbitrary reads and writes. This makes them different from normal textures, which can only be used for reading or as render targets. They are particularily useful for compute programs as they are (together with load-store buffers) the only ways to output data from such programs.

They are also known as unordered-access textures, storage textures or random write textures. In HLSL these textures have a *RW* prefix, e.g. *RWTexture2D*, and in GLSL they have an *image* prefix, e.g. *image2D*.

Creation of a load-store texture is essentially the same as for normal textures, except for the addition of the @b3d::TextureUsageFlag::AllowUnorderedAccessOnTheGPU usage flag.

~~~~~~~~~~~~~{.cpp}
// Creates a 2D load-store texture, 128x128 with a 4-component 32-bit floating point format
TextureCreateInformation createInformation;
createInformation.Type = TEX_TYPE_2D;
createInformation.Width = 128;
createInformation.Height = 128;
createInformation.Format = PF_RGBA32F;
createInformation.Usage = TextureUsageFlag::AllowUnorderedAccessOnTheGPU;

TShared<GpuDevice> gpuDevice = ...;
TShared<Texture> texture = gpuDevice->CreateTexture(createInformation);
~~~~~~~~~~~~~

You can then bind a load-store texture to a GPU program by calling @b3d::render::GpuParameterSet::SetStorageTexture as was described in an earlier chapter.

~~~~~~~~~~~~~{.cpp}
TShared<GpuParameterSet> parameterSet = ...;
TShared<Texture> texture = ...;

TextureSurface surface = TextureSurface::kComplete;
parameterSet->SetStorageTexture("myLoadStoreTex", texture, surface);
~~~~~~~~~~~~~

Load-store textures do not support sampling using sampler states, you can only read-write their pixels directly. They also do not support mip-maps, and if your texture has multiple mip-maps you must provide a @b3d::TextureSurface struct to **render::GpuParameterSet::SetStorageTexture()** in order to specify which mip-level to bind (by default it is the first).

~~~~~~~~~~~~~{.cpp}
TShared<GpuParameterSet> parameterSet = ...;
TShared<Texture> texture = ...;

TextureSurface surface;
surface.MipLevel = 5; // Bind 5th mip-level for load-store operations
parameterSet->SetStorageTexture("myLoadStoreTex", texture, surface);
~~~~~~~~~~~~~

Load-store textures can also be bound as normal textures, for read-only operations like sampling. Note that they cannot be bound for both operations at once. Also note that load-store textures are not supported for 3D textures, and have limited support (depending on the rendering backend) for multisampled surfaces.

# Reading and writing texture data

For reading and writing texture data on the render thread, use the @b3d::render::TextureUtility class which provides static helper methods. The blocking **Write**, **Read** and **Clear** helpers take a @b3d::GpuWorkContext as their first argument, which they use for any internal staging copy; on the render thread obtain it from @b3d::render::Renderer::GetGpuContext (see the [GPU work context](../Low_Level_rendering/gpuWorkContext) manual).

## Writing data

To write pixel data to a texture subresource:

~~~~~~~~~~~~~{.cpp}
TShared<render::Texture> texture = ...;
PixelData pixelData = ...;

// Write data to mip level 0, array layer 0
render::TextureUtility::Write(texture, pixelData);

// Write to specific mip level and array layer
render::TextureUtility::Write(texture, pixelData, 2, 0); // mip 2, layer 0

// Record the staging copy into a command buffer of your own
TShared<GpuCommandBuffer> commandBuffer = ...;
render::TextureUtility::Write(texture, pixelData, 0, 0, TextureWriteFlag::Normal, commandBuffer);
~~~~~~~~~~~~~

**TextureUtility::Write()** automatically chooses the optimal path:
- For directly mappable textures (StoreOnCPUWithGPUAccess with LINEAR tiling): Uses **Map()** + **BulkPixelConversion**
- For non-mappable textures: Uses staging buffer + **CopyBufferToTexture**, recorded into the provided command buffer or, if none is provided, queued on the device's @b3d::GpuTransferQueue. A queued copy runs before the first submitted command buffer that uses the texture after the write, and at the latest at the end of the frame. See the [GPU buffers](../Low_Level_rendering/gpuBuffers) manual for how the transfer queue orders writes.

The @b3d::render::TextureWriteFlag flags control behavior when writing to a texture that is in GPU use:
 - @b3d::render::TextureWriteFlag::Normal - Default. The write runs after the GPU work submitted before it. If a recorded command buffer that isn't submitted yet uses the subresource, that command buffer sees the written contents instead of the ones it was recorded after, and a warning is logged. Provide an explicit command buffer, or use `Discard`, to avoid that.
 - @b3d::render::TextureWriteFlag::Discard - Internally allocates new memory for the subresource, leaving old memory for the GPU to finish with. Anything not written by the caller is undefined.
 - @b3d::render::TextureWriteFlag::NoOverwrite - Allows writing while the GPU is using the texture. The caller is responsible for not overlapping GPU regions and issuing appropriate barriers.

## Reading data

To read pixel data from a texture subresource:

~~~~~~~~~~~~~{.cpp}
TShared<render::Texture> texture = ...;
PixelData destination = texture->GetProperties().AllocBuffer(0, 0);

// Blocking read through the device's transfer queue. It sees the writes queued before it, and waits for the GPU to execute it.
render::TextureUtility::Read(texture, destination);

// Read from specific mip level and array layer
render::TextureUtility::Read(texture, destination, 2, 0); // mip 2, layer 0
~~~~~~~~~~~~~

For non-blocking reads that integrate with your rendering pipeline:

~~~~~~~~~~~~~{.cpp}
TShared<render::Texture> texture = ...;
TShared<GpuCommandBuffer> commandBuffer = ...;

// Queue async read operation
TAsyncOp<TShared<PixelData>> asyncOp = render::TextureUtility::ReadAsync(texture, *commandBuffer, 0, 0);

// ... submit command buffer and continue other work ...

// Later, check if complete and get result
if (asyncOp.HasCompleted())
{
	TShared<PixelData> result = asyncOp.GetResult();
	// Use the pixel data
}
~~~~~~~~~~~~~

## Direct memory mapping

For textures that support direct mapping (StoreOnCPUWithGPUAccess textures with LINEAR tiling), you can use @b3d::render::Texture::Map for direct CPU access. The **Map()** method takes a mip level, array layer, and @b3d::GpuMapOptions, and returns a @b3d::render::GpuTextureMappedScope RAII wrapper. Unlike **GpuBufferMappedScope** which provides a raw `void*`, the texture mapped scope contains a @b3d::PixelData with format, dimensions, and pitch information, enabling format-aware pixel access.

~~~~~~~~~~~~~{.cpp}
TShared<render::Texture> texture = ...; // Must be StoreOnCPUWithGPUAccess

// Map returns RAII scope that auto-flushes on destruction
{
	render::GpuTextureMappedScope scope = texture->Map(0, 0, GpuMapOption::Write);
	if (scope.IsValid())
	{
		PixelData& pixelData = scope.GetPixelData();
		// Write directly to pixelData
		pixelData.SetColorAt(0, 0, Color::kRed);
	}
} // Automatically flushes when scope exits
~~~~~~~~~~~~~

You can also access the raw persistently-mapped memory pointer via @b3d::render::Texture::GetMappedMemory, which returns `nullptr` if the texture is not mappable.

## Flushing and invalidation

For non-coherent memory, render-thread textures provide @b3d::render::Texture::Flush and @b3d::render::Texture::Invalidate to synchronize between CPU and GPU. Unlike buffer flush/invalidate which takes byte offset and size, texture flush/invalidate operates on whole subresources specified by mip level and array layer:
 - @b3d::render::Texture::Flush - Makes CPU writes visible to the GPU.
 - @b3d::render::Texture::Invalidate - Makes GPU writes visible to the CPU. Must be called after issuing execution and memory barriers, before reading GPU-written data.

These are called automatically when using **GpuTextureMappedScope** — Flush on write-mapped scope destruction, Invalidate before read-mapped scope creation.

## Staging buffers

@b3d::render::TextureUtility::CreateStagingPixelData returns a @b3d::PixelData without a buffer, laid out as a staging buffer holding one texture subresource: in the texture's supported format, with the pitch @b3d::render::Texture::GetStagingBufferPitchForSubresource returns. Its size is the size of that staging buffer. Create the staging buffer itself (a @b3d::render::GpuBuffer, not a staging texture) through the device's transfer queue, with @b3d::GpuTransferQueue::CreateStagingWriteBuffer for uploads or @b3d::GpuTransferQueue::CreateStagingReadBuffer for reads. Staging buffers are single-use: their memory is reclaimed in bulk once the copies are done. This is what **TextureUtility::Write** and **TextureUtility::Read** do internally, and it can also be used directly for explicit buffer-to-texture copies:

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
TShared<GpuCommandBuffer> commandBuffer = ...;
TShared<GpuBuffer> stagingBuffer = ...;
TShared<render::Texture> texture = ...;

// Copy from buffer to texture
commandBuffer->CopyBufferToTexture(stagingBuffer, texture, 0, 0, 0); // buffer offset, face, mip

// Copy from texture to buffer
commandBuffer->CopyTextureToBuffer(texture, stagingBuffer, 0, 0, 0); // face, mip, buffer offset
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

Virtual textures require @b3d::RSC_VIRTUAL_TEXTURES. They must be single sample 2D textures or cubemaps, optionally arrays, or 3D textures, in a format the device supports for virtual textures, stored on the GPU and created without initial data. They cannot be render targets, depth-stencil textures, transient or aliased. They can be sampled, written by copies and uploads, written through storage views, and bound as bindless resources. 3D textures also require @b3d::GpuVirtualMemoryCapabilities::SupportsVolumeTextures. Arrays and cubemaps whose mip chain reaches the mip tail (see below) also require @b3d::GpuVirtualMemoryCapabilities::SupportsMipmappedTextureArrays. Creation logs an error and returns null for textures that don't meet these requirements. The `gpu.VirtualMemory` config variable turns virtual textures off, together with virtual buffers. Without virtual textures, stream mip levels by recreating a regular texture with the new mip count and copying the mip levels it keeps.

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
A new virtual texture has no memory, and starts sampling at its coarsest mip level. Until its pages are committed and written, sampling it reads zero or undefined values, depending on the device (@b3d::GpuVirtualMemoryCapabilities::ReadsZeroFromUncommittedPages). Stream mip levels in from the coarsest one: commit the pages of the mip level in every array layer, upload its contents, then make it resident with @b3d::render::Texture::SetResidentMipLevel. Every page of the resident mip level and of the coarser ones must be committed, which development builds check. Development builds also check that writes and copies target committed pages, and skip the write otherwise.

~~~~~~~~~~~~~{.cpp}
// Makes mipLevel resident, once the coarser mip levels are
const u32 arrayLayerCount = texture->GetProperties().GetFaceCount();
for(u32 arrayLayer = 0; arrayLayer < arrayLayerCount; arrayLayer++)
{
	if(!pageMappingQueue.TryCommit(pageTable, layout.GetMipLevelPages(arrayLayer, mipLevel)))
		B3D_LOG(Warning, LogRenderer, "Out of GPU memory for mip level {0}.", mipLevel);
}

pageMappingQueue.Flush();

for(u32 arrayLayer = 0; arrayLayer < arrayLayerCount; arrayLayer++)
	render::TextureUtility::Write(texture, *mipLevelData[arrayLayer], mipLevel, arrayLayer);

texture->SetResidentMipLevel(mipLevel);
~~~~~~~~~~~~~

Mip levels in the tail share their pages, so committing one of them commits all of them. Upload every mip level of the tail before making any of them resident.

## What shaders see
The resident mip level clamps the level of detail of sampling: `Sample`, `SampleLevel`, `SampleGrad` and gathers never read a finer mip level. The mip levels, mip count and dimensions that shaders see stay those of the whole texture. Loads of a texel aren't clamped, so shaders that load from a virtual texture must clamp the mip level themselves, for example to a resident mip level passed in a uniform. Storage views address a single mip level and ignore the resident mip level.

Parameter sets bound after @b3d::render::Texture::SetResidentMipLevel sample with the new level. Bindless slots change at the end of the frame. A view with its own mip range (see @b3d::TextureSurface) is clamped to its last mip level if the resident mip level is past it, and development builds log an error when such a view is bound.

## Streaming mip levels out
Lower the resident mip level first, then decommit the pages of the mip levels it no longer samples. Both can happen in the same frame: decommitted memory stays mapped until the GPU finishes the frame, so work of the current frame that still samples with the old level, such as through a bindless slot, keeps reading valid data.

~~~~~~~~~~~~~{.cpp}
// Stops sampling mipLevel, which must be finer than the mip tail
texture->SetResidentMipLevel(mipLevel + 1);

for(u32 arrayLayer = 0; arrayLayer < arrayLayerCount; arrayLayer++)
	pageMappingQueue.Decommit(pageTable, layout.GetMipLevelPages(arrayLayer, mipLevel));
~~~~~~~~~~~~~
