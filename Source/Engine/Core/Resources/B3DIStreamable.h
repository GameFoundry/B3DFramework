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
		Blocking = 1 << 0, /**< A thread is waiting for the load, so it should take priority over other loads. */

		/**
		 * Populate unused parts of a new or existing resource. Allows asynchronous GPU uploads. No recorded or in-flight
		 * work may access the destination ranges until the load completes, including through bindless descriptors.
		 * Other ranges may remain in use. Omit this flag when overwriting data that may still be in use.
		 */
		StreamIn = 1 << 1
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
		 * among them, so that a package can store it under that name. A load treats StreamingData with the same name as the same part in different
		 * formats, and uses only one of them. A name is a file name without an extension (no '/' or '.'), since a
		 * package names each resource it loads after its entry's file name. Store them with StreamingData::AddToPackages(), in a package
		 * that is registered with the package manager whenever the resource is loaded. Blocks until the data is read, which for some
		 * resources means waiting on the GPU.
		 *
		 * @param	previousStreamingData	Package entries of the StreamingData of an earlier version of the resource, or empty. A
		 *									StreamingData that holds the same part of the resource as one listed here gets its ID, so the new
		 *									subresource replaces the old one. The others get new IDs. The caller removes the ones listed here
		 *									that no new one replaces. Usually from StreamingData::CreatePackageEntryList(). Ones whose
		 *									meta-data isn't of the resource's own StreamingMetaData type, or that aren't in the generic
		 *									format, are ignored: the new ones are always generic.
		 */
		virtual Vector<TShared<StreamingData>> CreateStreamingData(const Vector<StreamingDataPackageEntry>& previousStreamingData) = 0;

		/**
		 * Loads the parts of the resource's bulk data that @p sources hold. The other parts don't change.
		 *
		 * @param	sources	StreamingData of the resource, all of them or some, and each part in one format only. May be empty unless streaming in data.
		 *					The array is only used during the call, but the locations in it must stay valid until the returned operation completes.
		 * @param	flags	Options that control the load.
		 * @return			Operation that completes once the resource can be used with the loaded data. Fails if the data couldn't be loaded.
		 */
		virtual TAsyncOp<Result> LoadStreamingData(TArrayView<const StreamingDataSource> sources, StreamingDataLoadFlags flags) = 0;
	};

	/** @} */
} // namespace b3d
