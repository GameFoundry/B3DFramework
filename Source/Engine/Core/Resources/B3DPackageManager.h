//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Utility/B3DModule.h"
#include "Threading/B3DSignal.h"

namespace b3d
{
	class PackageResourceMetaData;
	class Package;
	struct PackageResourceChange;

	/** @addtogroup Resources-Internal
	 *  @{
	 */

	/** Information about a package managed by PackageManager. */
	struct RuntimePackageInformation
	{
		TShared<Package> LoadedPackage;
		Path PhysicalPath;
		Path VirtualPathPrefix;
		bool AcquiredWriteLock = true;
		bool WaitingForWriteLock = false; /**< A writer waits for the read locks to be released. Other writers wait until it has the lock. */
		u32 AcquiredReadLockCount = 0;
		Signal LoadSignal;

#if B3D_BUILD_TYPE_DEVELOPMENT
		TInlineArray<const char*, 2> ReadLockReasons;
		const char* WriteLockReason = nullptr;
#endif
	};

	/** @} */

	/** @addtogroup Resources
	 *  @{
	 */

	/** Options that control how are package read locks acquired. */
	struct AcquirePackageReadLockOptions
	{
		AcquirePackageReadLockOptions(bool loadIfMissing = true, bool blockUntilAcquired = true, const char* lockReason = nullptr)
			: LoadIfMissing(loadIfMissing), BlockUntilAcquired(blockUntilAcquired), LockReason(lockReason)
		{ }

		bool LoadIfMissing; /**< If package cannot be found in the loaded package list, initiate a load operation. */
		bool BlockUntilAcquired; /**< Block the calling thread until the lock can be acquired. If false, locking will fail if someone else is holding a write lock. */
		/**
		 * If non-empty, this path will be added as a prefix to all resources within the package, so they may be looked up using
		 * this path. (e.g. "/Game/Textures/" prefix path will allow loading of a resource within the package named "BrickAlbedo"
		 * via "/Game/Textures/BrickAlbedo" path). Virtual package path prefix is only relevant when a package is being
		 * registered with the package manager.
		 */
		Path VirtualPathPrefix;
		const char* LockReason; /**< Reason for acquiring the lock, for debugging only. */
	};

	/** Options that control how are package write locks acquired. */
	struct AcquirePackageWriteLockOptions
	{
		AcquirePackageWriteLockOptions(bool allowCreateNew = false, bool blockUntilAcquired = true, const char* lockReason = nullptr)
			: AllowCreateNew(allowCreateNew), BlockUntilAcquired(blockUntilAcquired) , LockReason(lockReason)
		{ }

		bool AllowCreateNew; /**< If true, write operation can be acquired for a non-existing package (e.g. for when saving a brand new package). */
		bool BlockUntilAcquired; /**< Block the calling thread until the lock can be acquired. If false, locking will fail if some else is holding a read or write lock. */
		Path VirtualPathPrefix; /**< @see AcquirePackageReadLockOptions::VirtualPathPrefix. */
		const char* LockReason; /**< Reason for acquiring the lock, for debugging only. */
	};

	/** Options that control package save operation. */
	struct PackageManagerSavePackageOptions
	{
		bool Overwrite = true; /**< If set, save operation will overwrite any existing package at the provided path. */
		bool Compress = true; /**< If set, compression will be used on package data when saving. */
		bool CopyLoadStatesOnOverwrite = false; /**< If overwriting a package and this is true, load states will be copied from the original package into the package we're saving. */
		Path VirtualPathPrefix; /**< @see AcquirePackageReadLockOptions::VirtualPathPrefix. */
		u32 MetaDataPaddingByteCount = false; /**< Adds extra free space after package meta-data so we can update package meta-data without having to re-write the whole package (as long as new meta-data fits). */

		/**
		 * Folder to write the package to before it is put in place. Should be on the destination's volume.
		 * If empty, destination folder will be used.
		 */
		Path TemporaryFolder;
	};

