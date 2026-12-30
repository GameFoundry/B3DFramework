//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "Testing/B3DTestSuite.h"

namespace b3d
{
	class ComponentTestSuite : public TestSuite
	{
	public:
		ComponentTestSuite();

	private:
		/** Verifies a component saved as disabled is disabled once loaded, and can then be enabled. */
		void TestDisabledComponentClone();
		/** Verifies a component added to an inactive scene object becomes enabled together with the scene object. */
		void TestAddComponentToInactiveSceneObject();
		/** Verifies a light keeps its attenuation radius when loaded, unless the radius is calculated automatically. */
		void TestLightAttenuationRadiusClone();
	};
} // namespace b3d
