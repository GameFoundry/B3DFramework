//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "FileSystem/B3DPath.h"
#include "Material/B3DIShaderCookerSource.h"

namespace b3d
{
	/**
	 * Enumerates all the shaders in a folder and the folders nested in it. Looks for *.bsl files and classifies each one
	 * as either a renderer material shader or a regular shader.
	 */
	class ShaderCookerSource final : public IShaderCookerSource
	{
	public:
		/**
		 * @param	shaderFolder		Absolute path to the folder containing the *.bsl shaders to cook.
		 * @param	excludedFolders		Absolute paths to folders to skip, together with everything nested in them.
		 */
		ShaderCookerSource(Path shaderFolder, Vector<Path> excludedFolders);

		void GetItems(Vector<ShaderCookItem>& outItems) override;

		/**
		 * Returns all files in @p folder and the folders nested in it, except the shaders in @p excludedFolders. Shared code in those is
		 * returned, as other shaders can include it.
		 */
		static Vector<Path> GetFiles(const Path& folder, const Vector<Path>& excludedFolders);

	private:
		Path mShaderFolder;
		Vector<Path> mExcludedFolders;
	};
} // namespace b3d
