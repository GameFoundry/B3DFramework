//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Reflection/B3DIReflectable.h"
#include "Script/B3DIScriptExportable.h"

namespace b3d
{
	/** @addtogroup Scene
	 *  @{
	 */

	/**
	 * Base class for settings that apply to a whole scene, and are saved together with it. Derive from it to add settings of your own. The derived type must implement RTTI, be copyable,
	 * and have a default constructor that sets the default values.
	 *
	 * @see		SceneInstance::GetSettings(), SceneInstance::SetSettings()
	 */
	struct B3D_SCRIPT_EXPORT(DocumentationGroup(Scene)) SceneSettings : IReflectable, IScriptExportable
	{
		SceneSettings() = default;
		virtual ~SceneSettings() = default;

		/** @name Internal
		 *  @{
		 */

		/**
		 * Checks if the provided settings have the same type as this object. A scene stores at most one settings object of each type. Override this if different types of settings share the same
		 * RTTI type.
		 */
		B3D_EXPORT virtual bool TypeEquals(const SceneSettings& other) const;

		/** Creates a copy that doesn't share any data with this object. */
		B3D_EXPORT TShared<SceneSettings> Clone() const;

		/** @} */

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class SceneSettingsRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** @} */

	/** @addtogroup Scene-Internal
	 *  @{
	 */

	/** Settings that apply to a whole scene, at most one of each type. Settings are never changed once they are in the collection, only replaced. This makes the collection cheap to copy. */
	class SceneSettingsCollection
	{
	public:
		SceneSettingsCollection() = default;

		/** Returns settings of type @p T, or the default values if there are none. The reference is valid until settings of that type are set again. */
		template <class T>
		const T& Get() const
		{
			static const T kDefault{};

			const SceneSettings* const foundSettings = Find(kDefault);
			return foundSettings != nullptr ? static_cast<const T&>(*foundSettings) : kDefault;
		}

		/** Stores a copy of the settings, which replaces existing settings of the same type. */
		template <class T>
		void Set(const T& settings)
		{
			static_assert(!std::is_same_v<T, SceneSettings>, "Provide the settings as their exact type, otherwise their values are lost.");
			SetShared(B3DMakeShared<T>(settings));
		}

		/** Returns settings of the same type as @p type, or null if there are none. */
		B3D_EXPORT const SceneSettings* Find(const SceneSettings& type) const;

		/** Same as Set(), but stores the provided object instead of a copy. It must not be changed afterwards. */
		B3D_EXPORT void SetShared(const TShared<SceneSettings>& settings);

		/** Removes settings that were deserialized as null because their type isn't registered. Must be called after deserialization. Returns the number of removed settings. */
		u32 RemoveUnknown() { return (u32)std::erase(mSettings, nullptr); }

	private:
		friend class SceneRTTI;

		Vector<TShared<SceneSettings>> mSettings;
	};

	/** @} */
} // namespace b3d
