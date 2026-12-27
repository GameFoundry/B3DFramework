//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/B3DGpuBindlessHeap.h"
#include "GpuBackend/B3DVertexDescription.h"
#include "Math/B3DMatrix4.h"

namespace b3d
{
	class IGpuResource;

	namespace render
	{
		class GpuAccelerationStructure;
	}

	/** @addtogroup GpuBackend
	 *  @{
	 */

	/** Level of an acceleration structure. */
	enum class GpuAccelerationStructureType : u8
	{
		BottomLevel, /**< Holds geometry. */
		TopLevel /**< Holds instances of bottom level acceleration structures. */
	};

	/** Flags that control how an acceleration structure can be used. */
	enum class GpuAccelerationStructureFlag : u8
	{
		None = 0,

		/**
		 * Makes a top level structure readable by shaders through ResourceDescriptorHeap, at the index
		 * render::GpuAccelerationStructure::GetBindlessIndex() returns. Shaders read it as RaytracingAccelerationStructure. Requires
		 * GpuRayTracingCapabilities::SupportsBindlessAccelerationStructures.
		 */
		Bindless = 1 << 0
	};

	using GpuAccelerationStructureFlags = Flags<GpuAccelerationStructureFlag, u8>;
	B3D_FLAGS_OPERATORS_EXT(GpuAccelerationStructureFlag, u8)

	/** Describes an acceleration structure to create. See GpuDevice::CreateGpuAccelerationStructure(). */
	struct GpuAccelerationStructureCreateInformation
	{
		GpuAccelerationStructureCreateInformation() = default;

		/**
		 * @param	type	Level of the structure.
		 * @param	size	Size of the structure's memory, in bytes, as GpuDevice::GetAccelerationStructureSizes() reports.
		 * @param	flags	Flags that control how the structure can be used.
		 * @param	name	Optional name of the structure, for debugging purposes.
		 */
		GpuAccelerationStructureCreateInformation(GpuAccelerationStructureType type, u32 size, GpuAccelerationStructureFlags flags = GpuAccelerationStructureFlag::None,
			const StringView& name = StringView())
			: Type(type), Size(size), Flags(flags), Name(name)
		{ }

		GpuAccelerationStructureType Type = GpuAccelerationStructureType::BottomLevel; /**< Level of the structure. */
		u32 Size = 0; /**< Size of the structure's memory, in bytes, as GpuDevice::GetAccelerationStructureSizes() reports. */
		GpuAccelerationStructureFlags Flags; /**< Flags that control how the structure can be used. */
		String Name; /**< Optional name of the structure, for debugging purposes. */
	};

	/** Memory an acceleration structure and its build need, as returned by GpuDevice::GetAccelerationStructureSizes(). */
	struct GpuAccelerationStructureSizes
	{
		GpuAccelerationStructureSizes() = default;
		GpuAccelerationStructureSizes(u32 accelerationStructureSize, u32 buildScratchSize, u32 refitScratchSize = 0)
			: AccelerationStructureSize(accelerationStructureSize), BuildScratchSize(buildScratchSize), RefitScratchSize(refitScratchSize)
		{ }

		u32 AccelerationStructureSize = 0; /**< Size of the acceleration structure's memory, in bytes. */
		u32 BuildScratchSize = 0; /**< Size of the scratch memory a build needs, in bytes. */

		/**
		 * Size of the scratch memory a refit needs, in bytes (see GpuAccelerationStructureBuild::Source). Zero without
		 * GpuAccelerationStructureBuildFlag::AllowRefit, and on devices whose refits need no scratch memory.
		 */
		u32 RefitScratchSize = 0;
	};

	/** Flags that control how rays interact with the geometry of a bottom level acceleration structure. */
	enum class GpuRayTracingGeometryFlag : u8
	{
		None = 0,
		Opaque = 1 << 0, /**< Hits on the geometry are accepted without running any-hit programs or callbacks. */
		/** 
		 * Any-hit programs and callbacks run at most once per primitive and ray. This is needed because a primitive may be split 
		 * across multiple acceleration structure nodes, and herefore hits may be reported more than once. Generally keeping this
		 * off results in faster ray tracing.
		 */
		NoDuplicateAnyHitInvocation = 1 << 1
	};

