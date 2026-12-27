//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "GUI/B3DGUIInteractable.h"
#include "2D/B3DImageSprite.h"
#include "2D/B3DTextSprite.h"
#include "GUI/B3DGUIContent.h"
#include "GUI/B3DGUISpriteHelper.h"
#include "Utility/B3DEvent.h"

namespace b3d
{
	/** @addtogroup GUI
	 *  @{
	 */

	/**	Base class for a clickable GUI button element. */
	class B3D_SCRIPT_EXPORT(DocumentationGroup(GUI)) GUIClickable : public GUIInteractable
	{
	public:
		/**	Change content displayed by the button. */
		B3D_SCRIPT_EXPORT()
		B3D_EXPORT void SetContent(const GUIContent& content);

		/**	Triggered when button is clicked. */
		B3D_SCRIPT_EXPORT()
		Event<void()> OnClick;

		/**	Triggered when pointer hovers over the button. */
		B3D_SCRIPT_EXPORT()
		Event<void()> OnHover;

		/**	Triggered when pointer that was previously hovering leaves the button. */
		B3D_SCRIPT_EXPORT()
		Event<void()> OnOut;

		/**	Triggered when button is clicked twice in rapid succession. */
		B3D_SCRIPT_EXPORT()
		Event<void()> OnDoubleClick;

		static constexpr const char* kElementType = "button";
	public: // ***** INTERNAL ******
		/** @name Internal
		 *  @{
		 */

		/**
		 * Change the button "on" state. This state determines whether the button uses normal or "on" fields specified in
		 * the GUI style.
		 */
		B3D_EXPORT void SetOnInternal(bool on);

		/**
		 * Retrieves the button "on" state. This state determines whether the button uses normal or "on" fields specified
		 * in the GUI style.
		 */
		B3D_EXPORT bool IsOnInternal() const;

		B3D_EXPORT GUILogicalSize CalculateUnconstrainedOptimalSize() const override;
		B3D_EXPORT u32 GetRenderElementDepthRange() const override;
		StringView GetStyleSheetElement() const override { return kElementType; }

		/** @} */
	protected:
		B3D_EXPORT GUIClickable(const String& styleName, const GUIContent& content, const GUISizeConstraints& sizeConstraints, GUIElementOptions options = GUIElementOption::AcceptsKeyFocus);
		~GUIClickable() override = default;

		B3D_EXPORT void UpdateRenderElements() override;
		B3D_EXPORT bool DoOnMouseEvent(const GUIMouseEvent& event) override;
		B3D_EXPORT bool DoOnCommandEvent(const GUICommandEvent& event) override;
		B3D_EXPORT String GetTooltip() const override;
		B3D_EXPORT void NotifyStyleChanged() override;
		B3D_EXPORT void NotifyStateFlagsChanged() override;

		/**	Retrieves the set of states the button is currently in. */
		GUIElementStates GetState() const { return mStateFlags; }

	protected:
		GUIBackgroundSprite mBackgroundSprite;
		GUIContentSprites mContentSprites;

		GUIContent mContent;
	};

	/** @} */
} // namespace b3d
