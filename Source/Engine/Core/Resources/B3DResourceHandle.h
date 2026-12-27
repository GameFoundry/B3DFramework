//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "Reflection/B3DIReflectable.h"
#include "Utility/B3DUUID.h"

namespace b3d
{
	/** @addtogroup Resources-Internal
	 *  @{
	 */

	/**	Data that is shared between all resource handles. */
	struct ResourceHandleData
	{
		ResourceHandleData() = default;

		ResourceHandleData(const UUID& id)
			: Id(id)
		{ }

		ResourceHandleData(const TShared<Resource>& object, const UUID& id)
			: Object(object), Id(id), IsCreated(true)
		{ }

		/** Increments the strong reference count. As long as strong reference count is non-zero the handle will keep the managed resource alive. */
		void IncrementStrongReferenceCount()
		{
			StrongReferenceCount.fetch_add(1, std::memory_order_relaxed);
		}

		/**
		 * Decrements the strong reference count. If the strong reference count reaches zero the managed resource will be destroyed. Additionally
		 * if there are no weak resource handles alive either, resource handle data will also be destroyed. 
		 */
		void DecrementStrongReferenceCount()
		{
			if(StrongReferenceCount.fetch_sub(1, std::memory_order_acq_rel) == 1)
			{
				DestroyManagedResource();
				DecrementWeakReferenceCount();
			}
		}

		/** Increments the weak reference count. This keeps the resource handle data alive, but not the managed resource itself. */
		void IncrementWeakReferenceCount()
		{
			WeakReferenceCount.fetch_add(1, std::memory_order_relaxed);
		}

		/**
		 * Decrements the weak reference count. If this was the last weak reference and there are no strong references either, handle data
		 * will be destroyed.
		 */
		void DecrementWeakReferenceCount()
		{
			if(WeakReferenceCount.fetch_sub(1, std::memory_order_acq_rel) == 1)
				DestroySelf();
		}

		/** Increments the strong reference count, but only if it is not already at zero. Returns true if incremented. */
		bool IncrementStrongReferenceCountIfNonZero()
		{
			std::uint32_t referenceCount = StrongReferenceCount.load(std::memory_order_acquire);
			while(referenceCount != 0)
			{
				if(StrongReferenceCount.compare_exchange_weak(referenceCount, referenceCount + 1, std::memory_order_release, std::memory_order_relaxed))
					return true;
			}

			return false;
		}

		// C++20 deprecates these functions in favor of std::atomic<std::shared_ptr>, which Apple's standard library doesn't have
#if B3D_COMPILER_GCC || B3D_COMPILER_CLANG
#	pragma GCC diagnostic push
#	pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif

		/** Returns the resource. Can be called on any thread, also while the main thread replaces the resource. */
		TShared<Resource> GetResource() const { return std::atomic_load(&Object); }

		/** Assigns the resource. Once the handle is loaded only the main thread may assign another resource. */
		void SetResource(TShared<Resource> resource) { std::atomic_store(&Object, std::move(resource)); }

#if B3D_COMPILER_GCC || B3D_COMPILER_CLANG
#	pragma GCC diagnostic pop
#endif

		/**	Destroys the resource the handle is pointing to. */
		B3D_EXPORT void DestroyManagedResource();

		/** Destroys the handle data. */
		B3D_EXPORT void DestroySelf();

		TShared<Resource> Object; /**< Only the main thread may read this directly. Use GetResource() on other threads. */ // TODO - Use std::atomic<std::shared_ptr> once Apple's standard library has it
		UUID Id;
		std::atomic<bool> IsCreated{ false }; /**< Set after Object, so a thread that sees it set also sees the loaded resource. */
		std::atomic<std::uint32_t> StrongReferenceCount{ 1 }; /**< References keeping the resource alive (strong handles). */
		std::atomic<std::uint32_t> WeakReferenceCount{ 1 }; /**< References keeping the resource handle data alive (weak handles + 1 if any strong handle is alive). */
	};