	using GpuRayTracingGeometryFlags = Flags<GpuRayTracingGeometryFlag, u8>;
	B3D_FLAGS_OPERATORS_EXT(GpuRayTracingGeometryFlag, u8)

	/** Flags that trade the build time of an acceleration structure against its size and the speed of rays traced against it. */
	enum class GpuAccelerationStructureBuildFlag : u8
	{
		None = 0,
		PreferFastTrace = 1 << 0, /**< Prefers faster ray tracing over a faster build. Cannot be combined with PreferFastBuild. */
		PreferFastBuild = 1 << 1, /**< Prefers a faster build over faster ray tracing. Cannot be combined with PreferFastTrace. */
		MinimizeMemory = 1 << 2, /**< Prefers a smaller acceleration structure and scratch memory, at the cost of build time and ray tracing speed. */

		/**
		 * The structure can be refitted: a build with GpuAccelerationStructureBuild::Source refits it to moved vertices or instances instead
		 * of building it again. A refit is several times faster than a build, but rays slow down as the contents move away from those of the
		 * last full build. Costs memory and ray tracing speed.
		 */
		AllowRefit = 1 << 3,

		/**
		 * The structure can be compacted: render::GpuCommandBuffer::CopyAccelerationStructures() with GpuAccelerationStructureCopyMode::Compact
		 * copies it into a structure of the size a GpuQueryType::AccelerationStructureCompactedSize query reports, which is usually much
		 * smaller than the size the size query reports before the build. Costs build time.
		 */
		AllowCompaction = 1 << 4
	};

	using GpuAccelerationStructureBuildFlags = Flags<GpuAccelerationStructureBuildFlag, u8>;
	B3D_FLAGS_OPERATORS_EXT(GpuAccelerationStructureBuildFlag, u8)

	/** Triangle list geometry of a bottom level acceleration structure. */
	struct GpuRayTracingGeometry
	{
		GpuRayTracingGeometry() = default;

		/**
		 * @param	vertexBuffer	Buffer with the vertex positions.
		 * @param	vertexStride	Distance between consecutive vertex positions, in bytes.
		 * @param	vertexCount		Number of vertices the geometry uses.
		 * @param	indexBuffer		Buffer with the triangle indices, or null for non-indexed triangles.
		 * @param	indexCount		Number of indices, three per triangle.
		 * @param	indexType		Size of a single index.
		 */
		GpuRayTracingGeometry(const TShared<render::GpuBuffer>& vertexBuffer, u32 vertexStride, u32 vertexCount, const TShared<render::GpuBuffer>& indexBuffer = nullptr,
			u32 indexCount = 0, b3d::IndexType indexType = IT_32BIT)
			: VertexBuffer(vertexBuffer), VertexStride(vertexStride), VertexCount(vertexCount), IndexBuffer(indexBuffer), IndexCount(indexCount), IndexType(indexType)
		{ }

		GpuRayTracingGeometryFlags Flags = GpuRayTracingGeometryFlag::Opaque;

		/** Buffer with the vertex positions. A vertex or structured storage buffer created with GpuBufferFlag::AccelerationStructureInput. */
		TShared<render::GpuBuffer> VertexBuffer;

		u32 VertexOffset = 0; /**< Offset of the first vertex position in the vertex buffer, in bytes. A multiple of 4. */
		u32 VertexStride = 0; /**< Distance between consecutive vertex positions, in bytes. A multiple of 4, at least the size of a position. */
		u32 VertexCount = 0; /**< Number of vertices the geometry uses. Every index is smaller than this. */
		VertexElementType VertexType = VET_FLOAT3; /**< Type of a vertex position. Must be VET_FLOAT3. */

