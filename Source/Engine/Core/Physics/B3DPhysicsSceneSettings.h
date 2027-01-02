//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Math/B3DVector3.h"
#include "Scene/B3DSceneSettings.h"

namespace b3d
{
	/** @addtogroup Physics
	 *  @{
	 */

	/** Physics settings that apply to a whole scene. */
	struct B3D_SCRIPT_EXPORT(DocumentationGroup(Physics)) PhysicsSceneSettings : SceneSettings
	{
		B3D_SCRIPT_EXPORT()
		PhysicsSceneSettings() = default;

		/** Acceleration that gravity applies to all objects in the scene, in meters per second squared. */
		B3D_SCRIPT_EXPORT()
		Vector3 Gravity = Vector3(0.0f, -9.81f, 0.0f);

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class PhysicsSceneSettingsRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** @} */
} // namespace b3d
