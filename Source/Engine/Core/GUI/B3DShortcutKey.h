//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Input/B3DInputFwd.h"

namespace b3d
{
	/** @addtogroup GUI-Internal
	 *  @{
	 */

	/** A key combination that is used for triggering keyboard shortcuts. Contains a button code and an optional modifier. */
	struct ShortcutKey
	{
		struct Hash
		{
			B3D_EXPORT size_t operator()(const ShortcutKey& x) const;
		};

		struct Equals
		{
			B3D_EXPORT bool operator()(const ShortcutKey& a, const ShortcutKey& b) const;
		};

		ShortcutKey() = default;
		B3D_EXPORT ShortcutKey(ButtonModifier modifier, ButtonCode code);

		/**	Checks is the shortcut button and modifier combination valid. */
		bool IsValid() const { return Button != ButtonCode::Unassigned; }

		/**	Returns a readable name of the shortcut key (for example "Shift + F"). */
		B3D_EXPORT String GetName() const;

		ButtonModifier Modifier = ButtonModifier::None;
		ButtonCode Button = ButtonCode::Unassigned;

		B3D_EXPORT static const ShortcutKey kNone;
	};

	/** @} */
} // namespace b3d