		/**
		 * Buffer with the triangle indices, or null for non-indexed triangles, which take three consecutive vertices each. An index or
		 * structured storage buffer created with GpuBufferFlag::AccelerationStructureInput.
		 */
		TShared<render::GpuBuffer> IndexBuffer;

		u32 IndexOffset = 0; /**< Offset of the first index in the index buffer, in bytes. A multiple of the index size. */
		u32 IndexCount = 0; /**< Number of indices, three per triangle. */
		b3d::IndexType IndexType = IT_32BIT; /**< Size of a single index. */
	};

	/** Contents of an acceleration structure, used by size queries and builds. */
	struct GpuAccelerationStructureInputs
	{
		GpuAccelerationStructureInputs() = default;

		/**
		 * Describes a bottom level acceleration structure.
		 *
		 * @param	geometries	Geometries of the structure. Must stay valid until the call that receives the inputs returns.
		 * @param	flags		Flags that control the build.
		 */
		explicit GpuAccelerationStructureInputs(TArrayView<const GpuRayTracingGeometry> geometries, GpuAccelerationStructureBuildFlags flags = GpuAccelerationStructureBuildFlag::None)
			: Type(GpuAccelerationStructureType::BottomLevel), Flags(flags), Geometries(geometries)
		{ }

		/**
		 * Describes a top level acceleration structure.
		 *
		 * @param	instanceBuffer	Buffer with the instances, in the layout GpuDevice::WriteRayTracingInstances() writes.
		 * @param	instanceCount	Number of instances in the buffer.
		 * @param	flags			Flags that control the build.
		 */
		GpuAccelerationStructureInputs(const TShared<render::GpuBuffer>& instanceBuffer, u32 instanceCount, GpuAccelerationStructureBuildFlags flags = GpuAccelerationStructureBuildFlag::None)
			: Type(GpuAccelerationStructureType::TopLevel), Flags(flags), InstanceBuffer(instanceBuffer), InstanceCount(instanceCount)
		{ }

		GpuAccelerationStructureType Type = GpuAccelerationStructureType::BottomLevel;
		GpuAccelerationStructureBuildFlags Flags;

		/**
		 * Geometries of a bottom level acceleration structure. Rays report the position of the geometry they hit in this list as its
		 * geometry index. Must stay valid until the call that receives the inputs returns.
		 */
		TArrayView<const GpuRayTracingGeometry> Geometries;

		/**
		 * Instances of a top level acceleration structure, in the layout GpuDevice::WriteRayTracingInstances() writes. A structured
		 * storage buffer created with GpuBufferFlag::AccelerationStructureInput.
		 */
		TShared<render::GpuBuffer> InstanceBuffer;

		u32 InstanceOffset = 0; /**< Offset of the first instance in the instance buffer, in bytes. A multiple of GpuRayTracingCapabilities::InstanceSize. */
		u32 InstanceCount = 0; /**< Number of instances. Zero is valid, and builds a structure that rays never hit. */
	};

	/** Build of one acceleration structure, recorded by render::GpuCommandBuffer::BuildAccelerationStructures(). */
	struct GpuAccelerationStructureBuild
	{
		GpuAccelerationStructureBuild() = default;

		/**
		 * @param	inputs			Contents to build the structure from.
		 * @param	destination		Structure to build.
		 * @param	scratchBuffer	Memory the build uses while it runs.
		 * @param	scratchOffset	Offset of the build's scratch memory in @p scratchBuffer, in bytes.
		 */
		GpuAccelerationStructureBuild(const GpuAccelerationStructureInputs& inputs, const TShared<render::GpuAccelerationStructure>& destination,
			const TShared<render::GpuBuffer>& scratchBuffer, u32 scratchOffset = 0)
			: Inputs(inputs), Destination(destination), ScratchBuffer(scratchBuffer), ScratchOffset(scratchOffset)
		{ }

		/** Contents to build the structure from. Its type must match the type of the destination. */
		GpuAccelerationStructureInputs Inputs;

