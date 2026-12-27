//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "GpuBackend/B3DGpuCommandBuffer.h"
#include "GpuBackend/B3DGpuParameterSet.h"
#include "GpuBackend/B3DGpuProgramParameterDescription.h"
#include <sstream>

namespace b3d
{
	struct RenderTargetClearValues;

	/** @addtogroup GpuBackend
	 *  @{
	 */

	/** Kind of memory a device places a buffer in, picked from its GpuBufferMemory by GpuBackendUtility::GetBufferPlacement(). */
	enum class GpuBufferPlacement
	{
		UnmappedGpu, /**< GPU memory, never mapped. The CPU writes and reads it through staging buffers. */

		/**
		 * GPU memory the CPU writes directly, mapped. The GPU reads it at full speed. Where GPU memory is close to its budget, or the memory
		 * fails to allocate, unmapped GPU memory instead, which the CPU writes and reads through staging buffers.
		 */
		MappedGpuOrUnmapped,

		/**
		 * GPU memory the CPU writes directly, mapped. The GPU reads it at full speed. Where GPU memory is close to its budget, or the memory
		 * fails to allocate, mapped write-combined system memory instead, so the buffer stays mapped.
		 */
		MappedGpuOrSystem,

		/**
		 * System memory the CPU writes directly, mapped write-combined. A discrete GPU reads it over PCI Express, and a unified memory GPU more
		 * slowly than the part of memory reserved for it.
		 */
		MappedSystem,

		MappedCached /**< Mapped memory the CPU caches, so CPU reads are fast. */
	};

	/** Collection of static utility methods shared between GPU backend implementations. */
	class GpuBackendUtility
	{
	public:
		/**
		 * Picks the memory a device places a buffer in. Every backend follows the same rules, so buffers behave the same everywhere. Not
		 * valid for staging buffers, which backends place by their type.
		 *
		 * @param	memory							Memory type the buffer was created with.
		 * @param	flags							How the GPU uses the buffer.
		 * @param	hasFullSpeedMappableGpuMemory	True if the CPU can map the device's GPU memory and the GPU still reads that memory at full speed:
		 *											Resizable BAR on discrete GPUs, unified memory that isn't slower to read where the CPU can see it.
		 */
		B3D_EXPORT static GpuBufferPlacement GetBufferPlacement(GpuBufferMemory memory, GpuBufferFlags flags, bool hasFullSpeedMappableGpuMemory);

		/**
		 * Calculates the size and alignment of a single element within a shader interface block using the std140 layout.
		 *
		 * @param[in]		type		Type of the element. Structs are not supported.
		 * @param[in]		arraySize	Number of array elements of the element (1 if it's not an array).
		 * @param[in, out]	offset		Current location in some parent buffer at which the element should be placed at. If the
		 *								location doesn't match the element's alignment, the value will be modified to a valid
		 *								alignment. In multiples of 4 bytes.
		 * @return						Size of the element, in multiples of 4 bytes.
		 */	
		static u32 CalcStd140MemberSizeAndOffset(GpuDataParameterType type, u32 arraySize, u32& offset)
		{
			const GpuDataParameterTypeInformation& typeInfo = GpuParameterSet::kParamSizes.Lookup[type];
			u32 size = (typeInfo.BaseTypeSize * typeInfo.NumColumns * typeInfo.NumRows) / 4;
			const u32 alignment = typeInfo.Alignment / 4;

			if (alignment > 0)
			{
				const u32 alignOffset = offset % alignment;
				if (alignOffset != 0)
					offset += (alignment - alignOffset);
			}

			if (arraySize > 1)
			{
				// Array elements are always padded and aligned to vec4.
				const u32 sizeRemainder = size % 4;
				if (sizeRemainder != 0)
					size += (4 - sizeRemainder);

				const u32 offsetRemainder = offset % 4;
				if (offsetRemainder != 0)
					offset += (4 - offsetRemainder);
			}

			return size;
		}

		/** Maps resource usage flags to the stages describing on which pipeline stage and how the resource is accessed. */
		B3D_EXPORT static render::GpuStageFlags GetStageFlags(render::GpuResourceUseFlags usage);

