//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Utility/B3DCompression.h"
#include "Utility/B3DResult.h"
#include "Allocators/B3DPoolAlloc.h"
#include "Threading/B3DSignal.h"

namespace b3d
{
	/** @addtogroup Resources
	 *  @{
	 */

	class PackageResourceUserMetaData;
	struct StreamingDataLocation;

	/** Flags that can be set per-resource package meta-data. */
	enum class B3D_SCRIPT_EXPORT() PackageResourceFlag
	{
		None = 0,
		Folder = 1 << 0, /**< Resource entry represents a folder and has no associated resource data. */
		DontCompress = 1 << 1, /**< Resource data is always stored uncompressed, no matter which options the package is saved with. See Resource::IsCompressible(). */
		HasStreamingData = 1 << 2 /**< The resource is saved without its bulk data, which is instead stored as separate StreamingData resources (see IStreamable). */
	};

	using PackageResourceFlags = Flags<PackageResourceFlag>;
	B3D_FLAGS_OPERATORS(PackageResourceFlag);

	/** Contains meta-data for a resource stored in a Package. */
	class B3D_SCRIPT_EXPORT() PackageResourceMetaData final : public IReflectable, public IScriptExportable
	{
	public:
		PackageResourceMetaData() = default;
		PackageResourceMetaData(Path path, const UUID& id, Vector<UUID> dependencies, CompressionType compressionMethod, u32 typeId) :
		Path(std::move(path)), Id(id), Dependencies(std::move(dependencies)), CompressionType(compressionMethod), TypeId(typeId)
		{ }

		/** Returns the name of the resource. */
		B3D_SCRIPT_EXPORT(Property(Getter), ExportName(ResourceName))
		String GetResourceName() const
		{
			return Path.IsFile() ? Path.GetFilename(false) : Path.GetTail();
		}

		B3D_SCRIPT_EXPORT()
		Path Path; /**< Path to the resource within the package. */

		B3D_SCRIPT_EXPORT()
		UUID Id; /**< Unique ID of the resource. */

		B3D_SCRIPT_EXPORT()
		UUID ParentId; /**< If not empty, the resource is a subresource of the resource with this ID, which may be stored in another package. */

		B3D_SCRIPT_EXPORT()
		u32 TypeId = 0; /**< RTTI type ID of the resource contained. */

		B3D_SCRIPT_EXPORT()
		Vector<UUID> Dependencies; /**< IDs of other resource that this resource depends on. */

		B3D_SCRIPT_EXPORT()
		CompressionType CompressionType = CompressionType::Uncompressed; /**< Type of compression used on the serialized resource data. */

		B3D_SCRIPT_EXPORT()
		PackageResourceFlags Flags = PackageResourceFlag::None; /**< Flags to provide additional information about the resource. */

		B3D_SCRIPT_EXPORT()
		TShared<PackageResourceUserMetaData> AdditionalMetaData; /**< Optional additional meta-data set explicitly by the user. This can be anything, but should be kept small. */

		B3D_SCRIPT_EXPORT()
		TShared<ResourceMetaData> ResourceMetaData; /**< Meta-data that is inherited from the Resource object. */

		/**
		 * Identifies the resource's data. Changes whenever the package is given a new or changed object for the resource (see
		 * Package::AddResource() and Package::SetResource()).
		 */
		B3D_SCRIPT_EXPORT()
		UUID DataVersion;

		/**
		 * If the resource is a subresource, the DataVersion of its parent's entry that it belongs to (see Package::AddResource()). Empty
		 * otherwise.
		 */
		B3D_SCRIPT_EXPORT()
		UUID ParentDataVersion;

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		friend class PackageResourceMetaDataRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** Contains user-specified meta-data for a resource stored in a Package. */
	class B3D_SCRIPT_EXPORT() PackageResourceUserMetaData : public IReflectable, public IScriptExportable
	{
	public:
		PackageResourceUserMetaData() = default;

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		friend class PackageResourceUserMetaDataRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** Contains meta-data for the entirety of a Package (not individual resources). */
	class B3D_SCRIPT_EXPORT() PackageMetaData : public IReflectable, public IScriptExportable
	{
	public:
		PackageMetaData() = default;

