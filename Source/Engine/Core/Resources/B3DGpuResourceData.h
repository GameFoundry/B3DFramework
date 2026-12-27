//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"

namespace b3d
{
	/** @addtogroup Rendering
	 *  @{
	 */

	/**
	 * CPU storage for GPU resource data. Multiple operations can read the same buffer at once. A writer needs
	 * exclusive access. An upload reads the buffer and a GPU readback writes to it.
	 *
	 * Copying a data object creates a non-owning view. Keep the original storage alive and synchronize access across views.
	 * To keep an independently editable copy, allocate a new buffer and copy the bytes.
	 */
	class GpuResourceData : public IReflectable
	{
	public:
		/** How a pending operation uses the CPU buffer. */
		enum class Access { Read, Write };

		GpuResourceData() = default;
		B3D_EXPORT GpuResourceData(const GpuResourceData& copy);
		B3D_EXPORT virtual ~GpuResourceData();

		B3D_EXPORT GpuResourceData& operator=(const GpuResourceData& rhs);

		/**
		 * Returns the storage without acquiring a lock. Only the writer may access it while a write lock is held.
		 * Treat the data as read-only while a read lock is held or a CPU cache retains it.
		 */
		u8* GetData() const { return mData; }

		/**
		 * Sets the internal pointer to point at provided data. GpuResourceData takes ownership of provided memory.
		 *
		 * @note If any internal data is allocated, it is freed.
		 */
		B3D_EXPORT void SetData(TUnique<u8[]>& data);

		/**
		 * Allocates an internal buffer of a certain size. If there is another buffer already allocated, it will be freed
		 * and new one will be allocated. Buffer size is determined based on parameters used for initializing the class.
		 */
		B3D_EXPORT void AllocateInternalBuffer();

		/**
		 * Allocates an internal buffer of a certain size. If there is another buffer already allocated, it will be freed
		 * and new one will be allocated.
		 *
		 * @param[in]	size	The size of the buffer in bytes.
		 */
		B3D_EXPORT void AllocateInternalBuffer(u32 size);

		/**
		 * Frees the internal buffer that was allocated using allocateInternalBuffer(). Called automatically when the
		 * instance of the class is destroyed.
		 */
		B3D_EXPORT void FreeInternalBuffer();

		/**
		 * Makes the internal data pointer point to some external data. No copying is done, so you must ensure that external
		 * data exists as long as this class uses it. You are also responsible for deleting the data when you are done
		 * with it.
		 *
		 * @note	If any internal data is allocated, it is freed.
		 */
		B3D_EXPORT void SetExternalBuffer(u8* data);

		/** Returns true while any operation is using this instance. */
		bool IsLocked() const { return mAccessCount.load() != 0; }

		/**
		 * Reserves the buffer without blocking. Multiple readers can share a buffer, but a writer needs exclusive access.
		 * Returns false on a conflict. Pair each successful lock with one Unlock(), which may run on another thread.
		 */
		[[nodiscard]] B3D_EXPORT bool Lock(Access access) const;

		/** Releases one reservation. The last reader or the sole writer makes the buffer available for writing. */
		B3D_EXPORT void Unlock() const;

	protected:
		/**
		 * Returns the size of the internal buffer in bytes. This is calculated based on parameters provided upon
		 * construction and specific implementation details.
		 */
		virtual u32 GetInternalBufferSize() const = 0;

	private:
		u8* mData = nullptr;
		bool mOwnsData = false;

		// Number of readers, or -1 while a writer holds the lock.
		mutable std::atomic<i32> mAccessCount{0};

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		friend class GpuResourceDataRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** @} */
} // namespace b3d