		/**
		 * Maps the program stages using a shader binding to the shader stage flags used by resource tracking. Returns
		 * GpuResourceUseFlag::Undefined if @p stages contains no shader stages.
		 */
		B3D_EXPORT static render::GpuResourceUseFlags GetShaderResourceUseFlags(GpuProgramStageBits stages);

		/** Returns the stages that queues of @p queueType can execute. */
		B3D_EXPORT static render::GpuStageFlags GetQueueStageFlags(GpuQueueType queueType);

		/**
		 * Returns true if textures created with @p usage are sampleable only: not render targets, depth-stencil targets, UAVs or
		 * CPU-writable. Backends share such textures between queues.
		 */
		B3D_EXPORT static bool IsSampleableOnly(TextureUsageFlags usage);

		/**
		 * Returns true if textures created with @p usage can be read on several queues at once: they allow concurrent queue reads, or are
		 * sampleable only. Backends create such textures so that no queue owns them. Other textures rest on the graphics queue, and must
		 * be transferred to be accessed on another queue.
		 */
		B3D_EXPORT static bool IsConcurrentlyReadable(TextureUsageFlags usage);

		/** Converts a single GpuStageFlag into a readable string representing the access and stage. */
		B3D_EXPORT static const char* GetAccessStageName(render::GpuStageFlag flag);

		/** Appends every bit set in @p flags to @p output as readable stage names, using "|" as separator. */
		B3D_EXPORT static void GetAccessStageNames(render::GpuStageFlags flags, StringStream& output);

		/** Checks if the two image subresource ranges have any overlapping subresources. */
		B3D_EXPORT static bool RangeOverlaps(const GpuTextureSubresourceRange& a, const GpuTextureSubresourceRange& b);

		/** Checks if the two image subresource ranges cover the same aspects, mip levels and array layers. */
		B3D_EXPORT static bool RangeEquals(const GpuTextureSubresourceRange& a, const GpuTextureSubresourceRange& b);

		/** Returns the smallest range that contains both @p a and @p b, including the aspects of both. */
		B3D_EXPORT static GpuTextureSubresourceRange GetBoundingRange(const GpuTextureSubresourceRange& a, const GpuTextureSubresourceRange& b);

		/** Returns true if @p outer contains every subresource of @p inner. */
		B3D_EXPORT static bool RangeContains(const GpuTextureSubresourceRange& outer, const GpuTextureSubresourceRange& inner);

		/** Returns the aspects of an image with the engine pixel @p format: depth, depth and stencil, or color. */
		B3D_EXPORT static GpuTextureAspectFlags GetFormatAspects(PixelFormat format);

		/** Returns @p range with "remaining" counts resolved and aspects limited to those of @p imageRange, the full range of the image. */
		B3D_EXPORT static GpuTextureSubresourceRange ClampRange(GpuTextureSubresourceRange range, const GpuTextureSubresourceRange& imageRange);

		/**
		 * Returns the subresource range covering the faces and mip levels described by @p surface, over every aspect of
		 * @p imageRange, the full range of the image. A zero face or mip count covers everything from the first face or mip
		 * onward, and explicit counts are clamped to the subresources that remain.
		 */
		B3D_EXPORT static GpuTextureSubresourceRange GetSurfaceRange(const GpuTextureSubresourceRange& imageRange, const TextureSurface& surface);

		/**
		 * Subdivides an image subresource range by cutting it with another range. If the ranges don't overlap, or the
		 * @p cutWith range completely covers the @p toCut range, the original @p toCut range is output.
		 *
		 * @param[in]	toCut		Range to cut.
		 * @param[in]	cutWith		Range to cut with.
		 * @param[out]	output		Pieces of the range that was cut.
		 * @param[out]	numAreas	Number of pieces in the @p output array.
		 */
		B3D_EXPORT static void CutRange(const GpuTextureSubresourceRange& toCut, const GpuTextureSubresourceRange& cutWith, std::array<GpuTextureSubresourceRange, 5>& output, u32& numAreas);

		/** Converts a GpuImageLayout enum value to a readable string representing the layout name. */
		B3D_EXPORT static const char* GetImageLayoutName(render::GpuImageLayout layout);

