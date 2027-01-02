//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Testing/B3DTestSuite.h"

namespace b3d
{
	/** Tests settings that are stored in scenes. */
	class SceneSettingsTestSuite : public TestSuite
	{
	public:
		SceneSettingsTestSuite();

	private:
		/** Verifies settings have default values, can be changed, and that they're copied and reported. */
		void TestChangeSettings();
		/** Verifies settings are saved and loaded with a scene, including those with a type from another library. */
		void TestSerialization();
		/** Verifies a scene can be loaded if it has settings of an unknown type. */
		void TestUnknownType();
		/** Verifies settings of a scene are used when it's instantiated, before its components are created. */
		void TestInstantiate();
		/** Verifies settings are saved over those of an existing scene. */
		void TestReplaceContents();
		/** Verifies settings without a known type are copied. */
		void TestClonedSettings();
		/** Verifies settings that share a native type, but aren't of an equal type, are stored separately. */
		void TestSharedNativeType();
		/** Verifies gravity is the one in the settings. */
		void TestGravity();
	};
} // namespace b3d
