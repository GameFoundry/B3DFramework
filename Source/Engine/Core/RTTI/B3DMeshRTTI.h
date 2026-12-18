//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Reflection/B3DRTTIType.h"
#include "Reflection/B3DRTTIPlain.h"
#include "Mesh/B3DMesh.h"
#include "Animation/B3DSkeleton.h"
#include "Animation/B3DMorphShapes.h"
#include "Animation/SkinCache/B3DMorphShapeBuffers.h"
#include "CoreObject/B3DRenderThread.h"
#include "RTTI/B3DFlagsRTTI.h"
#include "RTTI/B3DMathRTTI.h"
#include "RTTI/B3DStdRTTI.h"
#include "RTTI/B3DStreamingDataRTTI.h"

namespace b3d
{
	/** @cond RTTI */
	/** @addtogroup RTTI-Impl-Engine
	 *  @{
	 */

	class B3D_EXPORT MeshStreamingDataRTTI : public TRTTIType<MeshStreamingData, StreamingData, MeshStreamingDataRTTI>
	{
	public:
		const String& GetRttiName() override
		{
			static String name = "MeshStreamingData";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_MeshStreamingData;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return MeshStreamingData::CreateShared(nullptr, nullptr);
		}
	};

	template <>
	struct RTTIPlainType<MeshLevelOfDetailByteCounts> : RTTIPlainTypeHelper<MeshLevelOfDetailByteCounts, TID_MeshLevelOfDetailByteCounts, 1>
	{
		template <class Processor>
		static void RTTIEnumerateFields(MeshLevelOfDetailByteCounts& object, Processor& processor, u8 /*version*/)
		{
			processor(object.IndexByteCount);
			processor(object.VertexStreamByteCounts);
			processor(object.MorphVertexRangeByteCount);
			processor(object.MorphDeltaByteCount);
		}
	};

	class B3D_EXPORT MeshStreamingMetaDataRTTI : public TRTTIType<MeshStreamingMetaData, StreamingMetaData, MeshStreamingMetaDataRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(FirstLevelOfDetail, 0)
			B3D_RTTI_MEMBER_CONTAINER(LevelsOfDetail, 1)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "MeshStreamingMetaData";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_MeshStreamingMetaData;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<MeshStreamingMetaData>();
		}
	};

	class MeshRTTI : public TRTTIType<Mesh, MeshBase, MeshRTTI, IStreamable>
	{
		/** Bulk data of a mesh serialized without SerializationFlag::StreamingData. Older packages also store their meshes' bulk data here. */
		TShared<MeshData> mMeshData;
		TShared<MorphShapeDeltas> mMorphShapeDeltas;

		Bounds mBounds = Bounds::kEmpty;

		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(mVertexDescription, 0)
			B3D_RTTI_MEMBER(mIndexType, 1)
			B3D_RTTI_MEMBER(mFlags, 2)
			B3D_RTTI_GENERATED_MEMBER(mMeshData, 3)
			B3D_RTTI_MEMBER(mSkeleton, 4)
			B3D_RTTI_MEMBER(mMorphShapes, 5)
			B3D_RTTI_GENERATED_MEMBER(mMorphShapeDeltas, 6)
			B3D_RTTI_GENERATED_MEMBER(mBounds, 7)
		B3D_RTTI_END_MEMBERS

	public:
		void OnOperationStarted(Mesh& object, RTTIOperationTypeFlags operationType, RTTIOperationContext& context) override
		{
			if(operationType.IsSet(RTTIOperationType::ReadBit) && operationType != RTTIOperationType::GatherReferences)
			{
				// With the flag set, the caller stores the bulk data in the mesh's StreamingData (see Mesh::CreateStreamingData())
				const bool isBulkDataIncluded = !context.Flags.IsSet(SerializationFlag::StreamingData);
				if(isBulkDataIncluded)
				{
					mMeshData = object.AllocBuffer();
					object.ReadData(mMeshData);
				}

				// Waits for the read of the mesh data. The bounds on the main thread are out of date after a write on the render thread, and the
				// morph shape deltas are read back from the GPU, as the mesh keeps no copy.
				GetRenderThread().PostCommand([this, isBulkDataIncluded, renderProxy = B3DGetRenderProxy(&object)]
				{
					mBounds = renderProxy->GetProperties().Bounds;

					const TShared<render::MorphShapeBuffers>& morphShapeBuffers = renderProxy->GetMorphShapeBuffers();
					if(isBulkDataIncluded && morphShapeBuffers != nullptr)
						mMorphShapeDeltas = morphShapeBuffers->ReadDeltas();
				}, "MeshRTTI::OnOperationStarted", true, object.GetName());
			}
		}

		void OnOperationEnded(Mesh& object, RTTIOperationTypeFlags operationType, RTTIOperationContext& context) override
		{
			if(operationType.IsSet(RTTIOperationType::WriteBit) && !operationType.IsSet(RTTIOperationType::PreExistingObjectBit))
			{
				object.mCPUData = mMeshData;
				object.mMorphShapeDeltas = mMorphShapeDeltas;
				object.mProperties.Bounds = mBounds;
				object.mNeedsInitialUpload = mMeshData == nullptr;

				object.Initialize();
			}
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return Mesh::CreateEmptyShared();
		}

		const String& GetRttiName() override
		{
			static String name = "Mesh";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_Mesh;
		}
	};

	/** @} */
	/** @endcond */
} // namespace b3d