		/**
		 * Hint to the package loader that the name of the package filename should be added as a parent path to the
		 * virtual path of all the resources in the package.
		 */
		bool IncludePackageNameInVirtualPath = false;

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		friend class PackageMetaDataRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** Contains a hierarchy of folders and resources within a package. */
	struct PackageHierarchy final : INonCopyable
	{
		/** Type of entry within the package hierarchy. */
		enum class EntryType
		{
			Resource,
			Folder
		};

		/** Resource or folder entry in the package hierarchy. */
		struct Entry final
		{
			Entry(EntryType type):
			Type(type)
			{ }

			Entry(EntryType type, String name, Path path, TShared<PackageResourceMetaData> resourceMetaData = nullptr) :
			Name(std::move(name)), Path(std::move(path)), Type(type), ResourceMetaData(std::move(resourceMetaData))
			{ }

			B3D_EXPORT ~Entry();

			String Name; /**< Name of the entry. */
			Path Path; /**< Path of the entry in the package. */
			EntryType Type; /**< Type of the entry. */
			Vector<Entry*> Children; /**< Child entries, only relevant for folders. */
			TShared<PackageResourceMetaData> ResourceMetaData; /**< Resource meta-data. Only relevant for resources. */

		};

		PackageHierarchy() = default;

		B3D_EXPORT ~PackageHierarchy();

		PackageHierarchy(PackageHierarchy&& other) :
		Root(std::exchange(other.Root, nullptr))
		{
		}

		B3D_EXPORT PackageHierarchy& operator=(PackageHierarchy&& other);

		/**
		 * Searches for an entry at the specified path.
		 *
		 * @param	path		Path to search for, relative to the current entry. Case sensitive.
		 * @return				Found entry, or null if not found.
		 */
		B3D_EXPORT Entry* FindEntry(const Path& path) const;

		Entry* Root = nullptr;
	};

	B3D_IMPLEMENT_GLOBAL_POOL(PackageHierarchy::Entry, 64)

	/** Load state of a resource within the package. */
	enum class PackageResourceLoadState
	{
		Unloaded,
		InProgress,
		Loaded
	};

	/** Describes a resource whose bytes Package::Save() copied unchanged from the package's existing file. */
	struct PackageResourceChange
	{
		PackageResourceChange(const UUID& id, i64 dataOffsetChange)
			: Id(id), DataOffsetChange(dataOffsetChange)
		{ }

		UUID Id; /**< Unique identifier of the resource. */
		i64 DataOffsetChange; /**< How many bytes the resource's data moved within the file. */
	};

	/** Options used for controlling the Package::Save operation. */
	struct SavePackageOptions
	{
		bool CompressResources = true; /**<	If true, resources will be compressed before being saved, except for those that are not compressible. */

		/**
		 * Number of empty space to insert after the meta-data in the package. This allows you to overwrite the meta-data with larger meta-data in the future,
		 * without having to re-write the entire package (See Package::SaveMetaData()).
		 */
		u32 MetaDataPaddingByteCount = 0;
	};

	/**
	 * Versions of the package file format. They cover the parts of the file that aren't serialized through RTTI: the resource headers, and how the file is
	 * laid out. RTTI handles changes to the Package object and the resources.
	 */
	enum class PackageVersion : u32
	{
		Initial = 0, /**< Packages saved before they stored a version. */
		StreamingDataLocation = 1, /**< Resource headers store where the bytes of StreamingData are. */

		Latest = StreamingDataLocation /**< Version Package::Save() writes. */
	};

	/**
	 * Contains Resources in a virtual file system, along with their associated meta-data. Provides mechanisms to easily (de)serialize the package
	 * and load the individual resources within independently.
	 *
	 * @note Thread safe.
	 */
	class Package final : public IReflectable, public INonCopyable
	{
		/** Runtime information about a resource stored in the package. */
		struct ResourceInformation
		{
			TShared<PackageResourceMetaData> MetaData; /**< Meta-data for the resource. This will be loaded independently of the resource data, and is always available if a package is loaded. */
			TShared<Resource> LoadedResource; /**< Resource if loaded, or null otherwise. */
			bool IsLoadedResourceDirty = false; /**< True if the loaded resource was changed and requires to be re-serialized. */

			u64 OffsetInDataStream = 0; /**< Offset in bytes at which the resource data starts in the serialized data stream. */
			u64 SizeInDataStream = 0; /**< Size of the resource data in the serialized data stream, in bytes. */
			u32 StreamingDataOffset = 0; /**< Offset of a StreamingData's bytes from OffsetInDataStream, in bytes. 0 if the resource isn't StreamingData, or its bytes have no known location. */
			u32 StreamingDataByteCount = 0; /**< Number of those bytes. */

