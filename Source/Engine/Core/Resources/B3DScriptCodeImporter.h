//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Importer/B3DSpecificImporter.h"

namespace b3d
{
	/** @addtogroup Resources-Internal
	 *  @{
	 */

	/**	Imports C# script source code files (.cs). */
	class ScriptCodeImporter : public SpecificImporter
	{
	public:
		B3D_EXPORT bool IsExtensionSupported(const String& ext) const override;
		B3D_EXPORT bool IsMagicNumberSupported(const u8* magicNumPtr, u32 numBytes) const override;
		B3D_EXPORT TShared<Resource> Import(const Path& filePath, TShared<const ImportOptions> importOptions) override;
		B3D_EXPORT TShared<ImportOptions> CreateImportOptions() const override;
	};

	/** @} */
} // namespace b3d