		/**
		 * Structure to build. Its previous contents are discarded, unless it is also the source of a refit. It must be at least as large
		 * as the size query reports.
		 */
		TShared<render::GpuAccelerationStructure> Destination;

		/**
		 * Structure to refit from, which makes the build a refit: the destination becomes the source refitted to the inputs. Null for a
		 * full build. The source must have been built with GpuAccelerationStructureBuildFlag::AllowRefit, from inputs that differ from these
		 * only in vertex positions and vertex buffers, for a bottom level structure, or in instance transforms, for a top level one. The
		 * flags must be the same. It may be the destination, which refits the structure in place. A refit needs
		 * GpuAccelerationStructureSizes::RefitScratchSize bytes of scratch memory instead of BuildScratchSize.
		 */
		TShared<render::GpuAccelerationStructure> Source;

		/**
		 * Memory the build uses while it runs. A structured storage buffer stored on the GPU that allows unordered access. Builds recorded
		 * in one call must use separate ranges.
		 */
		TShared<render::GpuBuffer> ScratchBuffer;

		/**
		 * Offset of the build's scratch memory in the scratch buffer, in bytes. A multiple of GpuRayTracingCapabilities::ScratchOffsetAlignment,
		 * followed by at least GpuAccelerationStructureSizes::BuildScratchSize bytes, or RefitScratchSize bytes for a refit.
		 */
		u32 ScratchOffset = 0;

		/**
		 * Every bottom level structure the instances of a top level structure reference. The top level structure keeps them alive until it
		 * is built again or destroyed. Must stay valid until the call that receives the build returns. Empty for a bottom level structure.
		 */
		TArrayView<const TShared<render::GpuAccelerationStructure>> BottomLevels;
	};

	/** How render::GpuCommandBuffer::CopyAccelerationStructures() copies an acceleration structure. */
	enum class GpuAccelerationStructureCopyMode : u8
	{
		Clone, /**< Copies the structure as it is. The destination must be at least as large as the source. */

		/**
		 * Copies the structure into the smallest memory that holds it. The source must have been built with
		 * GpuAccelerationStructureBuildFlag::AllowCompaction, and the destination must be at least as large as a
		 * GpuQueryType::AccelerationStructureCompactedSize query of the source reports.
		 */
		Compact
	};

	/** Copy of one acceleration structure into another, recorded by render::GpuCommandBuffer::CopyAccelerationStructures(). */
	struct GpuAccelerationStructureCopy
	{
		GpuAccelerationStructureCopy() = default;

		/**
		 * @param	source			Structure to copy.
		 * @param	destination		Structure that receives the copy. Of the same level as the source.
		 * @param	mode			How to copy the structure.
		 */
		GpuAccelerationStructureCopy(const TShared<render::GpuAccelerationStructure>& source, const TShared<render::GpuAccelerationStructure>& destination,
			GpuAccelerationStructureCopyMode mode = GpuAccelerationStructureCopyMode::Clone)
			: Source(source), Destination(destination), Mode(mode)
		{ }

		TShared<render::GpuAccelerationStructure> Source; /**< Structure to copy. It must have been built. */
		TShared<render::GpuAccelerationStructure> Destination; /**< Structure that receives the copy. Its previous contents are discarded. */
		GpuAccelerationStructureCopyMode Mode = GpuAccelerationStructureCopyMode::Clone; /**< How to copy the structure. */
	};

	/** Description of serialized acceleration structure data, read from its header. See GpuDevice::GetSerializedAccelerationStructureInformation(). */
	struct GpuSerializedAccelerationStructureInformation
	{
		u32 SerializedSize = 0; /**< Size of the serialized data, header included, in bytes. */
		u32 AccelerationStructureSize = 0; /**< Size of the structure that deserialization of the data needs, in bytes. */
	};

