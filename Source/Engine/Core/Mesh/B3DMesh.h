//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Mesh/B3DMeshBase.h"
#include "Mesh/B3DMeshData.h"
#include "Resources/B3DIStreamable.h"
#include "Resources/B3DStreamingData.h"
#include "GpuBackend/B3DVertexData.h"
#include "GpuBackend/B3DSubMesh.h"
#include "Math/B3DBounds.h"

namespace b3d
{
	/** @addtogroup Mesh
	 *  @{
	 */

	/** How a geometry write affects the mesh's bounding box and sphere. */
	enum class MeshBoundsMode
	{
		Recalculate, /**< Compute bounds from the supplied vertices. */
		Preserve /**< Keep the existing bounds, for example when streaming geometry with known bounds. */
	};

	/** Information used for creation of a new Mesh object. */
	struct MeshCreateInformation
	{
		MeshCreateInformation() {}

		/** Optional name of the mesh. Used primarily for easier debugging. */
		String Name;

		/** Number of vertices in the mesh. */
		u32 VertexCount = 0;

		/** Number of indices in the mesh. */
		u32 IndexCount = 0;

		/**
		 * Vertex description structure that describes how are vertices organized in the vertex buffer. When binding a mesh
		 * to the pipeline you must ensure vertex description at least partially matches the input description of the
		 * currently bound vertex GPU program.
		 */
		TShared<VertexDescription> VertexDescription;

		/**
		 * Defines how are indices separated into sub-meshes, and how are those sub-meshes rendered. Sub-meshes may be
		 * rendered independently.
		 */
		Vector<SubMesh> SubMeshes;

		/** Optimizes performance depending on planned usage of the mesh. */
		MeshFlags Flags = MeshFlag::Static | MeshFlag::SupportsRayTracing;

		/**
		 * Size of indices, use smaller size for better performance, however be careful not to go over the number of
		 * vertices limited by the size.
		 */
		IndexType IndexType = IT_32BIT;

		/** Optional skeleton that can be used for skeletal animation of the mesh. */
		TShared<Skeleton> Skeleton;

		/** Optional set of morph shapes that can be used for per-vertex animation of the mesh. */
		TShared<MorphShapes> MorphShapes;

		B3D_EXPORT static const MeshCreateInformation kDefault;
	};

	/**
	 * Primary class for holding geometry. Stores data in the form of vertex buffers and optionally an index buffer, which
	 * may be bound to the pipeline for drawing. May contain multiple sub-meshes.
	 */
	class B3D_SCRIPT_EXPORT(DocumentationGroup(Rendering)) Mesh : public MeshBase, public IStreamable
	{
	public:
		virtual ~Mesh() = default;

		/**
		 * Replaces the vertex and index data, the morph shape deltas, or both. Pass null for an input to leave it unchanged.
		 * Do not modify provided data until all writes have completed.
		 *
		 * With MeshFlag::KeepCPUCopy the mesh takes shared ownership of each supplied object as its read-only CPU copy.
		 * Make a deep copy before the call if you need to edit the data independently.
		 *
		 * @param	data				Vertex and index data matching the mesh layout.
		 * @param	morphShapeDeltas	Deltas matching the mesh's vertex and morph shape counts.
		 * @param	boundsMode			Whether to recalculate bounds from the supplied vertices. Ignored for a deltas-only write.
		 * @return	An operation that completes once the render thread has finished reading the inputs.
		 */
		B3D_EXPORT TAsyncOp<void> WriteData(const TShared<const MeshData>& data, const TShared<const MorphShapeDeltas>& morphShapeDeltas = nullptr, MeshBoundsMode boundsMode = MeshBoundsMode::Recalculate);

		/**
		 * Reads GPU data into @p data. The destination must match the resource and be available for exclusive use.
		 * Wait for the returned operation before accessing the destination.
		 */
		B3D_EXPORT TAsyncOp<void> ReadData(const TShared<MeshData>& data);

		/**
		 * Allocates a buffer that exactly matches the size of this mesh. This is a helper function, primarily meant for
		 * creating buffers when reading from, or writing to a mesh.
		 *
		 * @note	Thread safe.
		 */
		B3D_EXPORT TShared<MeshData> AllocBuffer() const;

		/**
		 * Returns the read-only CPU copy of the vertex and index data, or null before the first write or without MeshFlag::KeepCPUCopy.
		 * A write may replace this copy. Call GetCachedData() again to get the latest data.
		 *
		 * @note Use ReadData() to see changes made directly on the render thread or GPU.
		 */
		TShared<const MeshData> GetCachedData() const { return mCPUMeshData; }

		/**
		 * Returns the vertex deltas of the mesh's morph shapes, cached in system memory. Null unless MeshFlag::KeepCPUCopy
		 * is set and deltas have been supplied. Caller should not modify the returned data.
		 */
		TShared<const MorphShapeDeltas> GetCachedMorphShapeDeltas() const { return mCPUMorphShapeDeltas; }