		/**
		 * Records a copy of a subresource of @p texture into @p stagingBuffer, which the host can read once @p commandBuffer completes. The
		 * subresource and @p stagingBuffer leave their resting states for the copy and return to them.
		 */
		B3D_EXPORT static void CopyToStagingBuffer(render::GpuCommandBuffer& commandBuffer, const TShared<render::Texture>& texture, u32 mipLevel, u32 arrayLayer, const TShared<render::GpuBuffer>& stagingBuffer);

		/**
		 * Records a copy of @p length bytes of @p buffer, starting at @p offset, to the start of @p stagingBuffer, which the host can read
		 * once @p commandBuffer completes. @p buffer and @p stagingBuffer leave their resting states for the copy and return to them.
		 */
		B3D_EXPORT static void CopyToStagingBuffer(render::GpuCommandBuffer& commandBuffer, const TShared<render::GpuBuffer>& buffer, u32 offset, u32 length, const TShared<render::GpuBuffer>& stagingBuffer);

		/**
		 * Records a copy of the back-buffer image a window's surface holds into @p stagingBuffer (see GpuCommandBuffer::CopyWindowToBuffer()),
		 * which the host can read once @p commandBuffer completes. The image and @p stagingBuffer leave their resting states for the copy
		 * and return to them.
		 */
		B3D_EXPORT static void CopyToStagingBuffer(render::GpuCommandBuffer& commandBuffer, const TShared<render::RenderWindow>& window, const TShared<render::GpuBuffer>& stagingBuffer);

		/** Returns the read scope of a non-staging buffer, empty on a transfer-only queue. */
		B3D_EXPORT static render::GpuAccessState GetDeviceBufferRestingState(GpuQueueType queueType);

		/** Returns the resting state of a sample-only texture. A transfer-only queue sets the layout with an empty read scope. */
		B3D_EXPORT static render::GpuAccessState GetSampledTextureRestingState(GpuQueueType queueType);

		/**
		 * Returns the resting state of a buffer on queues of @p queueType. A resource outside of the work that declares its state is at
		 * rest: it may be read in the resting state without a barrier, and whoever writes it brings it back to
		 * rest. Buffers rest readable as vertex, index and indirect arguments, from every shader stage including ray tracing programs, and
		 * as acceleration structure build inputs and deserialization sources. Readback buffers
		 * (GpuBufferType::StagingRead) rest readable by the host, so a barrier that returns one to rest makes the GPU's writes visible
		 * to the host. Upload buffers (GpuBufferType::StagingWrite) rest readable by copies, the only GPU work that reads them.
		 * Non-staging buffers have an empty access scope on transfer-only queues.
		 */
		B3D_EXPORT static render::GpuAccessState GetRestingState(const render::GpuBuffer& buffer, GpuQueueType queueType);

		/**
		 * Returns the resting state of an acceleration structure on queues of @p queueType: readable in the stages
		 * GetAccelerationStructureStageFlags() returns. See GetRestingState(const render::GpuBuffer&, GpuQueueType).
		 */
		B3D_EXPORT static render::GpuAccessState GetRestingState(const render::GpuAccelerationStructure& accelerationStructure, GpuQueueType queueType);

		/**
		 * Returns the resting state of a texture on queues of @p queueType: sampled from every shader stage, including ray tracing
		 * programs, in GpuImageLayout::ShaderReadOnly. Textures that can be render targets, depth-stencil targets or storage textures, which may have
		 * compression metadata, rest with GpuCompressionHint::Compressed: compressed in an encoding sampling can read, without fast-clear
		 * markers. Other textures rest with GpuCompressionHint::Unknown. On transfer-only queues only the layout and compression hint apply. See
		 * GetRestingState(const render::GpuBuffer&, GpuQueueType).
		 */
		B3D_EXPORT static render::GpuAccessState GetRestingState(const render::Texture& texture, GpuQueueType queueType);