			PackageResourceLoadState LoadState = PackageResourceLoadState::Unloaded; /**< Load state of the resource. */
			std::atomic<float> LoadProgress { 0 }; /**< State of resource load, in case resource loading is in progress. */
			mutable Signal LoadSignal; /**< Signal that triggers when resource load completes. */
		};

	public:
		static constexpr const char* kPackageExtension = ".b3d";

		B3D_EXPORT Package(String name, const UUID& id);

		/**
		 * @name Package information
		 * @{
		 */

		/** Determines the name of the package for easier identification. */
		const String& GetPackageName() const { return mName; }

		/** @copydoc GetPackageName() */
		B3D_EXPORT void SetPackageName(const String& name);

		/** Globally unique identifier of the package. */
		const UUID& GetPackageId() const { return mId; }

		/** @copydoc GetPackageId() */
		B3D_EXPORT void SetPackageId(const UUID& id);

		/** User-settable meta-data for the package as a whole. */
		B3D_EXPORT const TShared<PackageMetaData>& GetPackageMetaData() const;

		/** @copydoc GetPackageMetaData(). */
		B3D_EXPORT void SetPackageMetaData(const TShared<PackageMetaData>& metaData);

		/** Returns the total number of resources in the package. */
		u32 GetResourceCount() const { return (u32)mResourceInformationByUUID.size(); }

		/** Returns true if the package contains no resources. */
		B3D_EXPORT bool IsEmpty() const;

		/** Creates a list of unique identifiers for all resources within the package. */
		B3D_EXPORT Vector<UUID> CreateResourceIdList() const;

		/** Creates an object containing the folder hierarchy of all the resources within the package. */
		B3D_EXPORT PackageHierarchy CreateHierarchy() const;

		/**
		 * Breaks a combined path to a package and a resource in that package into a separate path pointing
		 * to the package, and a separate path for the resource. e.g. 'D:/path/to/package.b3d/path/to/resource' will
		 * be broken into 'D:/path/to/package.b3d' and '/path/to/resource'.
		 */
		B3D_EXPORT static bool BreakCombinedPackagePath(const Path& combinedPath, Path& outPathToPackage, Path& outPathToResource);

		/** @} */

		/**
		 * @name Resource operations
		 * @{
		 */

		/** Returns true if the package contains a resource with the specified identifier. */
		B3D_EXPORT bool Contains(const UUID& id) const;

		/** Returns true if the package contains a resource at the specified path. Paths are case sensitive. */
		B3D_EXPORT bool Contains(const Path& path) const;

		/** Returns resource meta-data for resource with the specified identifier. Returns null if not found. */
		B3D_EXPORT TShared<const PackageResourceMetaData> GetResourceMetaData(const UUID& id) const;

		/** Returns resource meta-data for resource at the specified path. Returns null if not found. Paths are case sensitive. */
		B3D_EXPORT TShared<const PackageResourceMetaData> GetResourceMetaData(const Path& path) const;

		/** Assigns additional meta-data for the resource with the specified identifier. */
		B3D_EXPORT void SetResourceMetaData(const UUID& id, const TShared<PackageResourceUserMetaData>& data);

		/** Assigns additional meta-data for the resource at the specified path. Paths are case sensitive. */
		B3D_EXPORT void SetResourceMetaData(const Path& path, const TShared<PackageResourceUserMetaData>& data);

		/** Check if the resource is unloaded, loaded or in progress of being loaded. */
		B3D_EXPORT PackageResourceLoadState GetResourceLoadState(const UUID& id) const;

		/** Returns the load progress of the resource. Only relevant of GetResourceLoadState returns the in-progress state. */
		B3D_EXPORT float GetResourceLoadProgress(const UUID& id) const;

		/**
		 * Registers a new resource with the package at the specified path. Paths are case sensitive. Empty entries are treated as folders.
		 *
		 * @param	path				Path of the resource within the package.
		 * @param	resource			Resource to add, or null to add a folder.
		 * @param	parentId			If not empty, the resource is added as a subresource of the resource with this ID.
		 *								Must be empty for folders, and must not be the resource's own ID.
		 * @param	parentDataVersion	PackageResourceMetaData::DataVersion of the parent's entry that the subresource belongs to. Set exactly
		 *								when @p parentId is.
		 */
		B3D_EXPORT void AddResource(const Path& path, const HResource& resource, const UUID& parentId = UUID::kEmpty, const UUID& parentDataVersion = UUID::kEmpty);