	/** A package to save with PackageManager::SavePackages(), and where to save it. */
	struct PackageSaveRequest
	{
		PackageSaveRequest(TShared<Package> packageToSave, Path destinationPath, PackageManagerSavePackageOptions options)
			: PackageToSave(std::move(packageToSave)), DestinationPath(std::move(destinationPath)), Options(std::move(options))
		{ }

		TShared<Package> PackageToSave; /**< Package to save. Same requirements as for PackageManager::SavePackage(). */
		Path DestinationPath; /**< Path, including the file name, to save the package to. */
		PackageManagerSavePackageOptions Options; /**< Options to control the save. */
	};

	/** Potential resulting status codes when attempting to acquire a package lock. */
	enum class AcquirePackageLockResult
	{
		Acquired, /**< Lock was acquired successfully. */
		NotAcquiredWriteLockHeld, /**< Lock was not acquired because someone else is holding a write lock. */
		NotAcquiredReadLockHeld,  /**< Lock was not acquired because someone else is holding a read lock. */
		NotAcquiredPackageNotFound, /**< Lock was not acquired because the package was not found. */
	};

	/** Information about an acquired package read lock. */
	struct PackageReadLock
	{
		B3D_EXPORT PackageReadLock(RuntimePackageInformation& runtimePackageInformation, Mutex& lockMutex, const char* lockReason);
		B3D_EXPORT ~PackageReadLock();

		/** Returns the package this lock is acquired for. */
		const TShared<Package>& GetPackage() const { return RuntimePackageInformation.LoadedPackage; }

		RuntimePackageInformation& RuntimePackageInformation;
		Mutex& LockMutex;

#if B3D_BUILD_TYPE_DEVELOPMENT
		const char* LockReason;
#endif
	};

	/** Information about an acquired package write lock. */
	struct PackageWriteLock
	{
		B3D_EXPORT PackageWriteLock(RuntimePackageInformation* runtimePackageInformation, Mutex& lockMutex, const char* lockReason);
		B3D_EXPORT ~PackageWriteLock();

		/** Returns the package this lock is acquired for. */
		B3D_EXPORT const TShared<Package>& GetPackage() const;

		/** Clears the package information. To be called when a package has been deleted while holding the write lock. */
		void ClearPackageInformation() { RuntimePackageInformation = nullptr; }

		RuntimePackageInformation* RuntimePackageInformation;
		Mutex& LockMutex;
	};

	/** A subresource, with a read lock on the package that holds it. See PackageManager::AcquireSubresourceReadLocks(). */
	struct SubresourceReadLock
	{
		SubresourceReadLock(TShared<const PackageResourceMetaData> metaData, TUnique<PackageReadLock> packageReadLock)
			: MetaData(std::move(metaData)), PackageReadLock(std::move(packageReadLock))
		{ }

		TShared<const PackageResourceMetaData> MetaData; /**< Package entry of the subresource. */
		TUnique<PackageReadLock> PackageReadLock; /**< Lock on the package that holds the subresource. */
	};

	/** Contains a path to a resource within a package. */
	struct ResourcePackagePath
	{
		Path PhysicalPackagePath; /**< Absolute physical path to the package containing the resource. */
		Path ResourcePathWithinPackage; /**< Path to the resource within the package. */
	};

	/** Describes how the file of a package changed. See PackageManager::OnPackageFileDidChange. */
	struct PackageFileChange
	{
		PackageFileChange(const Package& previousPackage, const Vector<PackageResourceChange>* resourceChanges, const Path& filePath)
			: PreviousPackage(previousPackage), ResourceChanges(resourceChanges), FilePath(filePath)
		{ }

		const Package& PreviousPackage; /**< Package that was using the file before the change. */
		const Vector<PackageResourceChange>* ResourceChanges; /**< Result of Package::Save() if the file was rewritten. Null if the existing data stayed as it was, because only the location of the file or the package meta-data changed, or because the operation failed. */
		Path FilePath; /**< Location of the file after the change. Empty if the file is no longer in use by the package manager. */
	};

