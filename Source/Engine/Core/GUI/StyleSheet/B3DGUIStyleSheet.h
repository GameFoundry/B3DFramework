//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "GUI/B3DGUIContent.h"
#include "GUI/B3DGUIInteractable.h"
#include "Image/B3DColor.h"
#include "Resources/B3DResource.h"
#include "Text/B3DFontFace.h"
#include "Utility/B3DBitfield.h"
#include "Utility/B3DRectOffset.h"
#include "2D/B3DTextSprite.h"

namespace b3d
{
	/** @addtogroup GUI-Internal
	 *  @{
	 */

	/** GUI element border style. */
	enum class GUIBorderElementStyle
	{
		None, /**< No border. */
		Solid /**< Border with a solid color. */
	};

	/** Type of selector in a style sheet. Selectors determine to which GUI elements does a style apply to. */
	enum class GUIStyleSheetSelectorType
	{
		Element, /**< Selector applies to entire type of GUI elements (e.g. button, input box, etc.), */
		Class, /**< Selector applies to a set of GUI elements given a particular class name. */
		Id, /**< Selector applies only to a particular GUI element with the specific ID. */
		PseudoClass, /**< Similar to class, except the GUI element class is not set explicitly by the user, but is instead set by the runtime. */
		PseudoElement, /**< Similar to element, except the GUI element is not created explicitly by the user, but is instead created by the runtime. */
	};

	/** Determines if and how text wraps to a new line if it doesn't fit on a single line. */
	enum class GUIWordWrapMode
	{
		None,
		WrapWord
		// For later: BreakWord, flag for Ellipis, etc.
	};

	/** Possible values of the style-sheet 'visibility' property. */
	enum class GUIElementVisibility
	{
		Visible,
		Hidden
	};

	/** All possible properties in a GUI style sheet. See GUIStyleSheetStateStyle for their descriptions. */
	enum class GUIStyleSheetPropertyType
	{
		Undefined,

		Width,
		Height,
		MinWidth,
		MinHeight,
		MaxWidth,
		MaxHeight,

		Margin,
		MarginTop,
		MarginBottom,
		MarginLeft,
		MarginRight,

		Padding,
		PaddingTop,
		PaddingBottom,
		PaddingLeft,
		PaddingRight,

		Color,
		Opacity,
		BackgroundColor,
		BackgroundImage,
		Visibility,

		TextAlign,
		VerticalAlign,
		FontFamily,
		FontSize,
		FontWeight,
		FontStyle,
		LineHeight,
		LetterSpacing,
		WordWrap,

		Border,
		BorderStyle,
		BorderWidth,
		BorderColor,

		BorderTop,
		BorderTopStyle,
		BorderTopWidth,
		BorderTopColor,

		BorderBottom,
		BorderBottomStyle,
		BorderBottomWidth,
		BorderBottomColor,

		BorderLeft,
		BorderLeftStyle,
		BorderLeftWidth,
		BorderLeftColor,

		BorderRight,
		BorderRightStyle,
		BorderRightWidth,
		BorderRightColor,

		BorderRadius,
		BorderTopLeftRadius,
		BorderTopRightRadius,
		BorderBottomLeftRadius,
		BorderBottomRightRadius,

		Count,
	};

	/** Style information for a single border side (left, right, top or bottom). */
	struct GUIStyleSheetBorderElement
	{
		float Width = 0.0f; /**< Size of the border in logical pixel units. May be fractional. Zero means no border. */
		Color Color; /**< Color of the border. */
		GUIBorderElementStyle Style = GUIBorderElementStyle::Solid; /**< Style how to render the border. */

		bool operator==(const GUIStyleSheetBorderElement& other) const
		{
			return Width == other.Width && Color == other.Color && Style == other.Style;
		}

		/** Returns the width of the border in logical pixel units, or zero if the border isn't visible. */
		float GetLogicalWidth() const { return Style != GUIBorderElementStyle::None ? Width : 0.0f; }

		/**
		 * Returns the width of the border as drawn, in physical pixels at the provided DPI scale, or zero if the border isn't
		 * visible. Visible borders are snapped down to whole pixels but are always at least one pixel wide.
		 */
		float GetPhysicalWidth(float scale) const
		{
			const float width = GetLogicalWidth() * scale;
			if(width <= 0.0f)
				return 0.0f;

			// Small bias keeps e.g. 2 * 1.5 from flooring to 2 due to floating point error
			return std::max(1.0f, std::floor(width + 0.001f));
		}
	};

