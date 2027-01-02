//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once
#include "Scene/B3DComponent.h"

namespace b3d
{
	class UnitTestComponentA : public Component
	{
	public:
		HSceneObject SceneObjectReference;
		HComponent ComponentReference;
		String StringValue;

		u32 EnabledCount = 0; /**< Number of OnEnabled() calls. Not serialized. */
		u32 DisabledCount = 0; /**< Number of OnDisabled() calls. Not serialized. */
		u32 UpdateCount = 0; /**< Number of Update() calls. Not serialized. */
		Vector3 GravityWhenCreated = Vector3::kZero; /**< Gravity in the scene settings at the time of OnCreated(). Not serialized. */

		/************************************************************************/
		/* 							COMPONENT OVERRIDES                    		*/
		/************************************************************************/
	public:
		void Update() override { UpdateCount++; }

	protected:
		void OnCreated() override;
		void OnEnabled() override { EnabledCount++; }
		void OnDisabled() override { DisabledCount++; }

	protected:
		friend class SceneObject;

		UnitTestComponentA(const HSceneObject& parent);

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class UnitTestComponentARTTI;
		static RTTIType* GetRttiStatic();
		RTTIType* GetRtti() const;

	protected:
		UnitTestComponentA() {} // Serialization only
	};

	class UnitTestComponentB : public Component
	{
	public:
		HSceneObject SceneObjectReference;
		String StringValue;

		/************************************************************************/
		/* 							COMPONENT OVERRIDES                    		*/
		/************************************************************************/

	protected:
		friend class SceneObject;

		UnitTestComponentB(const HSceneObject& parent);

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class UnitTestComponentBRTTI;
		static RTTIType* GetRttiStatic();
		RTTIType* GetRtti() const;

	protected:
		UnitTestComponentB() {} // Serialization only
	};

	using HUnitTestComponentA = TGameObjectHandle<UnitTestComponentA>;
	using HUnitTestComponentB = TGameObjectHandle<UnitTestComponentB>;
} // namespace b3d
