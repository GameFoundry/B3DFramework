//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DMetalPrerequisites.h"
#include "Image/B3DPixelData.h"
#include "Utility/B3DCommonTypes.h"
#include "GpuBackend/B3DVertexDescription.h"
#include "GpuBackend/B3DGpuBarriers.h"

namespace b3d
{
	struct GpuBufferInformation;
	struct GpuAccelerationStructureInputs;
	enum class TextureUsageFlag;

	namespace render
	{
		/** @addtogroup MetalGpuBackend
		 *  @{
		 */

		/** Utility helpers for converting engine types to their Metal equivalents. */
		class MetalUtility
		{
		public:
			/** Returns true when the provided engine pixel format has a Metal pixel-format mapping. */
			static bool IsPixelFormatSupported(PixelFormat format);

			/**
			 * Returns @p format if Metal supports it for textures of the provided type and usage, or the closest supported format otherwise.
			 * Depth-stencil textures always get a depth format, and three-component formats expand to a matching four-component format. Anything
			 * else falls back to PF_RGBA8, which can lose range or precision. A warning is logged the first time a format is replaced.
			 *
			 * @param	format	Requested engine pixel format.
			 * @param	type	Type of the texture the format will be used for.
			 * @param	usage	Usage of the texture the format will be used for.
			 */
			static PixelFormat GetClosestSupportedPixelFormat(PixelFormat format, TextureType type, Flags<TextureUsageFlag> usage);

			/**
			 * Returns the number of bytes per row for a single slice of a texture subresource with the
			 * given format and width. Accounts for block-compressed formats.
			 */
			static u32 GetTextureRowPitch(PixelFormat format, u32 width);

			/**
			 * Returns the number of bytes occupied by a full 2D slice of a texture with the given
			 * format and dimensions. For block-compressed formats the height is rounded up to a block.
			 */
			static u32 GetTextureSlicePitch(PixelFormat format, u32 width, u32 height);

			/**
			 * Converts a B3D pixel format to the closest matching MTLPixelFormat.
			 *
			 * @param	format	Engine pixel format.
			 * @param	gamma	If true, the hardware sRGB variant of the format is returned when available.
			 *
			 * @return	Matching MTLPixelFormat, or MTLPixelFormatInvalid if no suitable mapping exists.
			 */
			static MTLPixelFormat GetPixelFormat(PixelFormat format, bool gamma);

			/** Returns true if the Metal pixel format has a depth component. */
			static bool PixelFormatHasDepth(MTLPixelFormat format);

			/** Returns true if the Metal pixel format has a stencil component. */
			static bool PixelFormatHasStencil(MTLPixelFormat format);

			/** Converts an engine texture type to the Metal texture-target enum. */
			static MTLTextureType GetTextureType(TextureType type, u32 sampleCount, u32 arraySliceCount);

			/**
			 * Converts engine pipeline stages to the Metal stages that perform them. Host accesses have no GPU stage. Attachment
			 * accesses, including load and store actions and multisample resolves, belong to the fragment stage.
			 */
			static MTLStages GetStages(GpuStageFlags stages);

			/** Converts an engine filter + address mode bundle to a freshly configured MTLSamplerDescriptor. */
			static MTLSamplerMinMagFilter GetMinMagFilter(FilterOptions filter);

			/** Returns the MSAA mip filter for the given engine filter. */
			static MTLSamplerMipFilter GetMipFilter(FilterOptions filter);

			/** Converts an engine texture addressing mode to its Metal equivalent. */
			static MTLSamplerAddressMode GetAddressMode(TextureAddressingMode mode);

			/** Converts an engine compare function to its Metal equivalent. */
			static MTLCompareFunction GetCompareFunction(CompareFunction func);

			/** Converts an engine blend factor to its Metal equivalent. */
			static MTLBlendFactor GetBlendFactor(BlendFactor factor);

			/** Converts an engine blend operation to its Metal equivalent. */
			static MTLBlendOperation GetBlendOperation(BlendOperation op);

			/** Converts an engine culling mode to its Metal equivalent. */
			static MTLCullMode GetCullMode(CullingMode mode);

			/** Returns the front-face winding order used by Metal given an engine culling mode. */
			static MTLWinding GetFrontFaceWinding(CullingMode mode);

			/** Converts an engine polygon mode to the Metal triangle fill mode. */
			static MTLTriangleFillMode GetFillMode(PolygonMode mode);

			/** Converts an engine stencil operation to its Metal equivalent. */
			static MTLStencilOperation GetStencilOperation(StencilOperation op);

			/** Converts a DrawOperationType to a Metal primitive type used in draw calls. */
			static MTLPrimitiveType GetPrimitiveType(DrawOperationType op);

			/** Converts a DrawOperationType to the Metal primitive topology class used in a pipeline descriptor. */
			static MTLPrimitiveTopologyClass GetPrimitiveTopologyClass(DrawOperationType op);

			/** Converts an engine vertex element type to a Metal vertex attribute format. */
			static MTLVertexFormat GetVertexFormat(VertexElementType type);

			/**
			 * Converts an engine typed-buffer element format to the pixel format of the texture-buffer
			 * view a typed buffer binds through. Returns MTLPixelFormatInvalid for unmappable formats.
			 */
			static MTLPixelFormat GetBufferFormat(GpuBufferFormat format);

			/**
			 * Maps a buffer's engine usage (type + flags) to the MTLStorageMode of its backing memory. Buffers that
			 * GpuBackendUtility::GetBufferPlacement() keeps in unmapped GPU memory, and virtual buffers, are private. Every other buffer,
			 * staging buffers included, is shared, so the CPU accesses it directly.
			 */
			static MTLStorageMode GetBufferStorageMode(const GpuBufferInformation& information);

			/**
			 * Composes the flat @c MTLResourceOptions mask for a resource with the provided storage
			 * mode. CPU cache mode stays at the default. Resources are untracked, as Metal 4 command
			 * buffers perform no hazard tracking.
			 */
			static MTLResourceOptions GetResourceOptions(MTLStorageMode storageMode);

			/** Converts a Tier 2 resource ID into the 64-bit value stored in argument buffers and bindless heaps. */
			static u64 GetArgumentValue(MTLResourceID resourceId);

			/**
			 * Converts @p inputs, which the core validated, into a descriptor that size queries and builds accept. Buffers that don't have
			 * their native buffer yet get empty ranges, which size queries ignore. Returns nil, with the reason logged, if Metal cannot
			 * describe the inputs.
			 *
			 * @param	inputs					Geometry or instances of the acceleration structure.
			 * @param	emptyInstanceBuffer		Any non-empty buffer. Used as the instance buffer of a top level structure without instances
			 *									and without its own instance buffer, since Metal requires one even though it reads none of it.
			 */
			static MTL4AccelerationStructureDescriptor* GetAccelerationStructureDescriptor(const GpuAccelerationStructureInputs& inputs, id<MTLBuffer> emptyInstanceBuffer);
		};

		/** @} */
	} // namespace render
} // namespace b3d