		/** Gets the skeleton required for animation of this mesh, if any is available. */
		B3D_SCRIPT_EXPORT(Property(Getter), ExportName(Skeleton))
		TShared<Skeleton> GetSkeleton() const { return mSkeleton; }

		/** Returns an object containing all shapes used for morph animation, if any are available. */
		B3D_SCRIPT_EXPORT(Property(Getter), ExportName(MorphShapes))
		TShared<MorphShapes> GetMorphShapes() const { return mMorphShapes; }

		/**	Returns a dummy mesh, containing just one triangle. Don't modify the returned mesh. */
		B3D_EXPORT static HMesh Dummy();

	protected:
		friend class MeshManager;

		B3D_EXPORT Mesh(const MeshCreateInformation& meshCreateInformation);

		/**	Updates bounds by calculating them from the vertices in the provided mesh data object. */
		B3D_EXPORT void UpdateBounds(const MeshData& meshData);

		B3D_EXPORT TShared<render::RenderProxy> CreateRenderProxy() const override;

		TShared<const MeshData> mCPUMeshData;
		TShared<const MorphShapeDeltas> mCPUMorphShapeDeltas;

		TShared<VertexDescription> mVertexDescription;
		MeshFlags mFlags = MeshFlag::Static | MeshFlag::SupportsRayTracing;
		IndexType mIndexType = IT_32BIT;
		TShared<Skeleton> mSkeleton; // Immutable
		TShared<MorphShapes> mMorphShapes; // Immutable

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	private:
		Mesh(); // Serialization only

	public:
		friend class MeshRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;

		/************************************************************************/
		/* 								STATICS		                     		*/
		/************************************************************************/

	public:
		/**
		 * Creates a new empty mesh. Created mesh will have no sub-meshes.
		 *
		 * @param	vertexCount		Number of vertices in the mesh.
		 * @param	indexCount		Number of indices in the mesh.
		 * @param	vertexDescription		Vertex description structure that describes how are vertices organized in the
		 *								vertex buffer. When binding a mesh to the pipeline you must ensure vertex
		 *								description at least partially matches the input description of the currently bound
		 *								vertex GPU program.
		 * @param	flags			Flags to control various mesh options.
		 * @param	primitiveType	Determines how should the provided indices be interpreted by the pipeline. Default
		 *								option is a triangle list, where three indices represent a single triangle.
		 * @param	indexType		Size of indices, use smaller size for better performance, however be careful not to
		 *								go over the number of vertices limited by the size.
		 */
		B3D_EXPORT static HMesh Create(u32 vertexCount, u32 indexCount, const TShared<VertexDescription>& vertexDescription, MeshFlags flags = MeshFlag::Static | MeshFlag::SupportsRayTracing, DrawOperationType primitiveType = DOT_TRIANGLE_LIST, IndexType indexType = IT_32BIT);

		/**
		 * Creates a mesh with optional geometry and morph shape deltas. When supplied, @p initialData determines the vertex
		 * layout, index type and both counts. All other properties come from @p meshCreateInformation.
		 *
		 * Treat the inputs as read-only during upload. With MeshFlag::KeepCPUCopy the mesh retains them as its CPU copies.
		 * Make a deep copy first if you need to edit the data independently. See WriteData().
		 */
		B3D_EXPORT static HMesh Create(const MeshCreateInformation& meshCreateInformation, const TShared<const MeshData>& initialData = nullptr, const TShared<const MorphShapeDeltas>& initialMorphShapeDeltas = nullptr);

		/**
		 * Creates a mesh with a single sub-mesh covering all indices. With MeshFlag::KeepCPUCopy the mesh retains
		 * @p initialData as its read-only CPU copy. See WriteData().
		 */
		B3D_EXPORT static HMesh Create(const TShared<const MeshData>& initialData, MeshFlags flags = MeshFlag::Static | MeshFlag::SupportsRayTracing, DrawOperationType primitiveType = DOT_TRIANGLE_LIST);

		/** @name Internal
		 *  @{
		 */

		/** @copydoc Create(const MeshCreateInformation&, const TShared<const MeshData>&, const TShared<const MorphShapeDeltas>&) */
		B3D_EXPORT static TShared<Mesh> CreateShared(MeshCreateInformation meshCreateInformation, const TShared<const MeshData>& initialData = nullptr, const TShared<const MorphShapeDeltas>& initialMorphShapeDeltas = nullptr);

		/** @copydoc Create(const TShared<const MeshData>&, MeshFlags, DrawOperationType) */
		B3D_EXPORT static TShared<Mesh> CreateShared(const TShared<const MeshData>& initialData, MeshFlags flags = MeshFlag::Static | MeshFlag::SupportsRayTracing, DrawOperationType primitiveType = DOT_TRIANGLE_LIST);