	/** Flags that change how rays interact with one instance of a top level acceleration structure. */
	enum class GpuRayTracingInstanceFlag : u8
	{
		None = 0,
		DisableTriangleCulling = 1 << 0, /**< Rays hit both faces of the instance's triangles, whatever their culling flags. */

		/**
		 * Swaps the faces of the instance's triangles. Without it, the face that rasterization considers the front face is the front face
		 * for rays too.
		 */
		FlipTriangleFacing = 1 << 1,

		ForceOpaque = 1 << 2, /**< Treats every geometry of the instance as opaque. Cannot be combined with ForceNonOpaque. */
		ForceNonOpaque = 1 << 3 /**< Treats every geometry of the instance as non-opaque. Cannot be combined with ForceOpaque. */
	};

	using GpuRayTracingInstanceFlags = Flags<GpuRayTracingInstanceFlag, u8>;
	B3D_FLAGS_OPERATORS_EXT(GpuRayTracingInstanceFlag, u8)

	/** Instance of a bottom level acceleration structure in a top level structure. See GpuDevice::WriteRayTracingInstances(). */
	struct GpuRayTracingInstance
	{
		GpuRayTracingInstance() = default;

		/**
		 * @param	bottomLevel		Structure the instance places in the scene. Null for an empty instance, which rays never hit.
		 * @param	transform		Transform from the space of the structure to the space of the scene.
		 * @param	instanceId		Value shaders read as the instance id.
		 */
		GpuRayTracingInstance(const render::GpuAccelerationStructure* bottomLevel, const Matrix4& transform, u32 instanceId = 0)
			: Transform(transform), InstanceId(instanceId), BottomLevel(bottomLevel)
		{ }

		Matrix4 Transform = Matrix4::kIdentity; /**< Transform from the space of the structure to the space of the scene. Affine. */
		u32 InstanceId = 0; /**< Value shaders read as the instance id. 24 bits. */
		u32 HitGroupIndexOffset = 0; /**< Added to the shader binding table record index of hits on the instance. 24 bits. */
		u8 Mask = 0xFF; /**< Rays only hit the instance if this and their instance mask have a bit in common. */
		GpuRayTracingInstanceFlags Flags;

		/**
		 * Bottom level structure the instance places in the scene. Must be in the build's GpuAccelerationStructureBuild::BottomLevels. Null
		 * makes the instance empty, so rays never hit it.
		 */
		const render::GpuAccelerationStructure* BottomLevel = nullptr;
	};

	/** @} */

	namespace render
	{
		/** @addtogroup GpuBackend
		 *  @{
		 */

		/**
		 * Bottom or top level acceleration structure, filled by GpuCommandBuffer::BuildAccelerationStructures().
		 * Backends that support acceleration structures derive from it.
		 */
		class GpuAccelerationStructure
		{
		public:
			B3D_EXPORT virtual ~GpuAccelerationStructure();

			GpuAccelerationStructure(const GpuAccelerationStructure&) = delete;
			GpuAccelerationStructure& operator=(const GpuAccelerationStructure&) = delete;

			/** Returns the level of the structure. */
			GpuAccelerationStructureType GetType() const { return mType; }

			/** Returns the size of the structure's memory, in bytes. */
			u32 GetSize() const { return mSize; }

			/** Returns the flags the structure was created with. */
			GpuAccelerationStructureFlags GetFlags() const { return mFlags; }

			/** Returns the name of the structure, for debugging purposes. */
			const String& GetName() const { return mName; }

			/**
			 * Returns the index shaders read the structure at in the bindless resource heap, or kGpuBindlessInvalidIndex if the structure
			 * wasn't created with GpuAccelerationStructureFlag::Bindless.
			 */
			u32 GetBindlessIndex() const { return mBindlessSlots.GetDefaultIndex(); }

			/** Returns the native resource of the structure. */
			IGpuResource* GetGpuResource() const { return mGpuResource; }

			/**
			 * Returns the flags of the structure's latest build, or of the structure it was copied from. Recorded with the build or copy, on
			 * the thread that records it.
			 */
			GpuAccelerationStructureBuildFlags GetBuildFlags() const { return mBuildFlags; }

