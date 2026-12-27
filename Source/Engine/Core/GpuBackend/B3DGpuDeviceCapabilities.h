//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "GpuBackend/B3DGpuProgram.h"
#include "Resources/B3DStreamingDataFormat.h"

#include <cstdint>
#include <sstream>
#define CAPS_CATEGORY_SIZE INT64_C(8)
#define BS_CAPS_BITSHIFT (INT64_C(64) - CAPS_CATEGORY_SIZE)
#define CAPS_CATEGORY_MASK (((INT64_C(1) << CAPS_CATEGORY_SIZE) - INT64_C(1)) << BS_CAPS_BITSHIFT)
#define BS_CAPS_VALUE(cat, val) ((cat << BS_CAPS_BITSHIFT) | (INT64_C(1) << val))

#define B3D_MAX_BOUND_VERTEX_BUFFERS 16

namespace b3d
{
	/** @addtogroup GpuBackend
	 *  @{
	 */

	/** Categories of render API capabilities. */
	enum GpuCapabilityCategory : u64
	{
		CAPS_CATEGORY_COMMON = 0,
		CAPS_CATEGORY_GL = 1,
		CAPS_CATEGORY_D3D11 = 2,
		CAPS_CATEGORY_VULKAN = 3,
		CAPS_CATEGORY_COUNT = 32 /**< Maximum number of categories. */
	};