		/** @copydoc AddResource(const Path&, const HResource&, const UUID&, const UUID&) */
		B3D_EXPORT void AddResource(const Path& path, const TShared<Resource>& resource, const UUID& parentId = UUID::kEmpty, const UUID& parentDataVersion = UUID::kEmpty);

		/** Removes one or multiple resources from the provided path. Paths are case sensitive. If the path represents a folder and @p recursive is true, all resources within the folder will be removed. */
		B3D_EXPORT void RemoveResource(const Path& path, bool recursive);

		/** Removes a resource with the specified id. If the id represents a folder and @p recursive is true, all resources within the folder will be removed. */
		B3D_EXPORT void RemoveResource(const UUID& id, bool recursive);

		/**
		 * Changes a resource instance associated with a particular ID. Resource must have already been registered with the package.
		 * 
		 * @param	resource		Resource to assign. Id of the resource will be used for determining which resource to update.
		 * @param	markAsDirty		If true the resource will be serialized during the next SerializePackage call, and its entry gets a new
		 *							PackageResourceMetaData::DataVersion. Non-dirty resources will just have their source data copied without re-serializing.
		 */
		B3D_EXPORT void SetResource( const TShared<Resource>& resource, bool markAsDirty = true);

		/**
		 * Changes the path of one or multiple resources within the package.
		 *
		 * @param	path		Existing path to rename. Paths are case sensitive.
		 * @param	newPath		New path to the resource. Paths are case sensitive.
		 * @param	recursive	If the path represents a folder containing multiple resources, all the resources will be renamed.
		 * @return				True if the path was successfully changed. False if no resource is at @p path (or under it, if
		 *						@p recursive), or if a resource's new path is taken. Resources whose new paths are free are renamed
		 *						either way.
		 */
		B3D_EXPORT bool SetResourcePath(const Path& path, const Path& newPath, bool recursive);

		/**
		 * Changes the path of one or multiple resources within the package.
		 *
		 * @param	id			Unique id of the resource.
		 * @param	newPath		New path to the resource. Paths are case sensitive.
		 * @param	recursive	If the id represents a folder containing multiple resources, all the resources will be renamed.
		 * @return				True if the path was successfully changed. False if the package has no resource with @p id, or if a
		 *						resource's new path is taken.
		 */
		B3D_EXPORT bool SetResourcePath(const UUID& id, const Path& newPath, bool recursive);

		/**
		 * Loads the resource with the specified id into memory, or returns an already loaded resource if previously loaded. Resource will remain loaded for future calls, unless explicitly unloaded or destroyed.
		 *
		 * @param	id			Unique id of the resource.
		 * @return				Resource if successful, or null otherwise.
		 */
		B3D_EXPORT TShared<Resource> LoadResource(const UUID& id);

		/**
		 * Loads the resource with the specified id into memory, or returns an already loaded resource if previously loaded. Resource will remain loaded for future calls, unless explicitly unloaded or destroyed.
		 *
		 * @param	path		Path to the resource. Paths are case sensitive.
		 * @return				Resource if successful, or null otherwise.
		 */
		B3D_EXPORT TShared<Resource> LoadResource(const Path& path);

		/**
		 * Deserializes a new instance of the resource with the specified id. This is similar to LoadResource(), but it does not cache the loaded resource internally, instead it always returns a fresh instance.
		 *
		 * @param	id			Unique id of the resource.
		 * @return				Resource if successful, or null otherwise.
		 */
		B3D_EXPORT TShared<Resource> DeserializeResource(const UUID& id) const;

		/**
		 * Deserializes a new instance of the resource with the specified path. This is similar to LoadResource(), but it does not cache the loaded resource internally, instead it always returns a fresh instance.
		 *
		 * @param	path		Path to the resource. Paths are case sensitive.
		 * @return				Resource if successful, or null otherwise.
		 */
		B3D_EXPORT TShared<Resource> DeserializeResource(const Path& path) const;

