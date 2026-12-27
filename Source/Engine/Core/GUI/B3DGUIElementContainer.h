//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "GUI/B3DGUIInteractable.h"

namespace b3d
{
	/** @addtogroup GUI
	 *  @{
	 */

	/** Base for GUI elements that combine multiple GUI elements into one more complex element. */
	class GUIElementContainer : public GUIInteractable
	{
	public:
		virtual ~GUIElementContainer() = default;

		/** @copydoc GUIElement::SetFocus */
		B3D_EXPORT void SetFocus(bool enabled, bool clear = false) override;

		StringView GetStyleSheetElement() const override { return "container"; }

	protected:
		B3D_EXPORT GUIElementContainer(const GUISizeConstraints& dimensions, const char* style, GUIElementOptions options = GUIElementOptions(0));
		B3D_EXPORT GUIElementContainer(const GUISizeConstraints& dimensions, const String& style = StringUtility::kBlank, GUIElementOptions options = GUIElementOptions(0));

		B3D_EXPORT GUILogicalSize CalculateUnconstrainedOptimalSize() const override;
		B3D_EXPORT bool DoOnCommandEvent(const GUICommandEvent& ev) override;

		GUIInteractable* mFocusElement = nullptr;

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class GUIElementContainerRTTI;

		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** @} */
} // namespace b3d
