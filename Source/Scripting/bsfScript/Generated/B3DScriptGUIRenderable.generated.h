//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DScriptEnginePrerequisites.h"
#include "B3DScriptGUIElementWrapper.h"
#include "../../../Engine/Core/GUI/B3DGUIContent.h"
#include "../../../Engine/Utility/Image/B3DColor.h"

namespace b3d { class GUIRenderable; }
namespace b3d
{
	class B3D_SCRIPT_INTEROP_EXPORT ScriptGUIRenderableWrapperBase : public ScriptGUIElementWrapper
	{
	public:
		using ScriptGUIElementWrapper::ScriptGUIElementWrapper;

	};

	class B3D_SCRIPT_INTEROP_EXPORT ScriptGUIRenderable : public TScriptGUIElementWrapper<GUIRenderable, ScriptGUIRenderable, ScriptGUIRenderableWrapperBase>
	{
	public:
		B3D_SCRIPT_TYPE_DEFINITION(kEngineAssembly, kEngineNs, "GUIRenderable")

		ScriptGUIRenderable(GUIRenderable* nativeObject);
		~ScriptGUIRenderable();

		static void SetupScriptBindings();

		static MonoObject* CreateScriptObject(bool construct);

	private:
		static MonoString* InternalGetStyleSheetClass(ScriptGUIRenderableWrapperBase* self);
		static void InternalSetStyleSheetClass(ScriptGUIRenderableWrapperBase* self, MonoString* styleClass);
		static bool InternalHasStyleClass(ScriptGUIRenderableWrapperBase* self, MonoString* styleClass);
		static void InternalAddStyleClass(ScriptGUIRenderableWrapperBase* self, MonoString* styleClass);
		static void InternalRemoveStyleClass(ScriptGUIRenderableWrapperBase* self, MonoString* styleClass);
		static void InternalToggleStyleClass(ScriptGUIRenderableWrapperBase* self, MonoString* styleClass, bool enabled);
		static void InternalClearStyleClasses(ScriptGUIRenderableWrapperBase* self);
		static GUIElementState InternalGetStateFlags(ScriptGUIRenderableWrapperBase* self);
		static void InternalSetTint(ScriptGUIRenderableWrapperBase* self, Color* color);
		static void InternalGetTint(ScriptGUIRenderableWrapperBase* self, Color* __output);
	};
}