		/**
		 * Creates a new empty and uninitialized mesh. You will need to manually initialize the mesh before using it.
		 *
		 * @note	This should only be used for special cases like serialization and is not meant for normal use.
		 */
		B3D_EXPORT static TShared<Mesh> CreateEmptyShared();

		B3D_EXPORT Vector<TShared<StreamingData>> CreateStreamingData(const Vector<StreamingDataPackageEntry>& previousStreamingData) override;

		/**
		 * @copydoc IStreamable::LoadStreamingData
		 *
		 * StreamingDataLoadFlag::StreamIn requires one complete level of detail. Only level zero is supported, so the
		 * entire mesh must be idle until the load completes.
		 */
		B3D_EXPORT TAsyncOp<Result> LoadStreamingData(TArrayView<const StreamingDataSource> sources, StreamingDataLoadFlags flags) override;

		/** @} */
	};

	/** StreamingData of a Mesh: the bulk data of one or more of its levels of detail. Its MeshStreamingMetaData describes which, and the layout. */
	class MeshStreamingData : public StreamingData
	{
	public:
		/** Creates StreamingData that holds @p data, which @p metaData describes. */
		B3D_EXPORT static TShared<MeshStreamingData> CreateShared(TShared<MeshStreamingMetaData> metaData, TShared<MemoryDataStream> data);

	private:
		MeshStreamingData(TShared<MeshStreamingMetaData> metaData, TShared<MemoryDataStream> data);

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		friend class MeshStreamingDataRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** Sizes of the buffers of one level of detail of a mesh. See MeshStreamingMetaData. */
	struct MeshLevelOfDetailByteCounts
	{
		u32 IndexByteCount = 0; /**< Size of the indices. */
		Vector<u32> VertexStreamByteCounts; /**< Size of each vertex stream, by stream index. 0 for a stream the mesh doesn't have. */
		u32 MorphVertexRangeByteCount = 0; /**< Size of the morph shapes' vertex ranges. 0 if the mesh has no morph shape deltas. */
		u32 MorphDeltaByteCount = 0; /**< Size of the morph shapes' deltas. */
	};

	/**
	 * Describes one MeshStreamingData: the bulk data of consecutive levels of detail of a mesh. Its bytes are those levels in order, most
	 * detailed first. Each level is the contents of its buffers: indices, each vertex stream in order of its index, and then, if the mesh has
	 * morph shapes, MorphShapeDeltas::GetVertexRanges() and MorphShapeDeltas::GetDeltas(). There is no padding between buffers or levels.
	 * Indices refer to the vertices of their own level.
	 */
	class MeshStreamingMetaData : public StreamingMetaData
	{
	public:
		u32 FirstLevelOfDetail = 0; /**< Most detailed level held. 0 is the mesh in full detail. */
		Vector<MeshLevelOfDetailByteCounts> LevelsOfDetail; /**< Sizes of each level held, from FirstLevelOfDetail to less detailed ones. */

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		friend class MeshStreamingMetaDataRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** @} */

	namespace render
	{
		class MorphShapeBuffers;
		class RayTracingGeometry;

		/** @addtogroup Renderer
		 *  @{
		 */

		/**
		 * Render thread portion of a b3d::Mesh.
		 *
		 * @note	Render thread.
		 */
		class Mesh : public MeshBase
		{
		public:
			/** Creates a mesh with empty buffers and the specified bounds. */
			B3D_EXPORT Mesh(const MeshCreateInformation& meshCreateInformation, const Bounds& bounds = Bounds::kEmpty);

			B3D_EXPORT ~Mesh();

			B3D_EXPORT void Initialize() override;

			B3D_EXPORT TShared<VertexData> GetVertexData() const override;
			B3D_EXPORT TShared<GpuBuffer> GetIndexBuffer() const override;
			B3D_EXPORT TShared<VertexDescription> GetVertexDescription() const override;

			/** Returns a skeleton that can be used for animating the mesh. */
			TShared<Skeleton> GetSkeleton() const { return mSkeleton; }

			/** Returns an object containing all shapes used for morph animation, if any are available. */
			TShared<MorphShapes> GetMorphShapes() const { return mMorphShapes; }

			/**
			 * Returns the mesh's morph shape buffers. Null if the mesh has no morph shapes or deltas, or if the buffers
			 * couldn't be created.
			 */
			B3D_EXPORT const TShared<MorphShapeBuffers>& GetMorphShapeBuffers() const;

			/**
			 * Returns true if the mesh can be used as ray tracing geometry: it has MeshFlag::SupportsRayTracing, isn't MeshFlag::Dynamic, its
			 * vertices and indices are in the formats RayTracingGeometry needs (a warning is logged if they aren't), and the device has
			 * RSC_ACCELERATION_STRUCTURES. Its vertex and index buffers can then be build inputs, and are bindless on devices with bindless
			 * heaps. Becomes false if GetOrCreateRayTracingGeometry() can't create the geometry.
			 */
			bool SupportsRayTracing() const { return mSupportsRayTracing; }