		/**
		 * Returns a previously loaded resource.
		 *
		 * @param	id			Unique id of the resource.
		 * @return				Resource if present and loaded, null otherwise.
		 */
		B3D_EXPORT TShared<Resource> GetResource(const UUID& id) const;

		/**
		 * Returns a previously loaded resource.
		 *
		 * @param	path		Path to the resource. Paths are case sensitive.
		 * @return				Resource if present and loaded, null otherwise.
		 */
		B3D_EXPORT TShared<Resource> GetResource(const Path& path) const;

		/** Unloads the resource with specified id. */
		B3D_EXPORT void UnloadResource(const UUID& id);

		/** Unloads all resources loaded with LoadResource(). */
		B3D_EXPORT void UnloadAllResources();

		/**
		 * Returns the size of the resource when serialized to the data stream, in bytes. Returns 0 if resource has not yet been serialized, or if resource was not found.
		 * Might return an out of date value if runtime resource changed but hasn't been serialized yet.
		 */
		B3D_EXPORT u64 GetResourceSizeInDataStream(const UUID& id) const;

		/**
		 * Returns where the package's file stores the bytes of the StreamingData with the specified ID, without loading it. The location is valid while the
		 * caller holds a read lock on the package (see PackageManager::AcquireReadLock()), as saving or moving the package changes it.
		 *
		 * @param	id	ID of the StreamingData.
		 * @return		Location, or no value if the package has no such StreamingData, or if it changed or was added since the package was last saved.
		 */
		B3D_EXPORT TOptional<StreamingDataLocation> TryGetStreamingDataLocation(const UUID& id) const;

		/** @} */

		/**
		 * @name Package serialization and creation
		 * @{
		 */

		/**
		 * Saves the package into the provided data stream. Keeps the PackageResourceMetaData::DataVersion of each resource.
		 *
		 * @param	stream		Stream into which to save the package.
		 * @param	options		Options controlling the save operation.
		 * @return 				On success contains an entry for each resource whose bytes were copied unchanged from the package's existing file.
		 *						Resources that were encoded, recompressed or decompressed have no entry, and neither do folders. The package is
		 *						left as it was on failure, but whatever got written to the stream is not usable.
		 */
		B3D_EXPORT TResult<Vector<PackageResourceChange>> Save(const TShared<DataStream>& stream, const SavePackageOptions& options);

		/**
		 * Overwrites the meta-data of the package's file, without writing the resource data. This is only possible if the new
		 * meta-data takes equal or less space than the previous meta-data, and if resources weren't added or removed since the
		 * package was last saved. You can reduce the chance the meta-data takes more space than needed by adding
		 * SavePackageOptions::MetaDataPaddingByteCount when saving the package.
		 *
		 * @param	stream		Stream of the package's file, positioned at its start.
		 * @return 				True if successful. If false nothing was written, and the whole package needs to be saved using Save().
		 */
		B3D_EXPORT bool SaveMetaData(const TShared<DataStream>& stream);

		/** Creates a new empty package. */
		B3D_EXPORT static TShared<Package> Create(const String& name = StringUtility::kBlank, const UUID& id = UUID::kEmpty);

		/** Loads the package from the provided path. */
		B3D_EXPORT static TShared<Package> Load(const Path& path);

		/** Loads the package from the provided data stream. */
		B3D_EXPORT static TShared<Package> Load(const TShared<DataStream>& strean);

		/** @} */

		/**
		 * @name Internal
		 */

		/** Associates a file with the package. Any resource load attempts will be done from this file. A file will be automatically associated with the package once the package is saved to a file, or when a package is loaded from a file. */
		B3D_EXPORT void AssociateFileWithPackage(const Path& path);

		/**
		 * Creates a clone of the package, with all the meta-data deep copied into the new package. Loaded resources are not copied and the cloned
		 * package will still be referencing the original resources.
		 *
		 * As both packages are pointing to the same resources, and to the same file (if serialized), you should never keep multiple clones of the package persistently active.
		 *
		 * Generally you only wish to clone to update the package contents and potentially serialize it to some new location, while the original location can be used for regular
		 * load purposes (to avoid blocking users of the package). When the slow serialization operation completes, you will generally kill the original package and replace
		 * it with the clone.
		 *
		 * Note that in this scenario it's important to call CopyResourceLoadStatesFrom() before the package is replaced, as the original package's resource load states could have been modified.
		 */
		B3D_EXPORT TShared<Package> Clone() const;

