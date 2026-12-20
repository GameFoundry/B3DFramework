//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Reflection/B3DRTTIType.h"
#include "RTTI/B3DStringRTTI.h"
#include "Animation/B3DMorphShapes.h"
#include "RTTI/B3DStdRTTI.h"

namespace b3d
{
	/** @cond RTTI */
	/** @addtogroup RTTI-Impl-Engine
	 *  @{
	 */

	class B3D_EXPORT MorphShapeRTTI : public TRTTIType<MorphShape, IReflectable, MorphShapeRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(mName, 0)
			B3D_RTTI_MEMBER(mWeight, 1)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "MorphShape";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_MorphShape;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<MorphShape>();
		}
	};

	class B3D_EXPORT MorphChannelRTTI : public TRTTIType<MorphChannel, IReflectable, MorphChannelRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(mName, 0)
			B3D_RTTI_MEMBER_CONTAINER(mShapes, 1)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "MorphChannel";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_MorphChannel;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return MorphChannel::CreateEmpty();
		}
	};

	class B3D_EXPORT MorphShapesRTTI : public TRTTIType<MorphShapes, IReflectable, MorphShapesRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER_CONTAINER(mChannels, 0)
			B3D_RTTI_MEMBER(mVertexCount, 1)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "MorphShapes";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_MorphShapes;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return MorphShapes::CreateEmpty();
		}
	};

	class B3D_EXPORT MorphShapeDeltasRTTI : public TRTTIType<MorphShapeDeltas, GpuResourceData, MorphShapeDeltasRTTI>
	{
	private:
		// Inline meshes store two arrays. Streaming data uses the packed GPU buffer directly.
		Vector<u32> mVertexRanges;
		Vector<u8> mDeltas;

		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_GENERATED_MEMBER(mVertexRanges, 0)
			B3D_RTTI_GENERATED_MEMBER(mDeltas, 1)
			B3D_RTTI_MEMBER(mShapeCount, 2)
		B3D_RTTI_END_MEMBERS

	public:
		void OnOperationStarted(MorphShapeDeltas& object, RTTIOperationTypeFlags operationType, RTTIOperationContext& context) override
		{
			if(operationType.IsSet(RTTIOperationType::ReadBit) && operationType != RTTIOperationType::GatherReferences)
			{
				const TArrayView<u32> ranges = object.GetVertexRanges();
				const TArrayView<u8> deltas = object.GetDeltas();

				mVertexRanges.assign(ranges.Data(), ranges.Data() + ranges.Size());
				mDeltas.assign(deltas.Data(), deltas.Data() + deltas.Size());
			}
		}

		void OnOperationEnded(MorphShapeDeltas& object, RTTIOperationTypeFlags operationType, RTTIOperationContext& context) override
		{
			if(operationType.IsSet(RTTIOperationType::WriteBit))
			{
				if(!B3D_ENSURE(!mVertexRanges.empty() && mDeltas.size() % MorphShapeDeltas::kDeltaSize == 0 && mVertexRanges.size() * sizeof(u32) + mDeltas.size() <= ~0u))
					return;

				object.mVertexCount = (u32)mVertexRanges.size() - 1;
				object.mDeltaCount = (u32)mDeltas.size() / MorphShapeDeltas::kDeltaSize;
				object.AllocateInternalBuffer();

				memcpy(object.GetData(), mVertexRanges.data(), mVertexRanges.size() * sizeof(u32));
				if(!mDeltas.empty())
					memcpy(object.GetDeltas().Data(), mDeltas.data(), mDeltas.size());
			}
		}

		const String& GetRttiName() override
		{
			static String name = "MorphShapeDeltas";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_MorphShapeDeltas;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeSharedFromExisting(new(B3DAllocate<MorphShapeDeltas>()) MorphShapeDeltas());
		}
	};

	/** @} */
	/** @endcond */
} // namespace b3d