	/** If multiple selectors are provided for a style sheet, this is used for determining their relationship. */
	enum class GUIStyleSheetCombinatorType
	{
		None, /*< No combinator, the selector applies to the GUI element directly matching the selector. */
		AncestorOf, /**< GUI element we're looking up the selector for, must have an ancestor matching this selector. */
		ParentOf, /**< GUI element we're looking up the selector for, must have a direct parent matching this selector. */
	};

	/** Determines to which GUI elements a particular style will be applied to. */
	struct GUIStyleSheetSelector
	{
		GUIStyleSheetSelector() = default;
		GUIStyleSheetSelector(const String& name, GUIStyleSheetSelectorType selectorType, GUIStyleSheetCombinatorType combinatorType)
			: Name(name), SelectorType(selectorType), CombinatorType(combinatorType)
		{ }

		String Name;
		GUIStyleSheetSelectorType SelectorType = GUIStyleSheetSelectorType::Id;
		GUIStyleSheetCombinatorType CombinatorType = GUIStyleSheetCombinatorType::None;

		/** Checks does the selector match the provided GUI element. */
		B3D_EXPORT bool IsMatching(const GUIRenderable& element, StringView pseudoElement = "", StringView pseudoClass = "", bool ignorePseudoClass = false) const;

		/** Checks does the selector matches a GUI element with the provided type/class/id/pseudo-element/pseudo-class. */
		B3D_EXPORT bool IsMatching(StringView elementType, StringView elementClass = "", StringView elementId = "", StringView pseudoElement = "", StringView pseudoClass = "", bool ignorePseudoClass = false) const;

		/**
		 * Returns the element state a pseudo-class selector requires.
		 *
		 * @param	name		Name of the pseudo-class, without the leading colon.
		 * @param	outState	State the pseudo-class maps to. Note `normal` maps to GUIElementState::Normal, which is
		 *						zero and therefore always considered set.
		 * @return				True if the name is a known pseudo-class. Rulesets using an unknown pseudo-class never apply.
		 */
		B3D_EXPORT static bool TryGetPseudoClassState(StringView name, GUIElementStates& outState);
	};

	/** List of all selectors on a particular GUI style sheet. */
	struct GUIStyleSheetSelectorList
	{
		TInlineArray<GUIStyleSheetSelector, 4> Selectors;

		/** Checks does the selector match the provided GUI element. */
		B3D_EXPORT bool IsMatching(const GUIRenderable& element, StringView pseudoElement = "", StringView pseudoClass = "", bool ignorePseudoClass = false) const;

		/** Checks does the selector match a GUI element with provided type/class/id/pseudo-element/pseudo-class. It is assumed the GUI element has no parents. */
		B3D_EXPORT bool IsMatching(StringView elementType, StringView elementClass = "", StringView elementId = "", StringView pseudoElement = "", StringView pseudoClass = "", bool ignorePseudoClass = false) const;

		/** Returns a unique name that represents all the selectors in the list. */
		B3D_EXPORT const String& GetUniqueName() const;

		/** Calculates the weight that determines selector specificity, with higher values resulting in more specific selectors (e.g. id selector is more specific than class). */
		B3D_EXPORT u32 CalculateSpecificity() const;

		/**
		 * Returns the states the element the selectors apply to (the right-most compound selector) must be in. Pseudo-classes
		 * on ancestors are not included, as they are resolved while matching.
		 *
		 * @param	outStates	States the element must be in.
		 * @return				False if any pseudo-class on the element is not a known state, in which case the selectors
		 *						never apply.
		 */
		B3D_EXPORT bool TryGetSubjectStates(GUIElementStates& outStates) const;

	private:
		mutable String mCachedUniqueName;
	};

	/** Style rule for a particular state of a GUI element (e.g. normal, hover, focused, disabled, etc.). */
	struct GUIStyleSheetRules : public IReflectable
	{
		String PseudoClass; /**< Pseudo-class the rule is applied to, if any. */