	/**
	 * Handles loading, unloading and saving of packages.
	 *
	 * @note All methods are thread-safe unless otherwise noted.
	 */
	class PackageManager : public Module<PackageManager>
	{
	public:
		/**
		 * Triggered right before the file of a registered package gets replaced, written to, moved or stops being managed. Provides the package
		 * and the path to its file. Anything holding the file open must release it, or the operation may fail.
		 *
		 * Triggered on the thread performing the operation, while it is holding the write lock on the package, so handlers must not lock that package.
		 */
		Event<void(const Package&, const Path&)> OnPackageFileWillChange;

		/**
		 * Triggered once the operation announced by OnPackageFileWillChange has finished, whether it succeeded or not. Same threading rules apply.
		 */
		Event<void(const PackageFileChange&)> OnPackageFileDidChange;

		/**
		 * Loads a package from the provided @p packagePhysicalPath on disk. The package will remain loaded until explicitly unloaded via a call to Unload().
		 * If you request a package that was previously loaded, the existing package will be returned.
		 *
		 * @param	packagePhysicalPath		Path on disk from where to load the package.
		 * @param	virtualPathPrefix		If non-empty, this path will be added as a prefix to all resources within the package, so they may be loaded using
		 *									this path. (e.g. "/Game/Textures/" prefix path will allow loading of a resource within the package named "BrickAlbedo"
		 *									via "/Game/Textures/BrickAlbedo" path). Provided virtual prefix path is ignored if the package is previously loaded.
		 * @return							Lock that can be used for accessing the newly or previously loaded package, if successful. Null otherwise. Lock
		 *									must be kept alive as long as you are accessing the underlying package.
		 */
		B3D_EXPORT TUnique<PackageReadLock> LoadOrGetPackage(const Path& packagePhysicalPath, const Path& virtualPathPrefix = Path::kBlank);

		/**
		 * Loads all packages within the folder. All loaded packages will remain loaded until explicitly unloaded via a call to Unload(). If a package is already
		 * loaded, no operation will be performed for that package.
		 *
		 * @param	folderPath					Path to the folder which to search for packages.
		 * @param	recursive					If true, child folders of @p folderPath will also be searched for packages to load.
		 * @param	virtualPathPrefix			If non-empty, this path will be added as a prefix to all resources within the package, so they may be loaded using
		 *										this path. (e.g. "/Game/Textures/" prefix path will allow loading of a resource within the package named "BrickAlbedo"
		 *										via "/Game/Textures/BrickAlbedo" path). Provided virtual prefix path is ignored if the package is previously loaded.
		 * @param	addSubFoldersToVirtualPath	If this is true, then any sub-folders found in @p folderPath will be appended to @p virtualPathPrefix, for any
		 *										resources in those folders. If false, all resources will be registered directly with @p virtualPathPrefix
		 *										virtual path, provided it is not empty.
		 */
		B3D_EXPORT void LoadPackages(const Path& folderPath, bool recursive = true, const Path& virtualPathPrefix = Path::kBlank, bool addSubFoldersToVirtualPath = true);

		/**
		 * Saves a package to a provided location on disk. 
		 *
		 * @param package			Package to save. 
		 * @param destinationPath	Path (including file name) to save the package to.
		 * @param options			Options to control the save process.
		 * @return					Write lock on the newly acquired package, or null if the save failed and the package was not written to
		 *							@p destinationPath. The failure is logged.
		 *
		 * @note	If a package at @p destinationPath is already loaded, OnPackageFileWillChange is triggered before the file is replaced. Any stream
		 *			still open on that file afterwards makes the save fail on platforms that enforce file sharing on removal.
		 * @note	@p package must not be tracked by the package manager, or the save fails. To change a tracked package, clone it while holding a
		 *			read lock (see Package::Clone()), release the lock, change the clone and save the clone. A brand new package can be provided as
		 *			is, as long as you ensure no other operations are being performed on it.
		 *			If a read lock for a package is held, the save operation at that same location will result in a deadlock.
		 */
		B3D_EXPORT TUnique<PackageWriteLock> SavePackage(const TShared<Package>& package, const Path& destinationPath, const PackageManagerSavePackageOptions& options);

