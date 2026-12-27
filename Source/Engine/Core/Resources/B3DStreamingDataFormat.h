//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "String/B3DStringID.h"

namespace b3d
{
	/** @addtogroup Resources
	 *  @{
	 */

	/**
	 * Identifies how StreamingData store a resource's bulk data, by name. Whoever creates data in a format and whoever loads it agree on its
	 * name. The default is the generic format, which loads on every platform and device.
	 */
	struct StreamingDataFormat
	{
		StreamingDataFormat() = default;

		/** @param	name	Name of the format. Must not be empty, and may only contain letters and digits. */
		explicit StreamingDataFormat(const StringID& name)
			: Name(name)
		{
			B3D_ASSERT(!name.Empty());
		}

		/** Returns true if this is the generic format. */
		bool IsGeneric() const { return Name.Empty(); }

		bool operator==(const StreamingDataFormat& other) const = default;

		StringID Name; /**< Empty for the generic format. */
	};

	/** @} */
} // namespace b3d
