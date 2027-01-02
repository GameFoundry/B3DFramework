//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Scene/B3DGameObject.h"
#include "Scene/B3DSceneSettings.h"
#include "Resources/B3DResource.h"

namespace b3d
{
	/** @addtogroup Scene
	 *  @{
	 */

	/** Saveable hierarchy of scene objects, and settings that apply to the whole scene, that can be instantiated into a SceneInstance. */
	class B3D_SCRIPT_EXPORT(DocumentationGroup(Localization)) Scene : public Resource
	{
	public:
		B3D_EXPORT Scene();
		B3D_EXPORT ~Scene();

		/** Instantiates a scene by creating an instance of the scene object hierarchy. */
		B3D_SCRIPT_EXPORT()
		B3D_EXPORT TShared<SceneInstance> Instantiate() const;

		bool AllowAsyncLoading() const override { return false; }

		/** @copydoc SceneInstance::GetSettings */
		template <class T>
		const T& GetSettings() const { return mSettings.Get<T>(); }

		/** Changes settings that scene instances will have when they're instantiated. Existing scene instances aren't affected. Replaces existing settings of the same type. */
		template <class T>
		void SetSettings(const T& settings) { mSettings.Set(settings); }

		/**
		 * Creates a new scene from the provided scene object. The provided scene object and all saveable children will be cloned as part of the scene. All settings of the scene have default values, so
		 * use the other overload to save a scene instance.
		 */
		B3D_SCRIPT_EXPORT(ExtensionConstructorForType(Scene))
		B3D_EXPORT static HScene Create(const HSceneObject& sceneObject);

		/** Creates a new scene from all saveable scene objects of a scene instance, and its settings. */
		B3D_SCRIPT_EXPORT(ExtensionConstructorForType(Scene))
		B3D_EXPORT static HScene Create(const TShared<SceneInstance>& sceneInstance);

	public: // ***** INTERNAL ******
		/** @name Internal
		 *  @{
		 */

		/**
		 * Returns a reference to the internal scene hierarchy. Returned hierarchy is not instantiated and cannot be
		 * interacted with in a manner you would with normal scene objects.
		 */
		HSceneObject GetRoot() const { return mRoot; }

		/** Returns the game object collection that owns all the game objects in the scene. */
		TShared<GameObjectCollection> GetGameObjectCollection() const { return mGameObjectCollection; }

		/**
		 * Instantiates a scene by creating an instance of the scene's scene object hierarchy. The new hierarchy
		 * be set as the provided scene instance's root.
		 *
		 * @param	inOutSceneInstance	Scene instance into which to instantiate the scene instance in. If null, new
		 *								scene instance will be created and output through this parameter.
		 * @return						Instantiated clone of the scene's scene object hierarchy.
		 */
		B3D_EXPORT HSceneObject Instantiate(TShared<SceneInstance>& inOutSceneInstance) const;

		/** Replaces the contents of this scene with a copy of all saveable scene objects of a scene instance, and its settings. */
		B3D_EXPORT void ReplaceContents(const TShared<SceneInstance>& sceneInstance);

		/** @} */

	private:
		/**	Creates an empty and uninitialized scene. */
		static TShared<Scene> CreateEmpty();

		/** Creates a new scene from the provided scene object and its saveable children, and the provided settings. */
		static HScene CreateInternal(const HSceneObject& sceneObject, const SceneSettingsCollection& settings);

		/** Replaces the contents of this scene with a copy of the provided object and its saveable children, and the provided settings. */
		void ReplaceContents(const HSceneObject& sceneObject, const SceneSettingsCollection& settings);

		HSceneObject mRoot;
		SceneSettingsCollection mSettings;
		UUID mUUID;
		TShared<GameObjectCollection> mGameObjectCollection; /**< Collection owning the internal hierarchy. */

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/

	public:
		friend class SceneRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** @} */
} // namespace b3d
