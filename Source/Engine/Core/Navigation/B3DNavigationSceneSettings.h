//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Navigation/B3DNavigationSettings.h"
#include "Scene/B3DSceneSettings.h"

namespace b3d
{
	/** @addtogroup Navigation
	 *  @{
	 */

	/** Navigation settings that apply to a whole scene. */
	struct B3D_SCRIPT_EXPORT(DocumentationGroup(Navigation)) NavigationSceneSettings : SceneSettings
	{
		/** Creates settings with a single agent that has default values. */
		B3D_SCRIPT_EXPORT()
		B3D_EXPORT NavigationSceneSettings();

		/** Settings that all navigation of the scene must be built with. Changing them removes the navigation that is in the scene, and it must be built again. */
		B3D_SCRIPT_EXPORT()
		NavigationSettings BuildSettings;

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class NavigationSceneSettingsRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** @} */
} // namespace b3d