		RectOffset Margins; /**< Empty space around the GUI element outside of the border. In logical pixel units.*/
		RectOffset Padding; /**< Empty space within the GUI element inside the border. In logical pixel units. */

		Size2UI Size = Size2UI::kZero; /**< Size of the GUI element contents in logical pixel units. Total size of the GUI element will be determined by content size, padding, border width and margins. */
		Size2UI MinimumSize = Size2UI::kZero; /**< If non-zero, GUI element size will expand to fill the available area, respecting the minimum and (optionally) maximum size. In logical pixel units. */
		Size2UI MaximumSize = Size2UI::kZero; /**< If non-zero, GUI element size will expand to fill the available area, respecting the maximum and (optionally) minimum size. In logical pixel units. */

		Color BackgroundColor = Color::kZero; /**< Color of the GUI element background. Transparent unless a rule sets it, so an element whose rules never mention a background doesn't paint one (matching CSS). */
		Color Color; /**< Color of the GUI element contents (usually text or icon). */
		float Opacity = 1.0f; /**< Opacity of the GUI element. This value will affect all aspects of the GUI element (border, background and contents). In range [0, 1]. */

		HSpriteImage BackgroundImage; /**< Image to render as the background. */
		GUIElementVisibility Visibility = GUIElementVisibility::Visible; /**< Determines if the element should be displayed or not. */

		GUIStyleSheetBorderElement BorderLeft; /**< Style information for the left border. */
		GUIStyleSheetBorderElement BorderRight; /**< Style information for the right border. */
		GUIStyleSheetBorderElement BorderTop; /**< Style information for the top border. */
		GUIStyleSheetBorderElement BorderBottom; /**< Style information for the bottom border. */

		float BorderTopLeftRadius = 0.0f; /**< Radius of the top left border corner, if rounded corners are desired. In logical pixel units. */
		float BorderTopRightRadius = 0.0f; /**< Radius of the top right border corner, if rounded corners are desired. In logical pixel units. */
		float BorderBottomLeftRadius = 0.0f; /**< Radius of the bottom left border corner, if rounded corners are desired. In logical pixel units. */
		float BorderBottomRightRadius = 0.0f; /**< Radius of the bottom right border corner, if rounded corners are desired. In logical pixel units. */

		HFontFamily FontFamily; /**< Font family to render the text contents of the GUI element with. */
		FontWeight FontWeight = FontWeight::Normal; /**< Weight of the font family face to render the text with. */
		FontSlant FontSlant = FontSlant::Normal; /**< Slant of the font family face to render the text with. */
		float FontSize = 8.0f; /**< Font size to render the text contents of the GUI element with, in logical point units. */
		float LineHeight = 1.0f; /**< Multiplier applied to the line height reported by the font. */
		float LetterSpacing = 0.0f; /**< Extra space inserted after every character, in logical pixel units. Negative values tighten the text. */
		GUIHorizontalTextAlignment HorizontalTextAlignment = GUIHorizontalTextAlignment::Left; /**< Determines horizontal alignment of text within the GUI element. */
		GUIVerticalTextAlignment VerticalTextAlignment = GUIVerticalTextAlignment::Middle; /**< Determines vertical alignment of text within the GUI element. */
		GUIWordWrapMode WordWrap = GUIWordWrapMode::None; /**< Determines if text wraps when it doesn't fit in a single line. */

		/**
		 * Returns the font face the text should be rendered with. This is the face of the assigned family that best matches
		 * the requested weight and slant, which may be a substitute when the family provides no exact match.
		 */
		B3D_NO_RREF B3D_EXPORT const HFont& GetFont() const;

		/**
		 * Returns the space reserved by the visible borders on each side, in logical pixel units. Each side is rounded to
		 * whole pixels separately, as layout works in whole logical pixels.
		 */
		RectOffset GetBorderInsets() const
		{
			return RectOffset(
				Math::RoundToI32(BorderLeft.GetLogicalWidth()), Math::RoundToI32(BorderRight.GetLogicalWidth()),
				Math::RoundToI32(BorderTop.GetLogicalWidth()), Math::RoundToI32(BorderBottom.GetLogicalWidth()));
		}

		/** Returns the typographic controls to apply on top of the font's own metrics, scaled from logical to physical units by @p scale. */
		TextMetrics GetTextMetrics(float scale = 1.0f) const { return TextMetrics{ LineHeight, LetterSpacing * scale }; }

