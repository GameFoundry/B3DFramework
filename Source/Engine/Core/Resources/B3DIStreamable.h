//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Threading/B3DAsyncOp.h"
#include "Utility/B3DResult.h"

namespace b3d
{
	struct StreamingDataPackageEntry;
	struct StreamingDataSource;

	/** @addtogroup Resources
	 *  @{
	 */

	/** Options of IStreamable::LoadStreamingData(). */
	enum class StreamingDataLoadFlag
	{
		None = 0,
		Blocking = 1 << 0 /**< A thread waits for the load, so its work goes ahead of the work of other loads. */
	};

	using StreamingDataLoadFlags = Flags<StreamingDataLoadFlag>;
	B3D_FLAGS_OPERATORS(StreamingDataLoadFlag);

	/**
	 * Implemented by resources that store their bulk data in StreamingData subresources. Serialized with
	 * SerializationFlag::StreamingData, as Package::Save() serializes it (see PackageResourceFlag::HasStreamingData), such a resource
	 * leaves its bulk data out, and its StreamingData hold it. Serialized without the flag, it holds its bulk data itself.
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
		 * Creates StreamingData that hold the resource's current bulk data, each with meta-data that describes it. Returns at least one.
		 * Doesn't change the resource. Each StreamingData is named after the part of the resource it holds (see Resource::GetName()), unique
		 * among them, so that a package can store it under that name. A name is a file name without an extension (no '/' or '.'), since a
		 * package names each resource it loads after its entry's file name. Store them with StreamingData::AddToPackages(), in a package
		 * that is registered with the package manager whenever the resource is loaded. Blocks until the data is read, which for some
		 * resources means waiting on the GPU.
		 *
		 * @param	previousStreamingData	Package entries of the StreamingData of an earlier version of the resource, or empty. A
		 *									StreamingData that holds the same part of the resource as one listed here gets its ID, so the new
		 *									subresource replaces the old one. The others get new IDs. The caller removes the ones listed here
		 *									that no new one replaces. Usually from StreamingData::CreatePackageEntryList(). Ones whose
		 *									meta-data isn't of the resource's own StreamingMetaData type are ignored.
		 */
		virtual Vector<TShared<StreamingData>> CreateStreamingData(const Vector<StreamingDataPackageEntry>& previousStreamingData) = 0;

		/**
		 * Loads the resource's bulk data from @p sources: every StreamingData of the resource's data version that registered packages hold.
		 * Called once by a load, after the resource is deserialized. The files of @p sources don't change until the returned operation completes.
		 *
		 * @param	sources	Empty if registered packages hold none, or if the resource was saved with its bulk data inside (see
		 *					PackageResourceFlag::HasStreamingData). Valid only during the call.
		 * @param	flags	Options that control the load.
		 * @return			Operation that completes once the resource holds the data and can be used, or with a failure. The load finishes when
		 *					it completes, and fails if it failed.
		 */
		virtual TAsyncOp<Result> LoadStreamingData(TArrayView<const StreamingDataSource> sources, StreamingDataLoadFlags flags) = 0;
	};

	/** @} */
} // namespace b3d
