//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Navigation/B3DNavigationMesh.h"
#include "Reflection/B3DRTTIType.h"

namespace b3d
{
	/** @cond RTTI */
	/** @addtogroup RTTI-Impl-Engine
	 *  @{
	 */

	class NavigationMeshRTTI : public TRTTIType<NavigationMesh, Resource, NavigationMeshRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(mSettings, 0)
		B3D_RTTI_END_MEMBERS

	public:
		void OnOperationEnded(NavigationMesh& object, RTTIOperationTypeFlags operationType, RTTIOperationContext& context) override
		{
			if(operationType.IsSet(RTTIOperationType::WriteBit) && !operationType.IsSet(RTTIOperationType::PreExistingObjectBit))
				object.Initialize();
		}

		const String& GetRttiName() override
		{
			static String name = "NavigationMesh";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_NavigationMesh;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return NavigationMesh::CreateEmpty();
		}
	};

	/** @} */
	/** @endcond */
} // namespace b3d