	/**
	 * Represents a handle to a resource. Handles are similar to a smart pointers, but they have two advantages:
	 *	- When loading a resource asynchronously you can be immediately returned the handle that you may use throughout
	 *    the engine. The handle will be made valid as soon as the resource is loaded.
	 *	- Handles can be serialized and deserialized, therefore saving/restoring references to their original resource.
	 *
	 * Note that the resource handle can replace the resource it is pointing to. It is therefore best practice to pin the resource via 
	 * GetShared() and reference the resource through the shared pointer, otherwise you risk the resource being replaced while you 
	 * are using it. It is critical to pin the resource in two situations:
	 *  - Access on worker threads. The main thread may replace the resource at any time, so you must pin it before using it on a worker thread.
	 *  - When yielding the fiber on the main thread. By the time the fiber is resumed the resource may have been replaced.
	 */
	class ResourceHandle : public IReflectable
	{
	public:
		/**
		 * Checks if the resource is loaded. Until resource is loaded this handle is invalid and you may not get the
		 * internal resource from it.
		 *
		 * @param[in]	checkDependencies	If true, and if resource has any dependencies, this method will also check if
		 *									they are loaded.
		 */
		B3D_EXPORT bool IsLoaded(bool checkDependencies = true) const;

		/** Checks if the resource handle is not null and resource is loaded. */
		bool IsValid() const { return IsLoaded(false); }

		/**
		 * Blocks the current thread until the resource is fully loaded.
		 *
		 * @note	Careful not to call this on the thread that does the loading.
		 */
		B3D_EXPORT void BlockUntilLoaded(bool waitForDependencies = true) const;

		/** Forces the resource to be unloaded and destroyed, regardless of reference count. Main thread only. */
		B3D_EXPORT void Destroy() const;

		/**
		 * Releases an internal reference to this resource held by the resources system, if there is one.
		 *
		 * @see		Resources::ReleaseInternalReference(ResourceHandle&)
		 */
		B3D_EXPORT void ReleaseInternalReference();

		/** Returns the number of strong references on the resource pointed by the handle. */
		u32 GetReferenceCount() const { return mData != nullptr ? mData->StrongReferenceCount.load(std::memory_order_relaxed) : 0; }

		/** Returns the UUID of the resource the handle is referring to. */
		const UUID& GetId() const { return mData != nullptr ? mData->Id : UUID::kEmpty; }

	public: // ***** INTERNAL ******
		/** @name Internal
		 *  @{
		 */

		/**	Gets the handle data. For internal use only. */
		ResourceHandleData* GetHandleData() const { return mData; }

		/** @} */
	protected:
		/**
		 * Sets the created flag to true and assigns the resource pointer. Called by the constructors, or if you
		 * constructed just using a UUID, then you need to call this manually before you can access the resource from
		 * this handle.
		 *
		 * @note
		 * This is needed because two part construction is required due to  multithreaded nature of resource loading.
		 * @note
		 * Internal method.
		 */
		B3D_EXPORT void AssociateResourceWithHandle(const TShared<Resource>& resource, const UUID& resourceId);

		/** Increments the strong reference count. As long as strong reference count is non-zero the handle will keep the managed resource alive. */
		void IncrementStrongReferenceCount() const
		{
			if(mData != nullptr)
				mData->IncrementStrongReferenceCount();
		}

		/**
		 * Decrements the strong reference count. If the strong reference count reaches zero the managed resource will be destroyed. Additionally
		 * if there are no weak resource handles alive either, resource handle data will also be destroyed. 
		 */
		void DecrementStrongReferenceCount() const
		{
			if(mData != nullptr)
				mData->DecrementStrongReferenceCount();
		}

		/** Increments the weak reference count. This keeps the resource handle data alive, but not the managed resource itself. */
		void IncrementWeakReferenceCount() const
		{
			if(mData != nullptr)
				mData->IncrementWeakReferenceCount();
		}

