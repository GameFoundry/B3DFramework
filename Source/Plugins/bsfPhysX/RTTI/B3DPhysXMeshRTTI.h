//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPhysXPrerequisites.h"
#include "Reflection/B3DRTTIType.h"
#include "B3DPhysXMesh.h"
#include "FileSystem/B3DDataStream.h"

namespace b3d
{
	/** @cond RTTI */
	/** @addtogroup RTTI-Impl-PhysX
	 *  @{
	 */

	class PhysXMeshRTTI : public TRTTIType<PhysXMesh, IPhysicsMeshImplementation, PhysXMeshRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(mType, 1)
		B3D_RTTI_END_MEMBERS

		RTTIDataBlock GetCookedData(PhysXMesh* obj)
		{
			return RTTIDataBlock(B3DMakeShared<MemoryDataStream>(obj->mCookedData, obj->mCookedDataSize), obj->mCookedDataSize);
		}

		void SetCookedData(PhysXMesh* obj, const RTTIDataBlock& dataBlock)
		{
			obj->mCookedData = (u8*)B3DAllocate(dataBlock.ByteCount);
			obj->mCookedDataSize = dataBlock.ByteCount;

			dataBlock.Stream->Read(obj->mCookedData, dataBlock.ByteCount);
		}

	public:
		PhysXMeshRTTI()
		{
			AddDataBlockField("mCookedData", 0, &PhysXMeshRTTI::GetCookedData, &PhysXMeshRTTI::SetCookedData);
		}

		void OnOperationEnded(PhysXMesh& object, RTTIOperationTypeFlags operationType, RTTIOperationContext& context) override
		{
			if(operationType.IsSet(RTTIOperationType::WriteBit) && !operationType.IsSet(RTTIOperationType::PreExistingObjectBit))
				object.Initialize();
		}

		const String& GetRttiName() override
		{
			static String name = "PhysXMesh";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_PhysXMesh;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<PhysXMesh>();
		}
	};

	/** @} */
	/** @endcond */
} // namespace b3d