		static constexpr u32 kPropertyDWordCount = Math::DivideAndRoundUp((u32)GUIStyleSheetPropertyType::Count, (u32)sizeof(u32) * 8);
		TBitfield<InlineContainerAllocator<kPropertyDWordCount>> OverridenProperties; /**< Bit for each property that is different than the default will be set. Used for determining which properties to override from parent rule. */

		/**	Default style that may be used when no other is available. */
		B3D_EXPORT static TShared<GUIStyleSheetRules> kDefault;

		B3D_EXPORT GUIStyleSheetRules();

		/** Overrides all the properties of this style with the set properties from @p other style. */
		B3D_EXPORT void Override(const GUIStyleSheetRules& other);

		/** Returns true if that property has been assigned. If false the property is using the default value. */
		bool IsPropertySet(GUIStyleSheetPropertyType property) const { return OverridenProperties[(u32)property]; }

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		friend class GUIStyleSheetRuleRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** Contains a set of rules for a particular selector. */
	struct GUIStyleSheetRuleset : public IReflectable
	{
		GUIStyleSheetRuleset() = default;

		GUIStyleSheetSelectorList SelectorList; /**< List of selectors that determines which GUI elements this ruleset applies to. */
		GUIStyleSheetRules Rules; /**< Properties and their values. */

		/**	Default value that may be used when no other is available. */
		B3D_EXPORT static TShared<const GUIStyleSheetRuleset> kDefault;
	private:

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		friend class GUIStyleSheetRulesetRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** Contains a set of rulesets for all states that are commonly changing on a GUI element (e.g. hover, focused, checked, active, etc.). */
	struct GUIStyleSheetStateRulesets
	{
		struct StyleSheetRulesetIndices
		{
			WeakSPtr<const GUIStyleSheet> StyleSheet; /**< Style sheet holding the rules that are being referenced. */
			TArray<u32> RulesetIndices; /**< Maps into the mRulesets array in GUIStyleSheet. */
		};

		B3D_EXPORT bool operator==(const GUIStyleSheetStateRulesets& other) const;
		B3D_EXPORT u64 GenerateHash() const;

		/**
		 * Builds a ruleset matching the provided GUI element state flags. Rulesets are cached internally, so future calls with the same parameters
		 * will just perform a lookup for an exiting ruleset.
		 *
		 * @param	state				State flags to build the ruleset for.
		 * @param	inheritedRules		Optional rules to inherit the initial set of values from.
		 * @return						Build ruleset, or one returned from the internal cache.
		 */
		B3D_EXPORT TShared<const GUIStyleSheetRuleset> BuildStateRuleset(GUIElementStates state, const GUIStyleSheetRules* inheritedRules = nullptr) const;

		/** Drops the state flags that cannot apply together, so that mutually exclusive states resolve to a single, predictable look. */
		B3D_EXPORT static GUIElementStates NormalizeState(GUIElementStates state);

		TInlineArray<StyleSheetRulesetIndices, 4> StyleSheets;

		/**	Default value that may be used when no other is available. */
		B3D_EXPORT static TShared<const GUIStyleSheetStateRulesets> kDefault;

	private:
		/** Key used for looking up cached rulesets. */
		struct RulesetKey
		{
			RulesetKey(GUIElementStates stateFlags = GUIElementState::Normal, u64 inheritedStateId = 0)
				: StateFlags(stateFlags), InheritedStateId(inheritedStateId)
			{ }

			GUIElementStates StateFlags;
			u64 InheritedStateId;

			bool operator==(const RulesetKey& other) const { return StateFlags == other.StateFlags && InheritedStateId == other.InheritedStateId; }
			u64 GenerateHash() const;
		};

		mutable TUnorderedMap<RulesetKey, TShared<GUIStyleSheetRuleset>> mCachedRulesets;
	};

	/** @} */

	/** @addtogroup GUI
	 *  @{
	 */

	/**
	 * Contains rulesets that determine how are GUI elements displayed. GUI elements will perform lookup into the style sheet
	 * based on the element type, element ID, current element state and other properties.
	 */
	class GUIStyleSheet : public Resource, public std::enable_shared_from_this<GUIStyleSheet>
	{
	public:
		B3D_EXPORT GUIStyleSheet(TArray<GUIStyleSheetRuleset> rulesets = {});
		~GUIStyleSheet() override = default;

