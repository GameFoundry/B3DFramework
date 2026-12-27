//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Resources/B3DResource.h"
#include "Resources/B3DResourceMetaData.h"
#include "Resources/B3DStreamingDataFormat.h"

namespace b3d
{
	class Package;

	/** @addtogroup Resources
	 *  @{
	 */

	/**
	 * Base class for the meta-data that describes one StreamingData: the format of its bytes, and which part of the parent resource they
	 * hold, as defined by a subclass (e.g. texture mip/face for texture meta-data).
	 *
	 * Never changed once its StreamingData is added to a package: readers of the package index share the object.
	 */
	class StreamingMetaData : public ResourceMetaData
	{
	public:
		StreamingDataFormat Format; /**< Format of the bytes. */

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		friend class StreamingMetaDataRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** ID, name, meta-data and parent data version of a StreamingData, as its package entry holds them. */
	struct StreamingDataPackageEntry
	{
		B3D_EXPORT StreamingDataPackageEntry(const UUID& id, String name, TShared<const StreamingMetaData> metaData, const UUID& parentDataVersion);

		UUID Id; /**< ID of the StreamingData. */
		String Name; /**< Name of the package entry. The same for each StreamingData that holds the same part of the resource in another format. */
		TShared<const StreamingMetaData> MetaData; /**< Meta-data that describes the StreamingData. */
		UUID ParentDataVersion; /**< PackageResourceMetaData::DataVersion of the parent's entry that the StreamingData belongs to. */
	};

	/** Where the bytes of a StreamingData are stored. See Package::TryGetStreamingDataLocation(). */
	struct StreamingDataLocation
	{
		StreamingDataLocation(Path filePath, u64 offset, u32 byteCount)
			: FilePath(std::move(filePath)), Offset(offset), ByteCount(byteCount)
		{ }

		Path FilePath; /**< Package file. */
		u64 Offset; /**< Offset of the first byte from the start of the file. */
		u32 ByteCount; /**< Number of bytes. */
	};

	/** A StreamingData and the location of its bytes, which can be read without loading it. See StreamingData::TryReadSourceBytes(). */
	struct StreamingDataSource
	{
		B3D_EXPORT StreamingDataSource(StreamingDataPackageEntry packageEntry, StreamingDataLocation location);

		StreamingDataPackageEntry PackageEntry; /**< ID, name, meta-data and parent data version of the StreamingData. */
		StreamingDataLocation Location; /**< Where its bytes are. Valid while the package that holds it is locked for reading. */
	};

	/**
	 * Base class for resources that hold a block of bulk data of another resource (e.g. pixels for a face/mip of a texture). 
	 * Each parent resource type has its own subclass. See IStreamable.
	 */
	class StreamingData : public Resource
	{
	public:
		/** Returns the bytes. */
		const TShared<MemoryDataStream>& GetData() const { return mData; }

		/** Returns the meta-data that describes the StreamingData, or null if it has none. */
		B3D_EXPORT TShared<StreamingMetaData> GetStreamingMetaData() const;

		/** Returns the alignment in a package file of streaming data with @p byteCount bytes. */
		B3D_EXPORT static u32 GetAlignment(u32 byteCount);

		/**
		 * Stores the StreamingData of a resource (see IStreamable::CreateStreamingData()). Adds each to @p streamingDataPackage as a
		 * subresource of the resource that belongs to the data version of its entry in @p resourcePackage, at its name in @p folder, or at
		 * its ID if it has no name. Add or change the resource in @p resourcePackage first.
		 *
		 * @param	resourcePackage			Package with an entry for the resource.
		 * @param	resourceId				ID of the resource.
		 * @param	streamingData			StreamingData of the resource, all of them or some, at least one. Each has meta-data.
		 * @param	streamingDataPackage	Package to add the StreamingData to. May be @p resourcePackage.
		 * @param	folder					Folder in @p streamingDataPackage to add the StreamingData to. Empty for its root.
		 */
		B3D_EXPORT static void AddToPackages(const Package& resourcePackage, const UUID& resourceId, const Vector<TShared<StreamingData>>& streamingData,
			Package& streamingDataPackage, const Path& folder);

		/**
		 * Returns the package entry of each StreamingData of a resource in registered packages, in no particular order. Empty if there are
		 * none. Reads no package and takes no package lock. They can be in any format, and belong to any data version of the resource: compare
		 * StreamingDataPackageEntry::ParentDataVersion with the data version of the resource's package entry.
		 *
		 * @param	resourceId	ID of the resource. It doesn't need to be in a registered package itself.
		 */
		B3D_EXPORT static Vector<StreamingDataPackageEntry> CreatePackageEntryList(const UUID& resourceId);

		/**
		 * Reads the bytes of StreamingData from their package files, and blocks until all are read. The caller must keep the packages locked for
		 * reading meanwhile. No file stays open.
		 *
		 * @param	sources	StreamingData to read.
		 * @return			The bytes of each of @p sources, in the same order. Null for those that couldn't be read in full, which is logged.
		 */
		B3D_EXPORT static Vector<TShared<MemoryDataStream>> TryReadSourceBytes(TArrayView<const StreamingDataSource> sources);

	protected:
		B3D_EXPORT StreamingData();
		B3D_EXPORT StreamingData(TShared<StreamingMetaData> metaData, TShared<MemoryDataStream> data);

		bool IsCompressible() const override { return false; }

		TShared<MemoryDataStream> mData;

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		friend class StreamingDataRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** @} */
} // namespace b3d
