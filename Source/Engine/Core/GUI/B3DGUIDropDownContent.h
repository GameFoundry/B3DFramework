//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "GUI/B3DGUIElementContainer.h"
#include "GUI/B3DGUIDropDownMenu.h"

namespace b3d
{
	/** @addtogroup GUI
	 *  @{
	 */

	/**	GUI element that is used for representing entries in a drop down menu. */
	class GUIDropDownContent : public GUIElementContainer
	{
		/**	Contains various GUI elements used for displaying a single menu entry. */
		struct VisibleElement
		{
			u32 SequentialIndex = 0;
			GUILayout* Layout = nullptr;
			GUIClickable* UnderlayButton = nullptr;
			GUIClickable* Button = nullptr;
			GUITexture* Separator = nullptr;
		};

	public:
		/** Returns type name of the GUI element used for finding GUI element styles.  */
		B3D_EXPORT static const String& GetGuiTypeName();

		/**
		 * Creates a new drop down contents element.
		 *
		 * @param	parent			Parent sub-menu that owns the drop down contents.
		 * @param	dropDownData	Data that will be used for initializing the child entries.
		 * @param	style			Optional style to use for the element. Style will be retrieved from GUISkin of the
		 *							GUIWidget the element is used on. If not specified default button style is used.
		 */
		B3D_EXPORT static GUIDropDownContent* Create(GUIDropDownMenu::DropDownSubMenu* parent, const GUIDropDownData& dropDownData, const String& style = StringUtility::kBlank);

		/**
		 * Creates a new drop down contents element.
		 *
		 * @param	parent			Parent sub-menu that owns the drop down contents.
		 * @param	dropDownData	Data that will be used for initializing the child entries.
		 * @param	options			Options that allow you to control how is the element positioned and sized.
		 *							This will override any similar options set by style.
		 * @param	style			Optional style to use for the element. Style will be retrieved from GUISkin of the
		 *							GUIWidget the element is used on. If not specified default button style is used.
		 */
		B3D_EXPORT static GUIDropDownContent* Create(GUIDropDownMenu::DropDownSubMenu* parent, const GUIDropDownData& dropDownData, const GUIOptions& options, const String& style = StringUtility::kBlank);

		/**
		 * Changes the range of the displayed elements.
		 *
		 * @note	This must be called at least once after creation.
		 */
		B3D_EXPORT void SetRange(u32 start, u32 end);

		/**	Returns height of a menu element at the specified index, in pixels. */
		B3D_EXPORT GUILogicalUnit GetElementHeight(u32 index) const;

		/**
		 * Enables or disables keyboard focus. When keyboard focus is enabled the contents will respond to keyboard events.
		 */
		B3D_EXPORT void SetKeyboardFocus(bool focus);

		static constexpr const char* kToggleStyleClass = "Toggle";
		static constexpr const char* kButtonStyleClass = "DropDownEntryButton";
		static constexpr const char* kExpandArrowStyleClass = "DropDownEntryExpandButtonArrow";
		static constexpr const char* kSeparatorStyleClass = "DropDownEntrySeparator";
		static constexpr const char* kUnderlayStyleClass = "DropDownEntryUnderlay";

	protected:
		B3D_EXPORT GUIDropDownContent(GUIDropDownMenu::DropDownSubMenu* parent, const GUIDropDownData& dropDownData, const String& style, const GUISizeConstraints& dimensions);

		/**	Get localized name of a menu item element with the specified index. */
		B3D_EXPORT HString GetElementLocalizedName(u32 index) const;

		B3D_EXPORT GUILogicalSize CalculateUnconstrainedOptimalSize() const override;
		B3D_EXPORT void UpdateLayoutForChildren() override;
		B3D_EXPORT bool DoOnCommandEvent(const GUICommandEvent& ev) override;
		B3D_EXPORT bool DoOnMouseEvent(const GUIMouseEvent& ev) override;

		/**
		 * Marks the element with the specified index as selected.
		 *
		 * @param	index	Index of the displayed element (indexing visible elements).
		 */
		B3D_EXPORT void SetSelected(u32 index);

		/**
		 * Selects the next available non-separator entry.
		 *
		 * @param	startIndex	Index of the menu element.
		 */
		B3D_EXPORT void SelectNext(u32 startIndex);

		/**
		 * Selects the previous available non-separator entry.
		 *
		 * @param	startIndex	Index of the menu element.
		 */
		B3D_EXPORT void SelectPrevious(u32 startIndex);

		GUIDropDownData mDropDownData;
		Vector<bool> mStates;
		Vector<VisibleElement> mVisibleElements;
		u32 mSelectedIdx;
		u32 mRangeStart, mRangeEnd;
		GUIDropDownMenu::DropDownSubMenu* mParent;
		bool mKeyboardFocus;
		bool mIsToggle;
	};

	/** @} */
} // namespace b3d