		/**
		 * Builds the appropriate ruleset to use for a particular GUI element. This looks up relevant rulesets
		 * based on GUI elements type and optionally its class, id, parent elements and provided pseudo-element name.
		 */
		B3D_EXPORT GUIStyleSheetRules BuildRules(const GUIRenderable& guiElement, StringView pseudoElement = "", StringView pseudoClass = "", const GUIStyleSheetRules* inheritedRules = nullptr) const;

		/**
		 * Builds the appropriate rules that matches a GUI element with the provided type/class/id/pseud-class/pseudo-element. Any of the provided
		 * selectors may be empty, in which case they will be ignored in the lookup.
		 */
		B3D_EXPORT GUIStyleSheetRules BuildRules(StringView elementType, StringView elementClass = "", StringView elementId = "", StringView pseudoElement = "", StringView pseudoClass = "", const GUIStyleSheetRules* inheritedRules = nullptr) const;

		/** Returns all rulesets stored in the stylesheet. */
		const TArray<GUIStyleSheetRuleset>& GetRulesets() const { return mRulesets; }

		/**
		 * Populates the provided array with a list of ruleset indices matching the provided GUI element. The ruleset indices can be used for
		 * accessing the array returned from GetRulesets().
		 */
		B3D_EXPORT void GetMatchingRulesetIndices(const GUIRenderable& guiElement, TArray<u32>& outOrderedRulesetIndices, StringView pseudoElement = "", StringView pseudoClass = "", bool ignorePseudoClass = false) const;

		/**
		 * Checks if the style sheet has a ruleset for this particular class.
		 *
		 * @param elementClass		Class name to check.
		 * @param elementType		Optional name of the GUI element type. If not empty, only classes matching this element will be considered.
		 * @return					True if there is at least one ruleset for the class.
		 */
		B3D_EXPORT bool HasRulesetForClass(StringView elementClass, StringView elementType = "") const;

		/** Attempts to parse the provided style sheet file and outputs the parsed style sheet, if successful. */
		B3D_EXPORT static HGUIStyleSheet Parse(const Path& file);
		// TODO - Add LoadOrParse() method that attempts to lookup an existing style sheet from PersistentCache first

		/** Creates a new style sheet. */
		B3D_EXPORT static HGUIStyleSheet Create(TArray<GUIStyleSheetRuleset> rulesets = {});

		/** Creates a new style sheet. */
		B3D_EXPORT static TShared<GUIStyleSheet> CreateShared(TArray<GUIStyleSheetRuleset> rulesets = {});

		/** Creates a new style sheet without calling Initialize(). Caller must manually call Initialize(). */
		B3D_EXPORT static TShared<GUIStyleSheet> CreateUninitialized(TArray<GUIStyleSheetRuleset> rulesets = {});

		static constexpr i32 kBuiltinImportance = -1000; /**< Style-sheet importance for style-sheets built into the application (engine or editor). */
		static constexpr i32 kDeveloperImportance = 0; /**< Style-sheet importance for developers modifying the engine, editor, or building their own application. Overrides builtin styles. */
		static constexpr i32 kUserImportance = 1000; /**< Style-sheet importance for users wanting to customize the look of the application. Overrides developer styles. */
	private:
		friend class GUIStyleSheetParser;

		B3D_EXPORT void Initialize() override;

		/**
		 * Builds a list of all potential ruleset indices for the specified GUI element, using the ruleset lookup map.
		 * Note it's guaranteed that rulesets not in the set will not be a match for the provided GUI element, but
		 * rulesets in the set don't necessarily need to match - the caller needs to check for a match explicitly.
		 */
		void PopulatePotentialRulesetIndices(const GUIRenderable& guiElement, FrameSet<u32>& outOrderedRulesetIndices) const;

		/**
		 * Builds a list of all potential ruleset indices for a GUI element with specified type, class and/or id selectors,
		 * using the ruleset lookup map.* Note it's guaranteed that rulesets not in the set will not be a match for the provided
		 * type/class/id, but rulesets in the set don't necessarily need to match - the caller needs to check for a match explicitly.
		 */
		void PopulatePotentialRulesetIndices(const StringView& elementSelector, const StringView& classSelector, const StringView& idSelector, FrameSet<u32>& outOrderedRulesetIndices) const;