		/** Copies the resource load states from a clone of this package. Caller must ensure no in-progress loads are happening in @p otherPackage. See @p Clone(). */
		B3D_EXPORT void CopyResourceLoadStatesFromClone(const Package& otherPackage);

		/**
		 * Marks the package as tracked by the package manager. A tracked package rejects changes to its ID, to its list of resources, to
		 * their paths, to the resources themselves and to their streaming meta-data. Instead you are expected to clone the package and
		 * then modify the clone.
		 */
		void SetIsTrackedByPackageManager(bool isTracked) { mIsTrackedByPackageManager = isTracked; }

		/** Returns true if the package is tracked by the package manager. See SetIsTrackedByPackageManager(). */
		bool IsTrackedByPackageManager() const { return mIsTrackedByPackageManager; }

		/** @} */
	private:
		/** Removes one or multiple resources from the provided path. The caller must hold the meta-data mutex. */
		void RemoveResourceUnlocked(const Path& path, bool recursive);

		/** Returns true if the package may be changed. Otherwise logs an error naming @p operation, and returns false. See SetIsTrackedByPackageManager(). */
		bool ValidateNotTrackedByPackageManager(const char* operation) const;

		/**
		 * Deserializes a resource from a specific location in the package data stream.
		 *
		 * @param	id						Id of the resource to deserialize.
		 * @param	offsetInStream			Offset into the stream at which the resource starts, in bytes.
		 * @param	sizeInStream			Size of the resources in the stream, in bytes.
		 * @param	compressionType			Compression method that was used to compress the data, if any.
		 * @param	outProgress				Parameter in which to report the load progress, ranging [0, 1].
		 * @return							Loaded resource if successful.
		 */
		TShared<Resource> LoadAndDeserializeResource(const UUID& id, u64 offsetInStream, u64 sizeInStream, CompressionType compressionType, std::atomic<float>& outProgress) const;

		/** Unloads the resource with the associated resource information. */
		B3D_EXPORT void UnloadResource(ResourceInformation* resourceInfo);

		/**
		 * Returns package internal information about the resource with specified id.
		 *
		 * @param	id				Id of the resource to look for.
		 * @param	warnIfMissing	If true, a warning will be logged if the resource information cannot be found.
		 * @return					Resource information if found, or null otherwise.
		 */
		ResourceInformation* GetResourceInformation(const UUID& id, bool warnIfMissing = true) const;

		/**
		 * Returns package internal information about the resource with specified path.
		 *
		 * @param	path			Path of the resource to look for. Paths are case sensitive.
		 * @param	warnIfMissing	If true, a warning will be logged if the resource information cannot be found.
		 * @return					Resource information if found, or null otherwise.
		 */
		ResourceInformation* GetResourceInformation(const Path& path, bool warnIfMissing = true) const;

		String mName;
		UUID mId;
		PackageVersion mVersion = PackageVersion::Initial; /**< Version of the package's file. Set by Save(). */
		Path mAssociatedPackageFilePath; /**< Path to the file in which the package data has been saved. Empty if package hasn't been saved yet. */
		bool mHoldsStreamingDataBytes = false; /**< True if the file holds StreamingData whose bytes are read straight from it. Protected by mPathMutex. */
		TShared<PackageMetaData> mPackageMetaData;
		bool mResourceListChanged = false; /**< True if resources were added or removed since the package was last saved or loaded. Only a full save can store such a change. */
		u64 mSerializedMetaDataEnd = 0; /**< Where the meta-data and its padding end in the package file. 0 if the package has not been saved or loaded yet. */
		u64 mMetaDataPaddingByteCount = 0; /**< Extra empty bytes in the file after meta-data. Allows meta-data to grow without having to re-write the whole file. */
		std::atomic<bool> mIsTrackedByPackageManager { false }; /**< See SetIsTrackedByPackageManager(). */

		UnorderedMap<Path, ResourceInformation*, PathHashFunction<true>, PathEqualsFunction<true>> mResourceInformationByPath;
		UnorderedMap<UUID, TUnique<ResourceInformation>> mResourceInformationByUUID;

		mutable Mutex mMetaDataMutex;
		mutable Mutex mPathMutex;

		/************************************************************************/
		/* 								SERIALIZATION                      		*/
		/************************************************************************/
	public:
		friend class PackageRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;

		Package() = default;
	};

	/** @} */
} // namespace b3d
