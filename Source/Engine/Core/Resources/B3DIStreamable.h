//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"

namespace b3d
{
	/** @addtogroup Resources
	 *  @{
	 */

	/** StreamingData created from a resource's bulk data, and the meta-data that lists them. See IStreamable::CreateStreamingData(). */
	struct B3D_EXPORT CreatedStreamingData
	{
		CreatedStreamingData() = default;
		CreatedStreamingData(TShared<StreamingMetaData> metaData, Vector<TShared<StreamingData>> entries)
			: MetaData(std::move(metaData)), Entries(std::move(entries))
		{ }

		TShared<StreamingMetaData> MetaData; /**< Lists Entries, in the same order. */
		Vector<TShared<StreamingData>> Entries; /**< To be stored as subresources of the resource. */
	};

	/**
	 * Implemented by resources that store their bulk data in StreamingData subresources. Serialized with
	 * SerializationFlag::StreamingData, as Package::Save() serializes it, such a resource leaves its bulk data out,
	 * and the StreamingMetaData of its package entry lists the StreamingData that hold it (see Package::SetStreamingMetaData()).
	 * Serialized without the flag, it holds its bulk data itself.
	 *
	 * Such a resource must not hold another IStreamable object other than by handle: the flag applies to that object too, and nothing
	 * stores its StreamingData. Cast a resource to it with IReflectable::AsInterface().
	 */
	class B3D_EXPORT IStreamable
	{
	public:
		static constexpr u32 kRttiInterfaceId = TID_IStreamable;

		virtual ~IStreamable() = default;

		/**
		 * Creates StreamingData that hold the resource's current bulk data, and meta-data that lists them. Doesn't change the resource.
		 * Each StreamingData is named after the part of the resource it holds (see Resource::GetName()), unique among them, so that a package
		 * can store it under that name. A name is a file name without an extension (no '/' or '.'), since a package names each resource it
		 * loads after its entry's file name. When adding the resource to a package, set the meta-data on its entry (see
		 * Package::SetStreamingMetaData()) and store each StreamingData as a subresource of it (see Package::AddResource()), in a package
		 * that is registered with the package manager whenever the resource is loaded. StreamingData::AddToPackages() does both. Blocks
		 * until the data is read, which for some resources means waiting on the GPU.
		 *
		 * @param	previousMetaData	Streaming meta-data of an earlier version of the resource, or null. A StreamingData that holds the
		 *								same part of the resource as one listed here gets its ID, so the new subresource replaces the old
		 *								one. The caller removes the subresources listed here that the new meta-data doesn't list. Usually
		 *								from the package entry the resource was loaded from, or on a re-import from the entry of the
		 *								resource being replaced. Ignored if it isn't of the resource's own StreamingMetaData type.
		 */
		virtual CreatedStreamingData CreateStreamingData(const TShared<const StreamingMetaData>& previousMetaData) = 0;

		/**
		 * Gives the resource the bulk data in @p data. Called by the resource system once the resource is deserialized and before its
		 * load completes: once for each StreamingData @p metaData lists that could be loaded, in any order, never concurrently.
		 *
		 * @param	metaData	The streaming meta-data of the resource's package entry, which lists @p data.
		 * @param	data		One of the StreamingData @p metaData lists.
		 */
		virtual void AssignStreamingData(const StreamingMetaData& metaData, const StreamingData& data) = 0;
	};

	/** @} */
} // namespace b3d
