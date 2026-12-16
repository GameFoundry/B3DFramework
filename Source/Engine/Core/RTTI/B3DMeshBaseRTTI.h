//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Reflection/B3DRTTIType.h"
#include "Reflection/B3DRTTIPlain.h"
#include "Mesh/B3DMeshBase.h"
#include "RTTI/B3DMathRTTI.h"
#include "RTTI/B3DSubmeshRTTI.h"

namespace b3d
{
	/** @cond RTTI */
	/** @addtogroup RTTI-Impl-Engine
	 *  @{
	 */


	class MeshBaseRTTI : public TRTTIType<MeshBase, Resource, MeshBaseRTTI>
	{
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER_NAMED(VertexCount, mProperties.VertexCount, 0)
			B3D_RTTI_MEMBER_NAMED(IndexCount, mProperties.IndexCount, 1)
			B3D_RTTI_MEMBER_CONTAINER_NAMED(SubMeshes, mProperties.SubMeshes, 2)
			B3D_RTTI_MEMBER_NAMED(Bounds, mProperties.Bounds, 3)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "MeshBase";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_MeshBase;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			B3D_ASSERT(false && "Cannot instantiate an abstract class.");
			return nullptr;
		}
	};

	/** @} */
	/** @endcond */
} // namespace b3d
