//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "B3DManagedSceneSettings.h"
#include "Reflection/B3DRTTIType.h"
#include "RTTI/B3DSceneSettingsRTTI.h"
#include "RTTI/B3DStringRTTI.h"
#include "Serialization/B3DManagedSerializableObject.h"

namespace b3d
{
	/** @cond RTTI */
	/** @addtogroup RTTI-Impl-SEngine
	 *  @{
	 */

	class B3D_SCRIPT_INTEROP_EXPORT ManagedSceneSettingsRTTI : public TRTTIType<ManagedSceneSettings, SceneSettings, ManagedSceneSettingsRTTI>
	{
		TShared<ManagedSerializableObject> mSerializedObjectData;

		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(mNamespace, 0)
			B3D_RTTI_MEMBER(mTypeName, 1)
			B3D_RTTI_GENERATED_MEMBER(mSerializedObjectData, 2)
		B3D_RTTI_END_MEMBERS

	public:
		void OnOperationStarted(ManagedSceneSettings& object, RTTIOperationTypeFlags operationType, RTTIOperationContext& context) override
		{
			if(operationType.IsSet(RTTIOperationType::ReadBit))
			{
				MonoObject* const managedInstance = object.GetManagedInstance();
				mSerializedObjectData = managedInstance != nullptr ? ManagedSerializableObject::CreateFromExisting(managedInstance) : object.mSerializedObjectData;
			}
		}

		void OnOperationEnded(ManagedSceneSettings& object, RTTIOperationTypeFlags operationType, RTTIOperationContext& context) override
		{
			if(operationType.IsSet(RTTIOperationType::WriteBit))
				object.mSerializedObjectData = mSerializedObjectData;
		}

		const String& GetRttiName() override
		{
			static String name = "ManagedSceneSettings";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_ManagedSceneSettings;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<ManagedSceneSettings>();
		}
	};

	/** @} */
	/** @endcond */
} // namespace b3d