		/**
		 * Decrements the weak reference count. If this was the last weak reference and there are no strong references either, handle data
		 * will be destroyed.
		 */
		void DecrementWeakReferenceCount() const
		{
			if(mData != nullptr)
				mData->DecrementWeakReferenceCount();
		}

		/**
		 * Notification sent by the resource system when the resource is done with the loading process. This will trigger
		 * even if the load fails.
		 */
		B3D_EXPORT void NotifyLoadComplete();

		/**
		 * @note
		 * All handles to the same source must share this same handle data. Otherwise things like counting number of
		 * references or replacing pointed to resource become impossible without additional logic.
		 */
		ResourceHandleData* mData = nullptr;

	private:
		friend class Resources;

		static Signal mResourceCreatedCondition;
		static Mutex mResourceCreatedMutex;

	protected:
		B3D_EXPORT void ReportIfNotLoaded() const;
	};

	/**	Implementation of ResourceHandle for weak handles. Weak handles do not keep the resource alive, only the handle data. */
	class WeakResourceHandle : public ResourceHandle
	{
	public:
		WeakResourceHandle() = default;

		WeakResourceHandle(const WeakResourceHandle& other)
		{
			other.IncrementWeakReferenceCount();
			mData = other.mData;
		}

		WeakResourceHandle(WeakResourceHandle&& other) noexcept
		{
			mData = std::exchange(other.mData, nullptr);
		}

		~WeakResourceHandle() override
		{
			DecrementWeakReferenceCount();
		}

		WeakResourceHandle& operator=(const WeakResourceHandle& rhs)
		{
			if(this != &rhs)
			{
				rhs.IncrementWeakReferenceCount();
				ResourceHandleData* const oldData = std::exchange(mData, rhs.mData);
				if(oldData != nullptr)
					oldData->DecrementWeakReferenceCount();
			}
			return *this;
		}

		WeakResourceHandle& operator=(WeakResourceHandle&& rhs) noexcept
		{
			if(this != &rhs)
			{
				ResourceHandleData* const oldData = std::exchange(mData, std::exchange(rhs.mData, nullptr));
				if(oldData != nullptr)
					oldData->DecrementWeakReferenceCount();
			}
			return *this;
		}

	protected:
		void IncrementReferenceCount() const { IncrementWeakReferenceCount(); }
		void DecrementReferenceCount() const { DecrementWeakReferenceCount(); }

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class WeakResourceHandleRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/**	Implementation of ResourceHandle for strong (non-weak) handles. */
	class StrongResourceHandle : public ResourceHandle
	{
	public:
		StrongResourceHandle() = default;

		StrongResourceHandle(const StrongResourceHandle& other)
		{
			other.IncrementStrongReferenceCount();
			mData = other.mData;
		}

		StrongResourceHandle(StrongResourceHandle&& other) noexcept
		{
			mData = std::exchange(other.mData, nullptr);
		}

		~StrongResourceHandle() override
		{
			DecrementStrongReferenceCount();
		}

		StrongResourceHandle& operator=(const StrongResourceHandle& rhs)
		{
			if(this != &rhs)
			{
				rhs.IncrementStrongReferenceCount();
				ResourceHandleData* const oldData = std::exchange(mData, rhs.mData);
				if(oldData != nullptr)
					oldData->DecrementStrongReferenceCount();
			}
			return *this;
		}

		StrongResourceHandle& operator=(StrongResourceHandle&& rhs) noexcept
		{
			if(this != &rhs)
			{
				ResourceHandleData* const oldData = std::exchange(mData, std::exchange(rhs.mData, nullptr));
				if(oldData != nullptr)
					oldData->DecrementStrongReferenceCount();
			}
			return *this;
		}

		/**
		 * Makes every handle to this resource point to another object with the same ID, and notifies resource listeners. Does nothing if the
		 * resource isn't loaded, or if the handles already point to that object. Pointers and references retrieved from the handles before
		 * the call are no longer valid after it. Main thread only.
		 */
		B3D_EXPORT void ReplaceResource(const TShared<Resource>& resource) const;