			/**
			 * @name Internal
			 * @{
			 */

			/** Takes the structure's bindless slot, if it is bindless. Called by the device once the backend has created the structure. */
			B3D_EXPORT void Initialize();

			/**
			 * Records the flags of @p build, which writes this structure. A top level structure keeps the bottom level structures of
			 * @p build alive for as long as it references them, and releases the ones of its previous contents once the GPU completes
			 * the current frame. Called when the build is recorded.
			 */
			B3D_EXPORT void NotifyBuildRecorded(const GpuAccelerationStructureBuild& build);

			/**
			 * Takes the flags and the bottom level structures of @p source, which is copied into this structure, as
			 * NotifyBuildRecorded() does for a build. Called when the copy is recorded.
			 */
			B3D_EXPORT void NotifyCopyRecorded(const GpuAccelerationStructure& source);

			/**
			 * Clears the flags and releases the bottom level structures, since deserialized data has neither. Called when the
			 * deserialization is recorded.
			 */
			B3D_EXPORT void NotifyDeserializationRecorded();

#if B3D_BUILD_TYPE_DEVELOPMENT
			/**
			 * Checks @p inputs against the rules that size queries and builds on @p device share, and logs the first rule they break.
			 * Development builds only.
			 */
			B3D_EXPORT static bool ValidateInputs(const GpuDevice& device, const GpuAccelerationStructureInputs& inputs);
#endif

			/**
			 * Registers the structure as resource @p resourceIndex of a frame graph, or unregisters it if @p resourceIndex is ~0u. The
			 * structure is a resource of at most one frame graph. See FrameGraph.
			 */
			void SetFrameGraphResourceIndex(u32 resourceIndex) { mFrameGraphResourceIndex = resourceIndex; }

			/** Returns the index of the structure among the resources of its frame graph, or ~0u if it is a resource of none. */
			u32 GetFrameGraphResourceIndex() const { return mFrameGraphResourceIndex; }

#if B3D_BUILD_TYPE_DEVELOPMENT
			/** Sets the id of the frame graph the structure is a resource of, or zero if none, so graphs detect resources of other graphs. */
			void SetFrameGraphId(u32 graphId) { mFrameGraphId = graphId; }

			/** Returns the id set by SetFrameGraphId(). */
			u32 GetFrameGraphId() const { return mFrameGraphId; }
#endif

			/** @} */

		protected:
			/**
			 * @param	device				Device that created the structure.
			 * @param	createInformation	Description of the structure, which the device validated.
			 * @param	gpuResource			Native resource of the structure, which the backend created. The structure destroys it.
			 */
			B3D_EXPORT GpuAccelerationStructure(GpuDevice& device, const GpuAccelerationStructureCreateInformation& createInformation, IGpuResource& gpuResource);

		private:
			/** Releases the pins of the bottom level structures. */
			void UnpinBottomLevels();

			/**
			 * Keeps @p bottomLevels, the native resources of bottom level structures, alive for as long as the structure references
			 * them, and releases the previous ones once the GPU completes the current frame.
			 */
			void ReplaceBottomLevels(TArray<IGpuResource*> bottomLevels);

			GpuDevice& mDevice;
			IGpuResource* mGpuResource;
			GpuAccelerationStructureType mType;
			u32 mSize;
			GpuAccelerationStructureFlags mFlags;
			GpuAccelerationStructureBuildFlags mBuildFlags;
			String mName;
			GpuBindlessResourceSlots mBindlessSlots;
			TArray<IGpuResource*> mPinnedBottomLevels;
			u32 mFrameGraphResourceIndex = ~0u; /**< See SetFrameGraphResourceIndex(). */

#if B3D_BUILD_TYPE_DEVELOPMENT
			u32 mFrameGraphId = 0; /**< See SetFrameGraphId(). */
#endif
		};

		/** @} */
	} // namespace render
} // namespace b3d
