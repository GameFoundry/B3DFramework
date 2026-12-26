//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "GUI/B3DShortcutKey.h"
#include "Platform/B3DPlatform.h"
#include "Localization/B3DHEString.h"
#include "Localization/B3DHString.h"

using namespace b3d;

const ShortcutKey ShortcutKey::kNone = ShortcutKey();

size_t ShortcutKey::Hash::operator()(const ShortcutKey& x) const
{
	size_t seed = 0;
	B3DCombineHash(seed, (u32)x.Button);
	B3DCombineHash(seed, (u32)x.Modifier);

	return seed;
}

bool ShortcutKey::Equals::operator()(const ShortcutKey& a, const ShortcutKey& b) const
{
	return a.Button == b.Button && a.Modifier == b.Modifier;
}

ShortcutKey::ShortcutKey(ButtonModifier modifier, ButtonCode code)
	: Modifier(modifier), Button(code)
{}

String ShortcutKey::GetName() const
{
	static const String kModifierToName[8] = {
		"", "Shift + ", "Ctrl + ", "Shift + Ctrl + ",
		"Alt + ", "Shift + Alt + ", "Ctrl + Alt + ",
		"Shift + Ctrl + Alt + "
	};

	static const UnorderedMap<ButtonCode, HEString> kFunctionKeyToName = {
		{ ButtonCode::Escape, HEString("Escape") },
		{ ButtonCode::Backspace, HEString("Backspace") },
		{ ButtonCode::Tab, HEString("Tab") },
		{ ButtonCode::Enter, HEString("Return") },
		{ ButtonCode::Space, HEString("Space") },
		{ ButtonCode::CapsLock, HEString("Caps Lock") },
		{ ButtonCode::F1, HEString("F1") },
		{ ButtonCode::F2, HEString("F2") },
		{ ButtonCode::F3, HEString("F3") },
		{ ButtonCode::F4, HEString("F4") },
		{ ButtonCode::F5, HEString("F5") },
		{ ButtonCode::F6, HEString("F6") },
		{ ButtonCode::F7, HEString("F7") },
		{ ButtonCode::F8, HEString("F8") },
		{ ButtonCode::F9, HEString("F9") },
		{ ButtonCode::F10, HEString("F10") },
		{ ButtonCode::F11, HEString("F11") },
		{ ButtonCode::F12, HEString("F12") },
		{ ButtonCode::Delete, HEString("Delete") },
		{ ButtonCode::Insert, HEString("Insert") },
		{ ButtonCode::ArrowUp, HEString("Up") },
		{ ButtonCode::ArrowLeft, HEString("Left") },
		{ ButtonCode::ArrowRight, HEString("Right") },
		{ ButtonCode::ArrowDown, HEString("Down") },
		{ ButtonCode::PageUp, HEString("Page Up") },
		{ ButtonCode::PageDown, HEString("Page Down") },
		{ ButtonCode::End, HEString("End") },
		{ ButtonCode::Home, HEString("Home") },
		{ ButtonCode::Pause, HEString("Pause") },
	};

	if(Button == ButtonCode::Unassigned)
		return "";

	String charStr;

	auto iterFind = kFunctionKeyToName.find(Button);
	if(iterFind != kFunctionKeyToName.end())
	{
		charStr = ((String)(HString)iterFind->second);
	}
	else
	{
		charStr = Platform::KeyCodeToUnicode((u32)Button);
		StringUtility::ToUpperCase(charStr);
	}

	return kModifierToName[(u32)Modifier] + charStr;
}
