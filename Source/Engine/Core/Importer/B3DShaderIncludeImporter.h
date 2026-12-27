//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Importer/B3DSpecificImporter.h"

namespace b3d
{
	/** @addtogroup Importer
	 *  @{
	 */

	/**
	 * Importer using for importing GPU program (shader) include files. Include files are just text files ending with
	 * ".bslinc" extension.
	 */
	class ShaderIncludeImporter : public SpecificImporter
	{
	public:
		/** @copydoc SpecificImporter::IsExtensionSupported */
		B3D_EXPORT bool IsExtensionSupported(const String& extension) const;

		/** @copydoc SpecificImporter::IsMagicNumberSupported */
		B3D_EXPORT bool IsMagicNumberSupported(const u8* magicNumber, u32 magicNumberSize) const;

		/** @copydoc SpecificImporter::Import */
		B3D_EXPORT TShared<Resource> Import(const Path& filePath, TShared<const ImportOptions> importOptions);
	};

	/** @} */
} // namespace b3d