		/**
		 * Returns the resting state of the single-bit @p surface of @p target, on queues of @p queueType. A render texture surface rests
		 * like its texture. A window surface can only be accessed as an attachment: its color surface rests as returned by
		 * GetWindowColorRestingState(), and its depth and stencil surfaces in GpuImageLayout::DepthStencilAttachment.
		 */
		B3D_EXPORT static render::GpuAccessState GetRestingState(const render::RenderTarget& target, RenderSurfaceMaskBits surface, GpuQueueType queueType);

		/**
		 * Returns the resting state of the color surface of a window on queues of @p queueType: read and written by color attachments, in
		 * GpuImageLayout::ColorAttachment. Presentation takes the surface out of rest into GpuImageLayout::Present, and the next
		 * submission that uses it brings it back (see IGpuImageResource::RequestRestingTransition()).
		 */
		B3D_EXPORT static render::GpuAccessState GetWindowColorRestingState(GpuQueueType queueType);

		/**
		 * Returns the only stages that can access an acceleration structure: rays traced against it in any shader stage, builds, and
		 * copies and size queries (GpuStageFlag::AllShaderAccelerationStructure, GpuStageFlag::AccelerationStructureBuild and
		 * GpuStageFlag::AccelerationStructureCopy).
		 */
		B3D_EXPORT static render::GpuStageFlags GetAccelerationStructureStageFlags();

		/**
		 * Returns the layout of an attachment during a render pass, given the surfaces of the render pass that are read-only. Explicit
		 * barriers transition attachments to it before the render pass:
		 *  - Color: GpuImageLayout::ColorAttachment, or GpuImageLayout::General if read-only.
		 *  - Depth and stencil: GpuImageLayout::DepthStencilAttachment, GpuImageLayout::DepthReadOnlyStencilAttachment,
		 *    GpuImageLayout::DepthAttachmentStencilReadOnly or GpuImageLayout::DepthStencilReadOnly, depending on which aspects are read-only.
		 */
		B3D_EXPORT static render::GpuImageLayout GetRenderPassAttachmentLayout(RenderSurfaceMaskBits surface, RenderSurfaceMask readOnlyMask);

		/** Finds the attachment among @p attachments overlapping @p range of @p image, or returns null. */
		B3D_EXPORT static const render::GpuRenderPassAttachmentUsage* FindRenderPassAttachment(TArrayView<const render::GpuRenderPassAttachmentUsage> attachments,
			IGpuImageResource* image, const GpuTextureSubresourceRange& range);

		/**
		 * Returns the layout a shader read of the specified image range is performed in, in a render pass with @p attachments. Reads of an
		 * attachment use the attachment's layout, all other reads use @p requestedLayout.
		 */
		B3D_EXPORT static render::GpuImageLayout ResolveShaderImageLayout(TArrayView<const render::GpuRenderPassAttachmentUsage> attachments, IGpuImageResource* image,
			const GpuTextureSubresourceRange& subresourceRange, render::GpuImageLayout requestedLayout);

		/**
		 * Returns the surfaces that a render pass clears when it begins, and writes the values to clear them to into @p clearValues. These
		 * are the surfaces in RenderPassCreateInformation::ClearMask, with the clear values of the render target. If
		 * gGpuPoisonUnloadedAttachments is enabled, development builds also clear every surface the render pass neither loads nor clears:
		 * color to magenta, depth and stencil to 0. Backends load depth and stencil together, so neither is cleared if the pass loads either.
		 * Read-only surfaces are never cleared, and must be loaded.
		 */
		B3D_EXPORT static RenderSurfaceMask GetRenderPassClears(const render::RenderPassCreateInformation& createInformation, RenderTargetClearValues& clearValues);

		/**
		 * Returns the surfaces that development builds clear right before a render pass ends, and writes the values to clear them to into
		 * @p clearValues. If gGpuPoisonUnloadedAttachments is enabled, these are the writable surfaces the render pass does not store (see
		 * RenderPassCreateInformation::StoreMask), cleared like the surfaces of GetRenderPassClears(), so passes that read what an earlier
		 * pass discarded show it on GPUs that keep discarded contents. Returns RT_NONE otherwise.
		 */
		B3D_EXPORT static RenderSurfaceMask GetRenderPassDiscardClears(const render::RenderPassCreateInformation& createInformation, RenderTargetClearValues& clearValues);
	};

	/** @} */
} // namespace b3d