			/**
			 * Returns the ray tracing geometry of the mesh, creating it on first use, or null if the mesh doesn't support ray tracing or has
			 * no triangle list sub-mesh. A write to the mesh marks the geometry as not built.
			 */
			B3D_EXPORT const TShared<RayTracingGeometry>& GetOrCreateRayTracingGeometry();

			/**
			 * Writes vertex and index data. Dynamic meshes discard their previous contents. Use MeshBoundsMode::Preserve
			 * if the bounds are already known. Pass @p commandBuffer to record copies into it instead of the transfer queue.
			 */
			B3D_EXPORT virtual void WriteData(const MeshData& data, MeshBoundsMode boundsMode = MeshBoundsMode::Recalculate, const TShared<GpuCommandBuffer>& commandBuffer = nullptr);

			/**
			 * Reads the current mesh data into the provided @p data parameter. Data buffer needs to be pre-allocated.
			 *
			 * @param	data					Pre-allocated buffer of proper vertex/index format and size where data will be
			 *									read to. You can use Mesh::allocBuffer() to allocate a buffer of a correct
			 *									format and size.
			 * @param	commandBuffer			Command buffer on which to issue a copy operation, in case the internal buffers aren't directly readable.
			 */
			B3D_EXPORT virtual void ReadData(MeshData& data, const TShared<GpuCommandBuffer>& commandBuffer = nullptr);

			/**
			 * Creates a new empty mesh. Created mesh will have no sub-meshes.
			 *
			 * @param	vertexCount			Number of vertices in the mesh.
			 * @param	indexCount			Number of indices in the mesh.
			 * @param	vertexDescription	Vertex description structure that describes how are vertices organized in the
			 *									vertex buffer. When binding a mesh to the pipeline you must ensure vertex
			 *									description at least partially matches the input description of the currently
			 *									bound vertex GPU program.
			 * @param	flags				Flags to control various mesh options.
			 * @param	primitiveType		Determines how should the provided indices be interpreted by the pipeline. Default
			 *									option is a triangle list, where three indices represent a single triangle.
			 * @param	indexType			Size of indices, use smaller size for better performance, however be careful not to
			 *									go over the number of vertices limited by the size.
			 */
			B3D_EXPORT static TShared<Mesh> Create(u32 vertexCount, u32 indexCount, const TShared<VertexDescription>& vertexDescription, MeshFlags flags = MeshFlag::Static | MeshFlag::SupportsRayTracing, DrawOperationType primitiveType = DOT_TRIANGLE_LIST, IndexType indexType = IT_32BIT);

			/**
			 * Creates a mesh and writes any supplied geometry and morph shape deltas. The geometry determines the vertex
			 * layout, index type and both counts when present.
			 */
			B3D_EXPORT static TShared<Mesh> Create(MeshCreateInformation meshCreateInformation, const TShared<const MeshData>& initialData = nullptr, const TShared<const MorphShapeDeltas>& initialMorphShapeDeltas = nullptr);

			/** Creates a mesh with one sub-mesh covering all indices in @p initialData. */
			B3D_EXPORT static TShared<Mesh> Create(const TShared<const MeshData>& initialData, MeshFlags flags = MeshFlag::Static | MeshFlag::SupportsRayTracing, DrawOperationType drawOp = DOT_TRIANGLE_LIST);

		protected:
			friend class b3d::Mesh;

			/** Updates bounds by calculating them from the vertices in the provided mesh data object. */
			B3D_EXPORT void UpdateBounds(const MeshData& meshData);

			/** Creates the morph shape buffers from @p deltas. Logs an error and creates none if @p deltas don't match the mesh. */
			B3D_EXPORT void CreateMorphShapeBuffers(const MorphShapeDeltas& deltas);

			/** Creates empty buffers for morph shape data. Returns null if allocation fails. */
			B3D_EXPORT const TShared<MorphShapeBuffers>& CreateMorphShapeBuffers(u32 deltaCount);

			String mName;

			TShared<VertexData> mVertexData;
			TShared<GpuBuffer> mIndexBuffer;

			TShared<VertexDescription> mVertexDescription;
			MeshFlags mFlags;
			IndexType mIndexType;
			TShared<Skeleton> mSkeleton; // Immutable
			TShared<MorphShapes> mMorphShapes; // Immutable
			TShared<MorphShapeBuffers> mMorphShapeBuffers;
			bool mSupportsRayTracing = false;
			TShared<RayTracingGeometry> mRayTracingGeometry;
		};

		/** @} */
	} // namespace render
} // namespace b3d