	protected:
		void IncrementReferenceCount() const { IncrementStrongReferenceCount(); }
		void DecrementReferenceCount() const { DecrementStrongReferenceCount(); }

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class WeakResourceHandleRTTI;
		friend class StrongResourceHandleRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** @} */

	/** @addtogroup Resources
	 *  @{
	 */

	/** @copydoc ResourceHandle */
	template <typename ResourceType, bool IsWeakHandle = false>
	class TResourceHandle : public std::conditional_t<IsWeakHandle, WeakResourceHandle, StrongResourceHandle>
	{
	public:
		TResourceHandle() = default;

		TResourceHandle(std::nullptr_t) {}

		/**	Copy constructor. */
		TResourceHandle(const TResourceHandle& other)
		{
			other.IncrementReferenceCount();
			this->mData = other.GetHandleData();
		}

		/**	Copy constructor allowing conversion from derived to base type. */
		template<class DerivedResourceType, std::enable_if_t<std::disjunction_v<std::is_same<ResourceType, Resource>, std::is_base_of<ResourceType, DerivedResourceType>>, int> = 0>
		TResourceHandle(const TResourceHandle<DerivedResourceType, IsWeakHandle>& other)
		{
			// Above enable_if purposefully ignores is_base_of<> check if base is Resource. This is because is_base_of<> requires a fully defined type, requiring excessive #includes.

			other.IncrementReferenceCount();
			this->mData = other.GetHandleData();
		}

		/** Move constructor. */
		TResourceHandle(TResourceHandle&& other) noexcept
		{
			this->mData = std::exchange(other.mData, nullptr);
		}

		~TResourceHandle() override = default;

		/**	Converts a specific handle to generic Resource handle. */
		operator TResourceHandle<Resource, IsWeakHandle>()
		{
			// Constructed from raw handle data rather than the handle itself, as Clang otherwise resolves the
			// construction back to this conversion operator, recursing infinitely
			return TResourceHandle<Resource, IsWeakHandle>(this->mData);
		}

		/**	Converts a specific handle to Resource handle of the resource's base class. */
		template<class BaseResourceType, std::enable_if_t<std::conjunction_v<std::negation<std::is_same<BaseResourceType, Resource>>, std::is_base_of<BaseResourceType, ResourceType>>, int> = 0>
		operator TResourceHandle<BaseResourceType, IsWeakHandle>()
		{
			// Above enable_if purposefully ignores is_base_of<> check if base is Resource. This is because is_base_of<> requires a fully defined type, requiring excessive #includes.

			// Constructed from raw handle data for the same reason as the Resource conversion operator above
			return TResourceHandle<BaseResourceType, IsWeakHandle>(this->mData);
		}

		/** Swaps the contents of this handle with another. */
		void Swap(TResourceHandle& other)
		{
			std::swap(this->mData, other.mData);
		}

		/**
		 * Returns internal resource pointer. Main thread only, use GetShared() on other threads.
		 *
		 * @note	Throws exception if handle is invalid.
		 */
		ResourceType* operator->() const { return Get(); }

		/**
		 * Returns internal resource pointer and dereferences it. Main thread only, use GetShared() on other threads.
		 *
		 * @note	Throws exception if handle is invalid.
		 */
		ResourceType& operator*() const { return *Get(); }

		/** Clears the handle making it invalid and releases any references held to the resource. */
		TResourceHandle& operator=(std::nullptr_t rhs)
		{
			TResourceHandle(rhs).Swap(*this);
			return *this;
		}

		/**	Copy assignment. */
		TResourceHandle& operator=(const TResourceHandle& rhs)
		{
			TResourceHandle(rhs).Swap(*this);
			return *this;
		}

		/**	Move assignment. */
		TResourceHandle& operator=(TResourceHandle&& rhs) noexcept
		{
			TResourceHandle(std::move(rhs)).Swap(*this);
			return *this;
		}

		template <class _Ty>
		struct Bool_struct
		{
			int Member;
		};

