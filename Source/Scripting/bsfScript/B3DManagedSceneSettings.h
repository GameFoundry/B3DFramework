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

	/** Native object of scene settings whose type is defined in script code. The script object holds the values, and ManagedSceneSettingsCollection stores them in a scene. */
	struct B3D_SCRIPT_INTEROP_EXPORT ManagedSceneSettings : SceneSettings
	{
		ManagedSceneSettings() = default;

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class ManagedSceneSettingsRTTI;
		static RTTIType* GetRttiStatic();
		RTTIType* GetRtti() const override;
	};

	/** All settings of a scene whose types are defined in script code. Only stores serialized data, so settings are kept even while their type doesn't exist. */
	struct B3D_SCRIPT_INTEROP_EXPORT ManagedSceneSettingsCollection : SceneSettings
	{
		ManagedSceneSettingsCollection() = default;

		/** Returns settings of the same script type as @p type, or null if there are none. They must not be changed, and must be cloned before they're deserialized. */
		TShared<ManagedSerializableObject> Find(const ManagedSerializableObject& type) const;

		/** Adds settings, which replaces existing settings of the same script type. They must already be serialized, and must not be changed afterwards. */
		void Set(const TShared<ManagedSerializableObject>& settings);

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class ManagedSceneSettingsCollectionRTTI;
		static RTTIType* GetRttiStatic();
		RTTIType* GetRtti() const override;

	private:
		Vector<TShared<ManagedSerializableObject>> mSettings;
	};

	/** @} */
} // namespace b3d
