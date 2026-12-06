//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Resources/B3DResource.h"

namespace b3d
{
	/** @addtogroup Resources
	 *  @{
	 */

	/**
	 * Base class for resources that hold a block of bulk data of another resource, their parent, such as the pixels of some of a
	 * texture's mip levels. Stored as a subresource of the parent (see Package::AddResource()). The parent's StreamingMetaData describes
	 * the bytes. Each parent type has its own subclass. See IStreamable.
	 */
	class B3D_EXPORT StreamingData : public Resource
	{
	public:
		/** Returns the bytes. */
		const TShared<MemoryDataStream>& GetData() const { return mData; }

	protected:
		StreamingData();
		explicit StreamingData(TShared<MemoryDataStream> data);

		bool IsCompressible() const override { return false; }

		TShared<MemoryDataStream> mData;

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		friend class StreamingDataRTTI;
		static RTTIType* GetRttiStatic();
		RTTIType* GetRtti() const override;
	};

	/**
	 * Base class for the meta-data that lists the StreamingData of a resource (see IStreamable), stored in the resource's package entry
	 * (see Package::SetStreamingMetaData()). Each resource type's subclass describes what each StreamingData holds.
	 *
	 * Never changed once it is set on a package: readers of the package index share the object.
	 */
	class B3D_EXPORT StreamingMetaData : public IReflectable
	{
	public:
		/** IDs of the resource's StreamingData, all loaded with it. Subclasses describe each one by its index in this list. */
		Vector<UUID> StreamingDataIds;

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		friend class StreamingMetaDataRTTI;
		static RTTIType* GetRttiStatic();
		RTTIType* GetRtti() const override;
	};

	/** @} */
} // namespace b3d
