//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "FileSystem/B3DDataStream.h"
#include "Navigation/B3DNavigationChunk.h"
#include "Reflection/B3DRTTIType.h"
#include "RTTI/B3DNavigationSettingsRTTI.h"
#include "RTTI/B3DStdRTTI.h"

namespace b3d
{
	/** @cond RTTI */
	/** @addtogroup RTTI-Impl-Engine
	 *  @{
	 */

	class NavigationChunkRTTI : public TRTTIType<NavigationChunk, Resource, NavigationChunkRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER_NAMED(x, mCoordinates.X, 0)
			B3D_RTTI_MEMBER_NAMED(z, mCoordinates.Z, 1)
			// B3D_RTTI_MEMBER(mSettingsHash, 2)
			// B3D_RTTI_MEMBER(mTileCountPerSide, 3)
			// B3D_RTTI_MEMBER(mAgentCount, 4)
			B3D_RTTI_MEMBER(mTileInputHashes, 5)
			B3D_RTTI_MEMBER(mTileDataEnds, 6)
			B3D_RTTI_MEMBER(mSettings, 8)
		B3D_RTTI_END_MEMBERS

		RTTIDataBlock GetData(NavigationChunk* object)
		{
			return RTTIDataBlock(B3DMakeShared<MemoryDataStream>(object->mData.data(), object->mData.size()), (u32)object->mData.size());
		}

		void SetData(NavigationChunk* object, const RTTIDataBlock& dataBlock)
		{
			object->mData.resize(dataBlock.ByteCount);
			dataBlock.Stream->Read(object->mData.data(), dataBlock.ByteCount);
		}

	public:
		NavigationChunkRTTI()
		{
			AddDataBlockField("mData", 7, &NavigationChunkRTTI::GetData, &NavigationChunkRTTI::SetData);
		}

		void OnOperationEnded(NavigationChunk& object, RTTIOperationTypeFlags operationType, RTTIOperationContext& context) override
		{
			if(operationType.IsSet(RTTIOperationType::WriteBit) && !operationType.IsSet(RTTIOperationType::PreExistingObjectBit))
				object.Initialize();
		}

		const String& GetRttiName() override
		{
			static String name = "NavigationChunk";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_NavigationChunk;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return NavigationChunk::CreateEmpty();
		}
	};

	/** @} */
	/** @endcond */
} // namespace b3d
