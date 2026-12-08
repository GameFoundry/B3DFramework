//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "B3DFrameworkTestSuiteFactory.h"

namespace b3d
{
	class TestSuite;

	/**
	 * Writes a different byte pattern to each face and mip level of @p texture, and waits for the writes to complete. Returns the pixels
	 * written, by the subresource index of their face and mip level (see TextureProperties::MapToSubresourceIndex()).
	 */
	B3D_FRAMEWORK_TESTS_EXPORT Vector<TShared<PixelData>> WriteTexturePattern(Texture& texture);

	/**
	 * Checks that every face and mip level of @p texture, read back from the GPU, holds the bytes of @p expectedPixels, indexed as
	 * WriteTexturePattern() returns them. Checks nothing on the Null backend, which keeps no texture contents.
	 *
	 * @param	testSuite		Test suite to report a failed check to.
	 * @param	texture			Texture to check.
	 * @param	expectedPixels	Pixels each face and mip level of @p texture should hold.
	 */
	B3D_FRAMEWORK_TESTS_EXPORT void CheckTextureHoldsPixels(TestSuite& testSuite, Texture& texture, const Vector<TShared<PixelData>>& expectedPixels);
} // namespace b3d