		/**
		 * Saves several packages as one change: a load sees either all of them as they were or all of them as saved, never some of each.
		 * Writes each package to a temporary file (see PackageManagerSavePackageOptions::TemporaryFolder), then takes the write locks of all
		 * destinations at once, waiting without holding any of them while one is in use, and puts every file in place before registering any
		 * of them. If any package can't be saved, none is: the files already put in place are replaced by the old ones again, and the failure
		 * is logged. 
		 *
		 * @param	requests	Packages to save.
		 * @return				Write locks of the saved packages, in the order of @p requests, held until released. Empty if nothing was saved.
		 *
		 * @note	Atomic for this process only. A crash while the files are put in place can leave some saved and others not.
		 */
		B3D_EXPORT Vector<TUnique<PackageWriteLock>> SavePackages(const Vector<PackageSaveRequest>& requests);

		/**
		 * Unloads a package at the specified path. The file itself stays where it is, but it stops being managed, so OnPackageFileWillChange is
		 * triggered and the file can be removed afterwards.
		 *
		 * @param	packagePath		Physical path to the package to unload.
		 */
		B3D_EXPORT void UnloadPackage(const Path& packagePath);

		/**
		 * Moves or renames an existing package to a new physical location while keeping all the package references intact.
		 *
		 * @param	packageWriteLock	Write lock for the package to update the physical path for.
		 * @param	newPath				New physical path for the package.
		 * @return						True if the package was moved. False if it stayed at its old location, in which case the failure is logged.
		 */
		B3D_EXPORT bool ChangePhysicalPackagePath(const PackageWriteLock& packageWriteLock, const Path& newPath);

		/**
		 * Changes the virtual paths for all the resources in the provided package. You should call this if you want to change the virtual path prefix
		 * for a package, but also if any of the resource paths within the package change.
		 *
		 * @param	packageWriteLock		Write lock for the package to update the virtual path for.
		 * @param	newVirtualPathPrefix	New virtual path for the package.
		 */
		B3D_EXPORT void ChangeVirtualPackagePath(const PackageWriteLock& packageWriteLock, const Path& newVirtualPathPrefix);

		/**
		 * Updates meta-data of a previously saved package. The package file gets opened for writing, so OnPackageFileWillChange is triggered first.
		 * Afterwards GetResourceMetaData() returns the package's entries as the package holds them, with any user meta-data set since it was
		 * registered (see Package::SetResourceMetaData()).
		 *
		 * @param	packageWriteLock	Write lock for the package to update the meta-data for.
		 * @return						True if no errors occurred during the process. False if errors occurred, or if the meta-data doesn't fit in the package,
		 *								in which case you should re-attempt a full save.
		 */
		B3D_EXPORT bool SavePackageMetaData(const PackageWriteLock& packageWriteLock);

		/**
		 * Attempts to lock a package for reading. Locking the package before performing read operations ensures that the
		 * package is not modified or destroying while a read operation is in progress. 
		 *
		 * @param	physicalPackagePath			Absolute path to the package to lock.
		 * @param	options						Options that control how is the lock acquired.
		 * @param	outLock						Acquired lock, if successful. Package will remain locked until this object goes out of scope.
		 * @return								Information if the lock was acquired or not.
		 */
		B3D_EXPORT AcquirePackageLockResult AcquireReadLock(const Path& physicalPackagePath, const AcquirePackageReadLockOptions& options, TUnique<PackageReadLock>& outLock);