		/** Builds a string that can be used for looking up narrowed list of rulesets matching every one of the provided selectors. */
		static String BuildCacheLookupName(StringView idSelector, StringView classSelector, StringView elementSelector);

		/** List of rules in a GUI style sheet. */
		struct GUIStyleSheetRulesetList
		{
			TArray<u32> RulesetIndices; /**< Maps into the mRulesets array in GUIStyleSheet. */ 
		};

		TArray<GUIStyleSheetRuleset> mRulesets;

		mutable UnorderedMap<String, GUIStyleSheetRulesetList> mRulesetLookupMap; /**< Map to avoid iterating over entire mRuleset array. */

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		friend class GUIStyleSheetRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** Counters describing how often style resolution had to walk the rulesets, as opposed to hitting a cache. */
	struct GUIStyleSheetResolutionStatistics
	{
		u64 RequestCount = 0; /**< Number of BuildStateRulesets() calls. */
		u64 FullResolutionCount = 0; /**< Number of those calls that had to match the element against the rulesets. */

		/** Number of calls answered straight from the resolved-ruleset cache. */
		u64 GetCacheHitCount() const { return RequestCount - FullResolutionCount; }
	};

	/**
	 * Identifies the part of a GUI element a value folded into its style key came from (see GUIRenderable::GetStyleKey()),
	 * so that equal names coming from different parts never produce equal keys.
	 */
	enum class GUIStyleKeyPart : u8
	{
		ElementType,
		Class,
		Id,
		PseudoElement,
		Ancestor
	};

	/** What the ancestor parts of a cascade's selectors can observe about a GUI element. See GUIStyleSheetCascade::MatchAncestorSelectors(). */
	struct GUIStyleSheetAncestorMatch
	{
		/** Identifies the ancestor selectors the element matches, including the states they require. */
		u64 MatchingSelectorsHash = 0;

		/**
		 * False if no selector can tell anything about the element when matching an element below it, in which case the
		 * element can be left out of the style keys of the elements below it.
		 */
		bool IsObservableByDescendants = false;

		/**
		 * True if a matched ancestor selector is followed by a `>` combinator. The element's children must then always
		 * extend the style key, even when nothing matches them, so the elements below them can tell a child of this
		 * element from a deeper descendant.
		 */
		bool HasParentOfMatch = false;

		/**
		 * States that some ancestor selector matching the element's type, classes and id requires. A change to any other
		 * state never changes the match.
		 */
		GUIElementStates StatesAffectingDescendants = GUIElementState::Normal;
	};

	/** Contains a set of multiple style sheets, sorted by importance. */
	class GUIStyleSheetCascade
	{
	public:
		B3D_EXPORT GUIStyleSheetCascade();

		/** Same as GUIStyleSheet::BuildRules(const GUIRenderable&, StringView, StringView, const GUIStyleSheetRules*), except it gathers rules for all style sheets in the cascade. */
		B3D_EXPORT GUIStyleSheetRules BuildRules(const GUIRenderable& guiElement, StringView pseudoElement = "", StringView pseudoClass = "", const GUIStyleSheetRules* inheritedRules = nullptr) const;

		/** Same as GUIStyleSheet::BuildRuleset(StringView, StringView, StringView, StringView, StringView, const GUIStyleSheetRules*), except it gathers rules for all style sheets in the cascade. */
		B3D_EXPORT GUIStyleSheetRules BuildRules(StringView elementType, StringView elementClass = "", StringView elementId = "", StringView pseudoElement = "", StringView pseudoClass = "", const GUIStyleSheetRules* inheritedRules = nullptr) const;

		/** Same as GUIStyleSheet::BuildStateRulesets(const GUIRenderable&, StringView), except it gathers rules for all style sheets in the cascade. */
		B3D_EXPORT TShared<const GUIStyleSheetStateRulesets> BuildStateRulesets(const GUIRenderable& guiElement, StringView pseudoElement = "") const;

