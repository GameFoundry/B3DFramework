//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "B3DScriptGUIElementWrapper.h"
#include "B3DScriptGUIInteractable.generated.h"
#include "../../../Engine/Core/GUI/B3DGUIElement.h"

namespace b3d { class GUILayout; }
namespace b3d
{
	class B3D_SCRIPT_INTEROP_EXPORT ScriptGUILayoutWrapperBase : public ScriptGUIInteractableWrapperBase
	{
	public:
		using ScriptGUIInteractableWrapperBase::ScriptGUIInteractableWrapperBase;

		virtual void RegisterEvents();
		virtual void UnregisterEvents();
		void OnClick();
		void OnDoubleClick();
		void OnContextMenu();

		typedef void(B3D_THUNKCALL *OnClickThunkDefinition) (MonoObject*, MonoException**);
		static OnClickThunkDefinition OnClickThunk;
		typedef void(B3D_THUNKCALL *OnDoubleClickThunkDefinition) (MonoObject*, MonoException**);
		static OnDoubleClickThunkDefinition OnDoubleClickThunk;
		typedef void(B3D_THUNKCALL *OnContextMenuThunkDefinition) (MonoObject*, MonoException**);
		static OnContextMenuThunkDefinition OnContextMenuThunk;

		HEvent OnClickConnection;
		HEvent OnDoubleClickConnection;
		HEvent OnContextMenuConnection;
	};

	class B3D_SCRIPT_INTEROP_EXPORT ScriptGUILayout : public TScriptGUIElementWrapper<GUILayout, ScriptGUILayout, ScriptGUILayoutWrapperBase>
	{
	public:
		B3D_SCRIPT_TYPE_DEFINITION(kEngineAssembly, kEngineNs, "GUILayout")

		ScriptGUILayout(GUILayout* nativeObject);
		~ScriptGUILayout();

		static void SetupScriptBindings();

		static MonoObject* CreateScriptObject(bool construct);

	private:
		static void InternalAddElement(ScriptGUILayoutWrapperBase* self, MonoObject* element);
		static void InternalRemoveElement(ScriptGUILayoutWrapperBase* self, MonoObject* element);
		static void InternalRemoveElementAt(ScriptGUILayoutWrapperBase* self, uint32_t index);
		static void InternalInsertElement(ScriptGUILayoutWrapperBase* self, uint32_t index, MonoObject* element);
		static uint32_t InternalGetChildCount(ScriptGUILayoutWrapperBase* self);
		static MonoObject* InternalGetChild(ScriptGUILayoutWrapperBase* self, uint32_t index);
		static void InternalClear(ScriptGUILayoutWrapperBase* self);
		static void InternalSetEnableCulling(ScriptGUILayoutWrapperBase* self, bool enable);
		static void InternalSetInteractive(ScriptGUILayoutWrapperBase* self, bool interactive);
		static bool InternalIsInteractive(ScriptGUILayoutWrapperBase* self);
		static void InternalSetChecked(ScriptGUILayoutWrapperBase* self, bool value);
		static bool InternalIsChecked(ScriptGUILayoutWrapperBase* self);
	};
}
