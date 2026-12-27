//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Components/B3DJoint.h"

namespace b3d
{
	/** @addtogroup Physics
	 *  @{
	 */

	class ISphericalJointImplementation;

	/** Flags that control options for the spherical joint */
	enum class B3D_SCRIPT_EXPORT(DocumentationGroup(Physics)) SphericalJointFlag
	{
		Limit = 0x1 /**< Enables the cone range limit. */
	};

	using SphericalJointFlags = Flags<SphericalJointFlag>;
	B3D_FLAGS_OPERATORS(SphericalJointFlag)

	/** Structure used for initializing a new SphericalJoint. */
	struct SphericalJointCreateInformation : JointCreateInformation
	{
		LimitConeRange Limit;
		SphericalJointFlags Flags;
	};

	/**
	 * A spherical joint removes all translational degrees of freedom but allows all rotational degrees of freedom.
	 * Essentially this ensures that the anchor points of the two bodies are always coincident. Bodies are allowed to
	 * rotate around the anchor points, and their rotation can be limited by an elliptical cone.
	 */
	class B3D_SCRIPT_EXPORT(DocumentationGroup(Physics)) SphericalJoint : public Joint
	{
	public:
		B3D_EXPORT SphericalJoint(const HSceneObject& parent);

		/**
		 * Determines the limit of the joint. This clamps the rotation inside an eliptical angular cone. You must enable
		 * limit flag on the joint in order for this to be recognized.
		 */
		B3D_SCRIPT_EXPORT(ExportName(Limit), Property(Setter))
		B3D_EXPORT void SetLimit(const LimitConeRange& limit);

		/** @copydoc SetLimit */
		B3D_SCRIPT_EXPORT(ExportName(Limit), Property(Getter))
		LimitConeRange GetLimit() const { return mInformation.Limit; }

		/** Enables or disables a flag that controls the joint's behaviour. */
		B3D_SCRIPT_EXPORT(ExportName(SetFlag))
		B3D_EXPORT void SetFlag(SphericalJointFlag flag, bool isEnabled);

		/** Checks is the specified flag enabled. */
		B3D_SCRIPT_EXPORT(ExportName(HasFlag))
		bool HasFlag(SphericalJointFlag flag) const { return mInformation.Flags.IsSet(flag); }

		/** @name Internal
		 *  @{
		 */

		/** Returns the low level joint implementation. */
		B3D_EXPORT ISphericalJointImplementation& GetImplementation() const;

		/** @} */

		/************************************************************************/
		/* 						COMPONENT OVERRIDES                      		*/
		/************************************************************************/
	protected:
		friend class SceneObject;

		B3D_EXPORT TUnique<IJointImplementation> CreateImplementation() override;

		SphericalJointCreateInformation mInformation;

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class SphericalJointRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;

	protected:
		B3D_EXPORT SphericalJoint(); // Serialization only
	};

	/** @} */

	/**
	 * @addtogroup Physics-Internal
	 * @{
	 */

	/** Low-level interface for a joint used by the SphericalJoint component. Should be implemented by the physics plugin to provide joint functionality. */
	class ISphericalJointImplementation : public IJointImplementation
	{
	public:
		/** @copydoc SphericalJoint::SetLimit */
		virtual void SetLimit(const LimitConeRange& limit) = 0;

		/** @copydoc SphericalJoint::GetLimit */
		virtual LimitConeRange GetLimit() const = 0;

		/** @copydoc SphericalJoint::SetFlag */
		virtual void SetFlag(SphericalJointFlag flag, bool isEnabled) = 0;

		/** @copydoc SphericalJoint::HasFlag */
		virtual bool HasFlag(SphericalJointFlag flag) const = 0;
	};

	/** @} */
} // namespace b3d
