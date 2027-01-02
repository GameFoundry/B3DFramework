//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "Scene/B3DSceneSettings.h"

namespace b3d
{
	/** @addtogroup bsfScript
	 *  @{
	 */

	/**
	 * Scene settings whose type is defined in script code. Values are kept if script assemblies are reloaded or the type no longer exists, unless the settings have a script object. Use Clone() to create a
	 * copy without one.
	 */
	struct B3D_SCRIPT_INTEROP_EXPORT ManagedSceneSettings : SceneSettings
	{
		ManagedSceneSettings() = default;

		/** Creates settings of the provided script type. */
		ManagedSceneSettings(const String& typeNamespace, const String& typeName)
			: mNamespace(typeNamespace), mTypeName(typeName)
		{ }

		// The values can be in the script object, which is only copied by Clone()
		ManagedSceneSettings(const ManagedSceneSettings&) = delete;
		ManagedSceneSettings& operator=(const ManagedSceneSettings&) = delete;

		bool TypeEquals(const SceneSettings& other) const override;

		/** Returns the script object that has the values, or null if it wasn't created. */
		MonoObject* GetManagedInstance() const;

		/** Returns the namespace of the script type. */
		const String& GetManagedNamespace() const { return mNamespace; }

		/** Returns the name of the script type, without the namespace. */
		const String& GetManagedTypeName() const { return mTypeName; }

		/** Assigns the values to a newly created script object, which must be of the type described by @p objectInformation. Must be called once the script object is associated with these settings. */
		void MoveValuesToScriptObject(MonoObject* scriptObject, const TShared<ManagedObjectInfo>& objectInformation);

	private:
		String mNamespace;
		String mTypeName;
		TShared<ManagedSerializableObject> mSerializedObjectData; /**< Values to assign to the script object once it's created. Null afterwards. */

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class ManagedSceneSettingsRTTI;
		static RTTIType* GetRttiStatic();
		RTTIType* GetRtti() const override;
	};

	/** @} */
} // namespace b3d