		/**
		 * Same as the overload that accepts a path, but locks the registered package that holds a resource. Finds and locks the package in one
		 * step, so it can't be moved or removed in between.
		 *
		 * @param	resourceId					ID of the resource.
		 * @param	options						Options that control how is the lock acquired. AcquirePackageReadLockOptions::LoadIfMissing and
		 *										AcquirePackageReadLockOptions::VirtualPathPrefix are ignored, as a package must be registered to be found.
		 * @param	outLock						Acquired lock, if successful. Package will remain locked until this object goes out of scope.
		 * @return								Information if the lock was acquired or not.
		 */
		B3D_EXPORT AcquirePackageLockResult AcquireReadLock(const UUID& resourceId, const AcquirePackageReadLockOptions& options, TUnique<PackageReadLock>& outLock);

		/**
		 * Attempts to lock a package for writing. Locking the package before performing write operations ensures that any existing read or write operations
		 * are allowed to finish, and that any new read or write operations do not start until the write lock is released.
		 *
		 * @param	physicalPackagePath			Absolute path to the package to lock.
		 * @param	options						Options that control how is the lock acquired.
		 * @param	outLock						Acquired lock, if successful. Package will remain locked until this object goes out of scope.
		 * @return								Information if the lock was acquired or not.
		 */
		B3D_EXPORT AcquirePackageLockResult AcquireWriteLock(const Path& physicalPackagePath, const AcquirePackageWriteLockOptions& options, TUnique<PackageWriteLock>& outLock);

		/**
		 * Locks several packages for writing at once, as AcquireWriteLock() locks one. Waits, holding none of the locks, until it can acquire
		 * all of them.
		 *
		 * @param	physicalPackagePaths	Absolute paths to the packages to lock, each different.
		 * @param	options					Options that control how the locks are acquired, the same for every package. A package it creates
		 *									gets options.VirtualPathPrefix.
		 * @param	outLocks				Acquired locks, in the order of @p physicalPackagePaths, if all were acquired. Each package remains
		 *									locked until its lock goes out of scope.
		 * @return							Acquired if all locks were acquired. Otherwise why one of them wasn't, and no lock is held.
		 */
		B3D_EXPORT AcquirePackageLockResult AcquireWriteLocks(const Vector<Path>& physicalPackagePaths, const AcquirePackageWriteLockOptions& options,
			Vector<TUnique<PackageWriteLock>>& outLocks);

		/**
		 * Finds the subresources of a resource in registered packages, and locks the packages that hold them for reading, in one step: no package
		 * can change between being found and being locked. Only returns subresources that belong to the data version of the resource's entry (see
		 * PackageResourceMetaData::ParentDataVersion). Waits while one of the packages is locked for writing.
		 *
		 * @param	parentPackageReadLock	Lock on the package that holds the resource.
		 * @param	parentId				ID of the resource.
		 * @param	lockReason				Reason for acquiring the locks, for debugging only.
		 * @return							One entry for each subresource, in no particular order. Each has its own lock, also if they share a
		 *									package. Empty if there are none.
		 */
		B3D_EXPORT Vector<SubresourceReadLock> AcquireSubresourceReadLocks(const PackageReadLock& parentPackageReadLock, const UUID& parentId, const char* lockReason = nullptr);

		/**
		 * Resolves a physical path to a resource into a physical path to the package, and a path to the resource within the package.
		 *
		 * @param physicalResourcePath		Physical path to the resource in the package, e.g. 'D:/path/to/package.b3d/path/to/resource'. Must be absolute.
		 * @return							If the provided path is valid, returns a structure with a physical path to the package, and path to the resource
		 *									within that package. Returns null otherwise.
		 */
		B3D_EXPORT TOptional<ResourcePackagePath> TryResolvePhysicalResourcePath(const Path& physicalResourcePath) const;

		/**
		 * Resolves a virtual path to a resource into a physical path to the package, and a path to the resource within the package.
		 *
		 * @param virtualResourcePath		Virtual path to the resource, e.g. '/game/textures/path/to/resource'.
		 * @return							If provided path can be resolved, returns a structure with a physical path to the package, and path to the resource
		 *									within that package. Returns null otherwise.
		 */
		B3D_EXPORT TOptional<ResourcePackagePath> TryResolveVirtualResourcePath(const Path& virtualResourcePath) const;