		/**
		 * Checks if the cascade has any style sheets with a ruleset for this particular class.
		 *
		 * @param elementClass		Class name to check.
		 * @param elementType		Optional name of the GUI element type. If not empty, only classes matching this element will be considered.
		 * @return					True if there is at least one ruleset for the class.
		 */
		B3D_EXPORT bool HasRulesetForClass(StringView elementClass, StringView elementType = "") const;

		/**
		 * Registers a new style sheet in the cascade.
		 *
		 * @param styleSheet		Style sheet to register.
		 * @param importance		Style sheets with higher importance will override style sheet rules from ones with lower importance.
		 */
		B3D_EXPORT void RegisterStyleSheet(const HGUIStyleSheet& styleSheet, i32 importance);

		/**
		 * Matches @p element against the ancestor parts of every selector in the cascade, i.e. the parts left of a
		 * combinator such as `container.ListRow:checked` in `container.ListRow:checked label`. This is everything the
		 * selectors can observe about an element while matching an element below it. For example, with only that rule this
		 * reports the `Checked` state as relevant for a container carrying the `ListRow` class, and nothing for any other
		 * element.
		 */
		B3D_EXPORT GUIStyleSheetAncestorMatch MatchAncestorSelectors(const GUIRenderable& element) const;

		/**
		 * Returns a value that differs between cascades, and changes whenever a style sheet is registered. Style keys
		 * calculated against one revision are not valid for another.
		 */
		u64 GetRevision() const { return mRevision; }

		/** Returns counters describing how much work style resolution had to do. Intended for tests and profiling. */
		const GUIStyleSheetResolutionStatistics& GetResolutionStatistics() const { return mResolutionStatistics; }

		/** Resets the counters returned by GetResolutionStatistics(). */
		void ResetResolutionStatistics() { mResolutionStatistics = GUIStyleSheetResolutionStatistics(); }

		/** Drops every cached resolution, so the next lookup for each element has to match it against the rulesets again. */
		B3D_EXPORT void ResetResolvedRulesetCache();

		B3D_EXPORT static const GUIStyleSheetCascade kEmpty; /**< Empty cascade containing no style sheets. */

	private:
		struct StyleSheetWithImportance
		{
			HGUIStyleSheet StyleSheet;
			i32 Importance = 0;
		};

		/**
		 * Part of a selector that an ancestor of the styled element must match, e.g. `container.ListRow:checked` in
		 * `container.ListRow:checked label`.
		 */
		struct AncestorSelector
		{
			TInlineArray<GUIStyleSheetSelector, 2> Selectors; /**< Type, class and id selectors the ancestor must match. An empty list matches any element. */
			GUIElementStates States = GUIElementState::Normal; /**< States the ancestor must be in. */

			/** True if some selector follows this part with a `>` combinator, so it constrains the direct children of the ancestor. Not compared by operator==. */
			bool IsFollowedByParentOf = false;

			bool operator==(const AncestorSelector& other) const;
		};

		TInlineArray<StyleSheetWithImportance, 4> mStyleSheets;
		u64 mRevision;

		TArray<AncestorSelector> mAncestorSelectors; /**< Unique ancestor selectors of all registered style sheets. */

		/**
		 * Indices into mAncestorSelectors, keyed on the hash of the part and name of the most selective type, class or id
		 * selector they contain. Lets an element only test the ancestor selectors that could possibly match it.
		 */
		UnorderedMap<u64, TInlineArray<u32, 2>> mAncestorSelectorLookup;
		TArray<u32> mUniversalAncestorSelectors; /**< Indices into mAncestorSelectors of selectors without a type, class or id, which any element can match. */

		mutable TSharedUnorderedSet<GUIStyleSheetStateRulesets> mCachedStateRulesets; /**< Cached state rulesets to avoid re-building them on every call. */

		/**
		 * Resolved state rulesets, keyed on GUIRenderable::GetStyleKey() combined with the pseudo-element name. Every
		 * element that looks the same to the selectors as an earlier one is answered from here without touching the
		 * rulesets, which is what makes toggling a style class a hash lookup rather than a full selector match.
		 */
		mutable UnorderedMap<u64, TShared<const GUIStyleSheetStateRulesets>> mResolvedStateRulesets;

		mutable GUIStyleSheetResolutionStatistics mResolutionStatistics;
	};

	/** @} */
} // namespace b3d