		/** Allows direct conversion of handle to bool. */
		operator int Bool_struct<ResourceType>::*() const
		{
			return ((this->mData != nullptr && !this->mData->Id.Empty()) ? &Bool_struct<ResourceType>::Member : 0);
		}

		/**
		 * Returns internal resource pointer. Main thread only, use GetShared() on other threads.
		 *
		 * @note	Throws exception if handle is invalid.
		 */
		ResourceType* Get() const
		{
			this->ReportIfNotLoaded();

			return reinterpret_cast<ResourceType*>(this->mData->Object.get());
		}

		/**
		 * Returns the internal shared pointer to the resource. Can be called on any thread. The resource stays alive while the pointer is held,
		 * also if the main thread replaces it.
		 *
		 * @note	Throws exception if handle is invalid.
		 */
		TShared<ResourceType> GetShared() const
		{
			this->ReportIfNotLoaded();

			return std::static_pointer_cast<ResourceType>(this->mData->GetResource());
		}

		/** Converts a handle into a weak handle. */
		template <bool IsWeakHandleAlias = IsWeakHandle, std::enable_if_t<!IsWeakHandleAlias, int> = 0>
		TResourceHandle<ResourceType, true> GetWeak() const
		{
			return TResourceHandle<ResourceType, true>(*this);
		}

		/**	Converts a weak handle into a normal handle. */
		template <bool IsWeakHandleAlias = IsWeakHandle, std::enable_if_t<IsWeakHandleAlias, int> = 0>
		TResourceHandle<ResourceType, false> Lock() const
		{
			return TResourceHandle<ResourceType, false>(*this);
		}

	protected:
		friend Resources;
		friend StrongResourceHandle;

		template <class ResourceTypeOther, bool IsWeakHandleOther>
		friend class TResourceHandle;

		template <class ResourceTypeLhs, class ResourceTypeRhs, bool IsWeakHandleLhs, bool IsWeakHandleRhs>
		friend TResourceHandle<ResourceTypeLhs, IsWeakHandleLhs> B3DStaticResourceCast(const TResourceHandle<ResourceTypeRhs, IsWeakHandleRhs>& other);

		template <class ResourceTypeLhs, class ResourceTypeRhs, bool IsWeakHandleRhs>
		friend TResourceHandle<ResourceTypeLhs, false> B3DStaticResourceCast(const TResourceHandle<ResourceTypeRhs, IsWeakHandleRhs>& other);

		/**
		 * Constructs an invalid handle with the specified Id. You must call AssociateResourceWithHandle() with the actual resource
		 * pointer to make the handle valid.
		 */
		TResourceHandle(const UUID& resourceId)
		{
			this->mData = B3DNew<ResourceHandleData>(resourceId);
		}

		/**	Constructs a new valid handle for the provided resource with the provided ID. */
		TResourceHandle(const TShared<ResourceType> object, const UUID& resourceId)
		{
			this->mData = B3DNew<ResourceHandleData>(object, resourceId);
		}

		/**	Constructs a new handle from existing handle data. */
		TResourceHandle(ResourceHandleData* handleData)
		{
			if(handleData != nullptr)
			{
				if constexpr(IsWeakHandle)
					handleData->IncrementWeakReferenceCount();
				else
					handleData->IncrementStrongReferenceCount();
			}

			this->mData = handleData;
		}

		/**	Copy constructor allowing weak -> strong handle change. */
		template <bool IsWeakHandleAlias = IsWeakHandle, std::enable_if_t<!IsWeakHandleAlias, int> = 0>
		TResourceHandle(const TResourceHandle<ResourceType, true>& other)
		{
			if(other.mData != nullptr && other.mData->IncrementStrongReferenceCountIfNonZero())
				this->mData = other.GetHandleData();
		}