		/**
		 * Attempts to retrieve a path to the package the resource is located in.
		 *
		 * @param resourceId		ID of the resource.
		 * @return					Path to the package if the resource was located, or null otherwise.
		 */
		B3D_EXPORT TOptional<Path> TryGetPackagePathForResource(const UUID& resourceId);

		/**
		 * Returns the package entry of the resource with ID @p resourceId, if a registered package holds the resource. Null otherwise.
		 * Reads no package and takes no package lock.
		 */
		B3D_EXPORT TShared<const PackageResourceMetaData> GetResourceMetaData(const UUID& resourceId) const;

		/**
		 * Returns the size of the resource with ID @p resourceId in the file of the registered package that holds it, in bytes (see
		 * Package::GetResourceSizeInDataStream()). 0 if no registered package holds the resource. Reads no package and takes no package lock.
		 */
		B3D_EXPORT u64 GetResourceSizeInDataStream(const UUID& resourceId) const;

		/**
		 * Returns the IDs of the subresources of @p parentId in registered packages, in no particular order. Empty if it has none. The
		 * parent itself doesn't need to be registered. Use TryGetPackagePathForResource() to find the package of each.
		 */
		B3D_EXPORT Vector<UUID> CreateSubresourceIdList(const UUID& parentId) const;

		/**
		 * Calls the provided callback with the meta-data of every resource located directly within the provided virtual
		 * folder, in no particular order. Only resources of already loaded packages are considered, and no resource data is
		 * loaded.
		 *
		 * @param virtualFolderPath		Virtual path of the folder to enumerate, e.g. '/B3D/EngineData/Fonts/'.
		 * @param callback				Called once per matching resource, with its virtual path and its meta-data. Called
		 *								while the containing package is locked, so it must not call back into PackageManager.
		 * @param typeId				If non-zero, only resources whose RTTI type matches this ID are enumerated.
		 */
		B3D_EXPORT void EnumerateResourceMetaData(const Path& virtualFolderPath, const std::function<void(const Path&, const PackageResourceMetaData&)>& callback, u32 typeId = 0);

	private:
		/**
		 * Registers all required resource path/id mappings for all resources in the package, and marks the package as tracked (see
		 * Package::SetIsTrackedByPackageManager()). Package read or write lock must be acquired, and package manager mutex must be locked by the caller.
		 */
		void LoadPackageResourceInformation(Package& package, const Path& physicalPackagePath, const Path& virtualPathPrefix);

		/**
		 * Clears all resource path/id mappings for all resources in the package, and marks the package as no longer tracked. Package read or
		 * write lock must be acquired, and package manager mutex must be locked by the caller.
		 */
		void ClearPackageResourceInformation(Package& package, const Path& virtualPathPrefix);

		/** Information about a resource in a registered package. */
		struct RegisteredResourceInformation
		{
			RegisteredResourceInformation(const UUID& packageId, TShared<const PackageResourceMetaData> metaData, u64 sizeInDataStream)
				: PackageId(packageId), MetaData(std::move(metaData)), SizeInDataStream(sizeInDataStream)
			{ }

			UUID PackageId; /**< ID of the package that holds the resource. */
			TShared<const PackageResourceMetaData> MetaData; /**< Package entry of the resource. Never null. */
			u64 SizeInDataStream; /**< Size of the resource in the package file, in bytes. */
		};

		UnorderedMap<Path, TShared<RuntimePackageInformation>> mPackagesByPath;
		UnorderedMap<UUID, TShared<RuntimePackageInformation>> mPackagesById;

		UnorderedMap<UUID, RegisteredResourceInformation> mResourceInformationById;
		UnorderedMap<UUID, UnorderedSet<UUID>> mSubresourceIdsByParentId;
		UnorderedMap<Path, ResourcePackagePath> mVirtualPathToResourcePackagePath;

		mutable Mutex mMutex;
	};

	/** Provides easier access to PackageManager. */
	B3D_EXPORT PackageManager& GetPackageManager();

	/** @} */
} // namespace b3d