	/** Enum describing the different hardware capabilities we can check for. */
	enum GpuCapabilityBits : u64
	{
		/** Supports compressed textures in the BC formats. */
		RSC_TEXTURE_COMPRESSION_BC = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 0),
		/** Supports compressed textures in the ETC2 and EAC format. */
		RSC_TEXTURE_COMPRESSION_ETC2 = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 1),
		/** Supports compressed textures in the ASTC format. */
		RSC_TEXTURE_COMPRESSION_ASTC = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 2),
		/** Supports GPU geometry programs. */
		RSC_GEOMETRY_PROGRAM = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 3),
		/** Supports GPU tessellation programs. */
		RSC_TESSELLATION_PROGRAM = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 4),
		/** Supports GPU compute programs. */
		RSC_COMPUTE_PROGRAM = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 5),
		/** Supports load-store (unordered access) writes to textures/buffers in GPU programs. */
		RSC_LOAD_STORE = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 6),
		/** Supports load-store (unordered access) writes to textures with multiple samples. */
		RSC_LOAD_STORE_MSAA = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 7),
		/**
		 * Supports views that allow a sub-set of a texture to be bound to a GPU program. (i.e. specific mip level or mip
		 * range, and/or specific array slice or array slice range)
		 */
		RSC_TEXTURE_VIEWS = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 8),
		/** GPU programs are allowed to cache their bytecode for faster compilation. */
		RSC_BYTECODE_CACHING = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 9),
		/** Supports rendering to multiple layers of a render texture at once. */
		RSC_RENDER_TARGET_LAYERS = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 10),
		/** Has native support for command buffers that can be populated from secondary threads. */
		RSC_MULTI_THREADED_CB = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 11),
		/** Supports GPU timer queries for measuring elapsed time of GPU work. */
		RSC_TIMER_QUERIES = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 12),
		/** Supports wave-level GPU program operations. */
		RSC_WAVE_OPERATIONS = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 13),
		/** Supports bindless resources: GPU programs can read resources and samplers through ResourceDescriptorHeap and SamplerDescriptorHeap. */
		RSC_BINDLESS_RESOURCES = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 14),
		/** Builds acceleration structures and traces rays against them, inline (RSC_RAY_QUERY), through ray tracing pipelines (RSC_RAY_TRACING_PIPELINE) or both. */
		RSC_ACCELERATION_STRUCTURES = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 15),
		/** Supports inline ray tracing (RayTraceClosest and RayTraceAny) in GPU programs of any type. */
		RSC_RAY_QUERY = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 16),
		/** Supports ray tracing programs (GPT_RAY_GENERATION_PROGRAM to GPT_CALLABLE_PROGRAM) and the pipelines that run them. */
		RSC_RAY_TRACING_PIPELINE = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 17),
		/**
		 * The GPU and the CPU share one memory, as on integrated GPUs, Apple Silicon and consoles, so data the CPU writes needs no copy into GPU
		 * memory. Parts of that memory can still differ in speed for the GPU: some integrated GPUs read the part reserved for them faster than
		 * the rest of system memory.
		 */
		RSC_UNIFIED_MEMORY = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 18),
		/**
		 * A discrete GPU whose whole memory the CPU can write directly (Resizable BAR), and that the device uses to place buffers the CPU
		 * writes in GPU memory. CPU writes cross PCI Express, and CPU reads are slow. Never set on unified memory devices.
		 */
		RSC_RESIZABLE_BAR = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 19),
		/** Creates buffers with GpuBufferFlag::Virtual, whose memory is mapped by page. See GpuDeviceCapabilities::VirtualMemory for the limits. */
		RSC_VIRTUAL_BUFFERS = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 20),
		/** Creates textures with TextureUsageFlag::Virtual, whose memory is mapped by page. See GpuDeviceCapabilities::VirtualMemory for the limits. */
		RSC_VIRTUAL_TEXTURES = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 21),
		/**
		 * Any queue can copy from a sampleable-only texture (see GpuBackendUtility::IsSampleableOnly()) at rest while other queues sample it, unless
		 * the texture has a depth format. The texture stays at rest throughout, so the copy needs no layout transition.
		 */
		RSC_CONCURRENT_SAMPLED_TEXTURE_COPIES = BS_CAPS_VALUE(CAPS_CATEGORY_COMMON, 22),

		/**
		 * Depth-stencil images must not use split barriers on one queue. 
		 * TODO: This is a temporary workaround as Vulkan sync validation reports a false hazard for their layout transitions in vkCmdWaitEvents2.
		 */
		RSC_NO_DEPTH_STENCIL_SPLIT_BARRIERS = BS_CAPS_VALUE(CAPS_CATEGORY_VULKAN, 0),
	};

	/** Conventions used for a specific render backend. */
	struct B3D_EXPORT GpuBackendConventions
	{
		enum class Axis : u8
		{
			Up,
			Down
		};

		enum class MatrixOrder : u8
		{
			ColumnMajor,
			RowMajor
		};

		/** Determines the direction of the Y axis in UV (texture mapping) space. */
		Axis UvYAxis = Axis::Down;

		/** Determines the direction of the Y axis in normalized device coordinate (NDC) space. */
		Axis NdcYAxis = Axis::Up;

		/** Determines the order in which matrices are laid out in GPU programs. */
		MatrixOrder MatrixOrder = MatrixOrder::RowMajor;
	};

	/** Holds data about render system driver version. */
	struct B3D_EXPORT GpuDriverVersion
	{
		GpuDriverVersion() = default;

		/**	Returns the driver version as a single string. */
		String ToString() const
		{
			StringStream str;
			str << Major << "." << Minor << "." << Release << "." << Build;
			return str.str();
		}

		/** Parses a string in the major.minor.release.build format and stores the version numbers. */
		void FromString(const String& versionString)
		{
			Vector<b3d::String> tokens = StringUtility::Split(versionString, ".");
			if(!tokens.empty())
			{
				Major = ParseI32(tokens[0]);
				if(tokens.size() > 1)
					Minor = ParseI32(tokens[1]);
				if(tokens.size() > 2)
					Release = ParseI32(tokens[2]);
				if(tokens.size() > 3)
					Build = ParseI32(tokens[3]);
			}
		}

		i32 Major = 0;
		i32 Minor = 0;
		i32 Release = 0;
		i32 Build = 0;
	};

	/**
	 * Limits and layout requirements of ray tracing. Values that describe ray tracing pipelines and their shader tables are zero on
	 * devices without RSC_RAY_TRACING_PIPELINE, and the remaining values are zero on devices without RSC_ACCELERATION_STRUCTURES.
	 */
	struct B3D_EXPORT GpuRayTracingCapabilities
	{
		/**
		 * Size in bytes of the handle that identifies a ray tracing program group in a shader table record. Zero if the device's shader
		 * binding tables don't hold such handles (see GpuShaderBindingTableIdentifierLayout), as do the next three values.
		 */
		u32 ShaderGroupHandleSize = 0;

		/** Alignment in bytes of each record in a shader table whose records are group handles. */
		u32 ShaderRecordAlignment = 0;

		/** Alignment in bytes of the start of each shader table whose records are group handles. */
		u32 ShaderTableAlignment = 0;

		/** Maximum distance in bytes between consecutive records of a shader table whose records are group handles. */
		u32 MaximumShaderRecordStride = 0;

		/** Maximum number of nested ray traces a ray tracing pipeline can perform. */
		u32 MaximumRecursionDepth = 0;

		/**
		 * Maximum size in bytes of the hit attributes that closest hit and any hit programs receive, and that intersection programs report.
		 * At least 32. Shaders compiled from BSL are limited to 32 bytes when they are cooked, since cooking doesn't know the device.
		 */
		u32 MaximumHitAttributeSize = 0;

		/** Alignment in bytes of the scratch memory offset that an acceleration structure build uses. */
		u32 ScratchOffsetAlignment = 0;

		/** Size in bytes of one acceleration structure instance in the layout the device reads. */
		u32 InstanceSize = 0;

		/** Maximum number of instances in a top-level acceleration structure. */
		u64 MaximumInstanceCount = 0;

		/** Maximum number of geometries in a bottom-level acceleration structure. */
		u64 MaximumGeometryCount = 0;

		/** Maximum number of triangles or procedural primitives in a bottom-level acceleration structure, across all of its geometries. */
		u64 MaximumPrimitiveCount = 0;

		/** True if ray tracing pipelines can contain GPT_CALLABLE_PROGRAM programs. */
		bool SupportsCallablePrograms = false;

		/**
		 * True if top level acceleration structures can be created with GpuAccelerationStructureFlag::Bindless, so shaders read them through
		 * ResourceDescriptorHeap. Otherwise parameter sets bind them.
		 */
		bool SupportsBindlessAccelerationStructures = false;

		/**
		 * True if bottom level acceleration structures can be serialized and deserialized. See
		 * render::GpuCommandBuffer::SerializeAccelerationStructure().
		 */
		bool SupportsSerialization = false;

		/** Size in bytes of the header at the start of serialized acceleration structure data. Zero without SupportsSerialization. */
		u32 SerializedHeaderSize = 0;

		/** Alignment in bytes of the offset of serialized acceleration structure data in a buffer. Zero without SupportsSerialization. */
		u32 SerializedDataAlignment = 0;
	};

	/** Limits of virtual buffers and textures. Zero or false on devices without RSC_VIRTUAL_BUFFERS and RSC_VIRTUAL_TEXTURES. */
	struct B3D_EXPORT GpuVirtualMemoryCapabilities
	{
		u64 MaximumVirtualSize = 0; /**< Total address range all virtual resources may reserve, in bytes. */
		bool SupportsVolumeTextures = false; /**< Virtual 3D textures. */
		bool SupportsMipmappedTextureArrays = false; /**< Texture arrays and cubemaps with mip levels smaller than a page. */
		bool SupportsRenderTargets = false;
		bool SupportsPageAliasing = false; /**< The same memory pages may be mapped to several page ranges at once. */
		bool ReadsZeroFromUncommittedPages = false; /**< Otherwise reads of uncommitted pages are undefined, and may be fatal. */
		bool SupportsImmediateMapping = false; /**< GpuPageMappingQueue::TryCommitImmediately() can map memory to pages before it returns. */
	};

	/** Types of GPU vendors. */
	enum GPUVendor
	{
		GPU_UNKNOWN = 0,
		GPU_NVIDIA = 1,
		GPU_AMD = 2,
		GPU_INTEL = 3,
		GPU_APPLE = 4,
		GPU_VENDOR_COUNT = 5
	};

	/** Information about hardware (GPU) and driver capabilities, such as supported features, limits and conventions. */
	class B3D_EXPORT GpuDeviceCapabilities final
	{
	public:
		/** The identifier associated with the GPU backend. */
		StringID BackendName; // TODO - Move outside of capabilities into a separate structure

		/** Current version of the GPU driver. */
		GpuDriverVersion DriverVersion; // TODO - Move outside of capabilities into a separate structure

		/** The name of the GPU device as reported by the GPU backend. */
		String DeviceName; // TODO - Move outside of capabilities into a separate structure

		/** Vendor of the GPU device. */
		GPUVendor DeviceVendor = GPU_UNKNOWN; // TODO - Move outside of capabilities into a separate structure

		/** The number of sampled textures that can be bound per stage. */
		u16 SampledTexturesPerStage[GPT_COUNT]{ 0 };

		/** Total number of sampled textures that can be bound. */
		u16 TotalSampledTexturesCount = 0;

		/** The number of uniform buffers that can be bound per stage. */
		u16 UniformBufferCountPerStage[GPT_COUNT]{ 0 };

		/** Total number of uniform buffers that can be bound. */
		u16 TotalUniformBuffersCount = 0;

		/** The number of storage (load/store, UAV) textures that can be bound. */
		u16 StorageTexturesPerStage[GPT_COUNT]{ 0 };

		/** Total number of storage (load/store, UAV) textures that can be bound. */
		u16 TotalStorageTexturesCount = 0;

		/** Maximum number of vertex buffers we can bind at once. */
		u32 VertexBufferCount = 0;

		/** The number of simultaneous render targets supported. */
		u16 RenderTargetCount = 0;

		/** The number of vertices a geometry program can emit in a single run. */
		u32 GeometryProgramNumOutputVertices = 0;

		/** Minimum alignment required for uniform buffers that are sub-allocated within a larger buffer. */
		u32 MinimumUniformBufferOffsetAlignment = 16;

		/** Maximum number of push-constant bytes accepted by this backend. Zero means push constants are unsupported. */
		u32 MaximumPushConstantSize = 0;

		/** Minimum number of lanes in a hardware wave. Zero when wave operations are unsupported. */
		u32 MinimumWaveLaneCount = 0;

		/** Maximum number of lanes in a hardware wave. Zero when wave operations are unsupported. */
		u32 MaximumWaveLaneCount = 0;

		/** Maximum number of slots in the bindless resource heap. Zero when bindless resources are unsupported. */
		u32 MaximumBindlessResourceCount = 0;

		/** Maximum number of slots in the bindless sampler heap. Zero when bindless resources are unsupported. */
		u32 MaximumBindlessSamplerCount = 0;

		/** Optimal alignment for offsets used in buffers for copy source or destination operations, when copying from a buffer to another buffer. */
		u32 OptimalBufferToBufferCopyOffsetAlignment = 16;

		/** Optimal alignment for offsets used in buffers for copy source or destination operations, when copying from a buffer to an image, or vice versa. */
		u32 OptimalBufferToImageCopyOffsetAlignment = 16;

		/** Horizontal texel offset used for mapping texels to pixels. */
		float HorizontalTexelOffset = 0.0f;

		/** Vertical texel offset used for mapping texels to pixels. */
		float VerticalTexelOffset = 0.0f;

		/** Minimum (closest) depth value used by this render backend */
		float MinDepth = 0.0f;

		/** Maximum (farthest) depth value used by this render backend. */
		float MaxDepth = 1.0f;

		/** Returns various conventions expected by the render backend. */
		GpuBackendConventions Conventions;

		/** Limits and layout requirements of ray tracing. */
		GpuRayTracingCapabilities RayTracing;

		/** Limits of virtual buffers and textures. */
		GpuVirtualMemoryCapabilities VirtualMemory;

		/** Formats of StreamingData, other than the generic one, that the device loads. Most preferred first. */
		Vector<StreamingDataFormat> StreamingDataFormats;

		/** Native type used for vertex colors. */
		VertexElementType VertexColorType = VET_COLOR_ABGR;

		/**	Sets a capability flag indicating this capability is supported. */
		void SetCapability(const GpuCapabilityBits c)
		{
			u64 index = (CAPS_CATEGORY_MASK & c) >> BS_CAPS_BITSHIFT;
			mCapabilities[index] |= (c & ~CAPS_CATEGORY_MASK);
		}

		/**	Remove a capability flag indicating this capability is not supported (default). */
		void UnsetCapability(const GpuCapabilityBits c)
		{
			u64 index = (CAPS_CATEGORY_MASK & c) >> BS_CAPS_BITSHIFT;
			mCapabilities[index] &= (~c | CAPS_CATEGORY_MASK);
		}

		/**	Checks is the specified capability supported. */
		bool HasCapability(const GpuCapabilityBits c) const
		{
			u64 index = (CAPS_CATEGORY_MASK & c) >> BS_CAPS_BITSHIFT;

			return (mCapabilities[index] & (c & ~CAPS_CATEGORY_MASK)) != 0;
		}

		/**	Adds a shader profile to the list of render-system specific supported profiles. */
		void AddShaderProfile(const String& profile)
		{
			mSupportedShaderProfiles.insert(profile);
		}

		/**	Returns true if the provided profile is supported. */
		bool IsShaderProfileSupported(const String& profile) const
		{
			return (mSupportedShaderProfiles.end() != mSupportedShaderProfiles.find(profile));
		}

		/**	Returns a set of all supported shader profiles. */
		const UnorderedSet<String>& GetSupportedShaderProfiles() const
		{
			return mSupportedShaderProfiles;
		}

		/** Parses a vendor string and returns an enum with the vendor if parsed succesfully. */
		static GPUVendor VendorFromString(const String& vendorString);

		/** Converts a vendor enum to a string. */
		static String VendorToString(GPUVendor vendor);

	private:
		static char const* const kGpuVendorStrings[GPU_VENDOR_COUNT];

		/** Stores the capabilities flags. */
		u32 mCapabilities[CAPS_CATEGORY_COUNT]{ 0 };

		/** The list of supported shader profiles. */
		UnorderedSet<String> mSupportedShaderProfiles;
	};

	/** @} */
} // namespace b3d