		/**	Copy constructor allowing strong -> weak handle change. */
		template <bool IsWeakHandleAlias = IsWeakHandle, std::enable_if_t<IsWeakHandleAlias, int> = 0>
		TResourceHandle(const TResourceHandle<ResourceType, false>& other)
		{
			other.IncrementWeakReferenceCount();
			this->mData = other.GetHandleData();
		}

		/** Copy constructor allowing conversion from base to derived type, for casts. */
		template<class DerivedResourceType, std::enable_if_t<!std::disjunction_v<std::is_same<ResourceType, Resource>, std::is_base_of<ResourceType, DerivedResourceType>>, int> = 0>
		TResourceHandle(const TResourceHandle<DerivedResourceType, IsWeakHandle>& other)
		{
			// Above enable_if purposefully ignores is_base_of<> check if base is Resource. This is because is_base_of<> requires a fully defined type, requiring excessive #includes.

			other.IncrementReferenceCount();
			this->mData = other.GetHandleData();
		}

		using ResourceHandle::AssociateResourceWithHandle;
	};

	/**	Checks if two handles point to the same resource. */
	template <class ResourceTypeLhs, bool IsWeakHandleLhs, class ResourceTypeRhs, bool IsWeakHandleRhs>
	bool operator==(const TResourceHandle<ResourceTypeLhs, IsWeakHandleLhs>& lhs, const TResourceHandle<ResourceTypeRhs, IsWeakHandleRhs>& rhs)
	{
		if(lhs.GetHandleData() == rhs.GetHandleData())
			return true;

		if(lhs.GetHandleData() != nullptr && rhs.GetHandleData() != nullptr)
			return lhs.GetHandleData()->GetResource() == rhs.GetHandleData()->GetResource();

		return false;
	}

	/**	Checks if a handle is null. */
	template <class ResourceType, bool IsWeakHandle>
	bool operator==(const TResourceHandle<ResourceType, IsWeakHandle>& lhs, std::nullptr_t rhs)
	{
		return lhs.GetHandleData() == nullptr || lhs.GetHandleData()->Id.Empty();
	}

	template <class ResourceTypeLhs, bool IsWeakHandleLhs, class ResourceTypeRhs, bool IsWeakHandleRhs>
	bool operator!=(const TResourceHandle<ResourceTypeLhs, IsWeakHandleLhs>& lhs, const TResourceHandle<ResourceTypeRhs, IsWeakHandleRhs>& rhs)
	{
		return (!(lhs == rhs));
	}

	/** @} */

	/** @addtogroup Resources
	 *  @{
	 */

	/**
	 * @copydoc ResourceHandle
	 *
	 * Weak handles don't prevent the resource from being unloaded.
	 */
	template <typename T>
	using TWeakResourceHandle = TResourceHandle<T, true>;

	/**	Casts one resource handle to another. */
	template <class ResourceTypeLhs, class ResourceTypeRhs, bool IsWeakHandleLhs, bool IsWeakHandleRhs>
	TResourceHandle<ResourceTypeLhs, IsWeakHandleLhs> B3DStaticResourceCast(const TResourceHandle<ResourceTypeRhs, IsWeakHandleRhs>& other)
	{
		return TResourceHandle<ResourceTypeLhs, IsWeakHandleLhs>(other);
	}

	/**	Casts one resource handle to another. */
	template <class ResourceTypeLhs, class ResourceTypeRhs, bool IsWeakHandleRhs>
	TResourceHandle<ResourceTypeLhs, false> B3DStaticResourceCast(const TResourceHandle<ResourceTypeRhs, IsWeakHandleRhs>& other)
	{
		return TResourceHandle<ResourceTypeLhs, false>(other);
	}

	/** @} */
} // namespace b3d

/** @cond STDLIB */

namespace std
{
/** Hash value generator for TResourceHandle<T>. */
template<class T>
struct hash<b3d::TResourceHandle<T>>
{
	size_t operator()(const b3d::TResourceHandle<T>& value) const
	{
		size_t hash = 0;
		b3d::B3DCombineHash(hash, value.GetHandleData());

		return hash;
	}
};
} // namespace std

/** @endcond */
