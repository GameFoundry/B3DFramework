//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DUtilityPrerequisites.h"
#include "Utility/B3DAny.h"

namespace b3d
{
	/** @addtogroup RTTI
	 *  @{
	 */

	/** Flags that may be set on IReflectable objects. */
	enum class ReflectableObjectFlag
	{
		IsDefaultObject = 1 << 0,
	};

	using ReflectableObjectFlags = Flags<ReflectableObjectFlag>;
	B3D_FLAGS_OPERATORS(ReflectableObjectFlag)

	/**
	 * Interface implemented by classes that provide run time type information.
	 *
	 * @note
	 * Any class implementing this interface must implement the GetRtti() method, as well as a static GetRttiStatic()
	 * method, returning the same value as GetRtti(). Object returned by those methods is used for retrieving actual RTTI
	 * data about the class.
	 */
	class IReflectable
	{
	public:
		virtual ~IReflectable() = default;

		/**
		 * Returns an interface you can use to access class' Run Time Type Information.
		 *
		 * @note
		 * You must derive your own version of RTTITypeBase, in which you may encapsulate all reflection specific operations.
		 */
		virtual RTTIType* GetRtti() const = 0;

		/** Returns true if current RTTI class is derived from @p base (Or if it is the same type as base). */
		B3D_EXPORT bool IsDerivedFrom(const RTTIType* base) const;

		/** Returns an unique type identifier of the class. */
		B3D_EXPORT u32 GetTypeId() const;

		/**
		 * Returns the type name of the class.
		 *
		 * @note	Name is not necessarily unique.
		 */
		B3D_EXPORT const String& GetTypeName() const;

		/** Returns mutable flags specific to reflectable objects. */
		ReflectableObjectFlags& GetReflectableObjectFlags() { return mReflectableObjectFlags; }

		/** Returns flags specific to reflectable objects. */
		const ReflectableObjectFlags& GetReflectableObjectFlags() const { return mReflectableObjectFlags; }

		/** Casts this to T. Returns null if unable to cast. */
		template<class T>
		T* As()
		{
			if(IsDerivedFrom(T::GetRttiStatic()))
				return (T*)this;

			return nullptr;
		}

		/** Casts this to T. Returns null if unable to cast. */
		template<class T>
		const T* As() const
		{
			if(IsDerivedFrom(T::GetRttiStatic()))
				return (const T*)this;

			return nullptr;
		}

		/** Checks if the type can be cast to T. */
		template<class T>
		bool Is() const
		{
			return IsDerivedFrom(T::GetRttiStatic());
		}

		/**
		 * Returns this object as interface @p T, or null if its class doesn't implement it (see TRTTIType).
		 * @p T declares its ID as `static constexpr u32 kRttiInterfaceId`.
		 */
		template <class T>
		T* AsInterface()
		{
			return static_cast<T*>(CastToInterface(T::kRttiInterfaceId));
		}

		/** @copydoc AsInterface() */
		template <class T>
		const T* AsInterface() const
		{
			return static_cast<const T*>(CastToInterface(T::kRttiInterfaceId));
		}

		/** Creates an empty instance of a class from a type identifier. */
		B3D_EXPORT static TShared<IReflectable> CreateInstanceFromTypeId(u32 rttiTypeId);

		/** Returns all available RTTI types. */
		B3D_EXPORT static UnorderedMap<u32, RTTIType*>& GetAllRttiTypes();

		/** Returns class' RTTI type from type id. */
		B3D_EXPORT static RTTIType* GetRTTITypeFromTypeId(u32 rttiTypeId);

		/** Returns true if @p type is derived from @p base, or is the same type. */
		B3D_EXPORT static bool IsDerivedFrom(const RTTIType* type, const RTTIType* base);

		/** @name Internal
		 *  @{
		 */

		/** Called by each type implementing RTTITypeBase, on program load. */
		B3D_EXPORT static void RegisterRTTITypeInternal(RTTIType* rttiType);

		/** Checks if the provided type id is unique. */
		B3D_EXPORT static bool IsTypeIdDuplicateInternal(u32 typeId);

		/** Returns an interface you can use to access class' Run Time Type Information. */
		B3D_EXPORT static RTTIType* GetRttiStatic();

		/** @} */

	private:
		/** Returns this object as the interface with ID @p interfaceId, or null if its class doesn't implement it. */
		B3D_EXPORT void* CastToInterface(u32 interfaceId) const;

		B3D_SCRIPT_EXPORT(Exclude(true))
		ReflectableObjectFlags mReflectableObjectFlags;

	};

	/** @} */
} // namespace b3d
