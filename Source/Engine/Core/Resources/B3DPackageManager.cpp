//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Resources/B3DPackageManager.h"

#include "FileSystem/B3DDataStream.h"
#include "Resources/B3DPackage.h"
#include "FileSystem/B3DFileSystem.h"

using namespace b3d;

PackageReadLock::PackageReadLock(struct RuntimePackageInformation& runtimePackageInformation, Mutex& lockMutex, const char* lockReason)
	: RuntimePackageInformation(runtimePackageInformation), LockMutex(lockMutex)
#if B3D_BUILD_TYPE_DEVELOPMENT
	, LockReason(lockReason)
#endif
{
	// NOTE: Mutex must be locked at this point
	runtimePackageInformation.AcquiredReadLockCount++;

#if B3D_BUILD_TYPE_DEVELOPMENT
	runtimePackageInformation.ReadLockReasons.Add(lockReason);
#endif
}

PackageReadLock::~PackageReadLock()
{
	// Kept until the end, as once it is released a writer can unload the package, which frees its information
	Lock lock(LockMutex);

	if(B3D_ENSURE(RuntimePackageInformation.AcquiredReadLockCount > 0))
	{
		RuntimePackageInformation.AcquiredReadLockCount--;

#if B3D_BUILD_TYPE_DEVELOPMENT
		auto found = std::find(RuntimePackageInformation.ReadLockReasons.begin(), RuntimePackageInformation.ReadLockReasons.end(), LockReason);
		if(found != RuntimePackageInformation.ReadLockReasons.end())
			RuntimePackageInformation.ReadLockReasons.erase(found);
#endif
	}

	RuntimePackageInformation.LoadSignal.NotifyAll();
}
PackageWriteLock::PackageWriteLock(struct RuntimePackageInformation* runtimePackageInformation, Mutex& lockMutex, const char* lockReason)
	: RuntimePackageInformation(runtimePackageInformation), LockMutex(lockMutex)
{
	// NOTE: Mutex must be locked at this point
#if B3D_BUILD_TYPE_DEVELOPMENT
	runtimePackageInformation->WriteLockReason = lockReason;
#endif
}

PackageWriteLock::~PackageWriteLock()
{
	Lock lock(LockMutex);

	if(RuntimePackageInformation == nullptr)
		return;

	B3D_ASSERT(RuntimePackageInformation->LoadedPackage != nullptr);
	B3D_ASSERT(RuntimePackageInformation->AcquiredReadLockCount == 0);

	RuntimePackageInformation->AcquiredWriteLock = false;

#if B3D_BUILD_TYPE_DEVELOPMENT
	RuntimePackageInformation->WriteLockReason = nullptr;
#endif

	RuntimePackageInformation->LoadSignal.NotifyAll();
}

const TShared<Package>& PackageWriteLock::GetPackage() const
{
	static TShared<Package> kNullPackage;
	return RuntimePackageInformation != nullptr ? RuntimePackageInformation->LoadedPackage : kNullPackage;
}

TUnique<PackageReadLock> PackageManager::LoadOrGetPackage(const Path& packagePhysicalPath, const Path& virtualPathPrefix)
{
	AcquirePackageReadLockOptions readLockOptions(true, true, "LoadOrGetPackage");
	readLockOptions.VirtualPathPrefix = virtualPathPrefix;

	TUnique<PackageReadLock> readLock;
	const AcquirePackageLockResult lockResult = AcquireReadLock(packagePhysicalPath, readLockOptions, readLock);

	if(lockResult == AcquirePackageLockResult::Acquired && readLock != nullptr)
		return readLock;

	return nullptr;
}

void PackageManager::LoadPackages(const Path& folderPath, bool recursive, const Path& virtualPathPrefix, bool addSubFoldersToVirtualPath)
{
	auto fnOnFileFound = [this, &folderPath, &virtualPathPrefix, addSubFoldersToVirtualPath](const Path& path) -> bool
	{
		if(path.GetExtension() == Package::kPackageExtension)
		{
			Path virtualPath = virtualPathPrefix;
			if(!virtualPathPrefix.IsEmpty() && addSubFoldersToVirtualPath)
			{
				const Path& relativePath = path.GetRelative(folderPath);

				if(relativePath.GetDirectoryCount() > 0)
					virtualPath = Path::Combine(virtualPathPrefix, relativePath.GetDirectory());
			}

			TUnique<PackageReadLock> readLock = LoadOrGetPackage(path, virtualPath);
			(void)readLock;
		}

		return true;
	};

	FileSystem::Iterate(folderPath, fnOnFileFound, nullptr, recursive);
}

TUnique<PackageWriteLock> PackageManager::SavePackage(const TShared<Package>& package, const Path& destinationPath, const PackageManagerSavePackageOptions& options)
{
	Vector<PackageSaveRequest> requests;
	requests.push_back(PackageSaveRequest(package, destinationPath, options));

	Vector<TUnique<PackageWriteLock>> writeLocks = SavePackages(requests);
	if(writeLocks.empty())
		return nullptr;

	return std::move(writeLocks[0]);
}

Vector<TUnique<PackageWriteLock>> PackageManager::SavePackages(const Vector<PackageSaveRequest>& requests)
{
	const u32 requestCount = (u32)requests.size();
	for(u32 requestIndex = 0; requestIndex < requestCount; ++requestIndex)
	{
		const PackageSaveRequest& request = requests[requestIndex];
		const Path& destinationPath = request.DestinationPath;

		if(request.PackageToSave == nullptr)
		{
			B3D_LOG(Error, LogResources, "Cannot save package. Provided package for path '{0}' is empty.", destinationPath);
			return {};
		}

		if(!destinationPath.IsAbsolute())
		{
			B3D_LOG(Error, LogResources, "Cannot save package. Provided path '{0}' is not absolute.", destinationPath);
			return {};
		}

		// Overwriting must go through a clone to ensure atomicity
		if(request.PackageToSave->IsTrackedByPackageManager())
		{
			B3D_LOG(Error, LogResources, "Cannot save package '{0}'. The package is tracked by the package manager; save a clone of it instead (see Package::Clone()).", destinationPath);
			return {};
		}

		if(!request.Options.Overwrite && FileSystem::IsFile(destinationPath))
		{
			B3D_LOG(Error, LogResources, "Cannot save package. File exists at provided path '{0}'.", destinationPath);
			return {};
		}

		for(u32 otherRequestIndex = 0; otherRequestIndex < requestIndex; ++otherRequestIndex)
		{
			if(requests[otherRequestIndex].DestinationPath == destinationPath || requests[otherRequestIndex].PackageToSave == request.PackageToSave)
			{
				B3D_LOG(Error, LogResources, "Cannot save package '{0}'. Another package saved with it is the same package, or has the same path.", destinationPath);
				return {};
			}
		}
	}

	// Written before any lock is taken, so that loads aren't held up meanwhile
	Vector<Path> temporaryPaths;
	Vector<Vector<PackageResourceChange>> resourceChanges;

	const auto fnRemoveTemporaryFiles = [&temporaryPaths](u32 firstIndex)
	{
		for(u32 index = firstIndex; index < (u32)temporaryPaths.size(); ++index)
			FileSystem::Remove(temporaryPaths[index]);
	};

	for(const PackageSaveRequest& request : requests)
	{
		const Path& destinationPath = request.DestinationPath;
		const Path temporaryFolder = request.Options.TemporaryFolder.IsEmpty() ? destinationPath.GetParent() : request.Options.TemporaryFolder;
		if(!FileSystem::Exists(temporaryFolder))
			FileSystem::CreateFolder(temporaryFolder);

		const Path temporaryPath = Path::Combine(temporaryFolder, Path(destinationPath.GetFilename() + "." + UUIDGenerator::GenerateRandom().ToString() + ".tmp"));
		const TShared<DataStream> temporaryPackageStream = FileSystem::CreateAndOpenFile(temporaryPath);
		if(temporaryPackageStream == nullptr)
		{
			B3D_LOG(Error, LogResources, "Cannot save package '{0}'. Failed to create a temporary file at '{1}'.", destinationPath, temporaryPath);
			fnRemoveTemporaryFiles(0);
			return {};
		}

		temporaryPaths.push_back(temporaryPath);

		SavePackageOptions savePackageOptions;
		savePackageOptions.CompressResources = request.Options.Compress;
		savePackageOptions.MetaDataPaddingByteCount = request.Options.MetaDataPaddingByteCount;

		TResult<Vector<PackageResourceChange>> saveResult = request.PackageToSave->Save(temporaryPackageStream, savePackageOptions);
		const bool streamClosed = temporaryPackageStream->Close();

		if(!saveResult.IsSuccessful() || !streamClosed)
		{
			B3D_LOG(Error, LogResources, "Cannot save package '{0}'. Failed to write the package data.", destinationPath);
			fnRemoveTemporaryFiles(0);
			return {};
		}

		resourceChanges.push_back(std::move(saveResult.Output));
	}

	// All write locks are taken at once. A writer that held one while waiting for another could wait for a load that holds the other while
	// waiting for the one.
	Vector<Path> destinationPaths;
	for(const PackageSaveRequest& request : requests)
		destinationPaths.push_back(request.DestinationPath);

	Vector<TUnique<PackageWriteLock>> writeLocks;
	const AcquirePackageLockResult lockResult = AcquireWriteLocks(destinationPaths, AcquirePackageWriteLockOptions(true, true, "Save packages"), writeLocks);
	if(!B3D_ENSURE(lockResult == AcquirePackageLockResult::Acquired))
	{
		fnRemoveTemporaryFiles(0);
		return {};
	}

	Vector<TShared<Package>> originalPackages;
	for(u32 requestIndex = 0; requestIndex < requestCount; ++requestIndex)
	{
		originalPackages.push_back(writeLocks[requestIndex]->GetPackage());

		if(originalPackages[requestIndex] != nullptr)
			OnPackageFileWillChange(*originalPackages[requestIndex], requests[requestIndex].DestinationPath);
	}

	// Each old file is renamed to a backup next to it, so that it can be put back until every new file is in place
	Vector<Path> backupPaths(requestCount);
	u32 placedCount = 0;
	bool placingFailed = false;
	for(; placedCount < requestCount; ++placedCount)
	{
		const Path& destinationPath = requests[placedCount].DestinationPath;
		const Path destinationFolder = destinationPath.GetParent();
		if(!FileSystem::Exists(destinationFolder))
			FileSystem::CreateFolder(destinationFolder);

		if(FileSystem::IsFile(destinationPath))
		{
			const Path backupPath = Path::Combine(destinationFolder, Path(destinationPath.GetFilename() + "." + UUIDGenerator::GenerateRandom().ToString() + ".backup"));
			if(!FileSystem::Move(destinationPath, backupPath, false))
			{
				placingFailed = true;
				break;
			}

			backupPaths[placedCount] = backupPath;
		}

		if(!FileSystem::Move(temporaryPaths[placedCount], destinationPath, false))
		{
			placingFailed = true;
			break;
		}
	}

	if(placingFailed)
	{
		B3D_LOG(Error, LogResources, "Cannot save package '{0}'. Failed to move the package data into place. Is something else using the file?", requests[placedCount].DestinationPath);

		for(u32 requestIndex = 0; requestIndex <= placedCount; ++requestIndex)
		{
			const Path& destinationPath = requests[requestIndex].DestinationPath;
			if(requestIndex < placedCount)
				FileSystem::Remove(destinationPath);

			if(!backupPaths[requestIndex].IsEmpty() && !FileSystem::Move(backupPaths[requestIndex], destinationPath, false))
				B3D_LOG(Error, LogResources, "Failed to restore package '{0}'. Its previous file is '{1}'.", destinationPath, backupPaths[requestIndex]);
		}

		fnRemoveTemporaryFiles(placedCount);

		for(u32 requestIndex = 0; requestIndex < requestCount; ++requestIndex)
		{
			if(originalPackages[requestIndex] != nullptr)
				OnPackageFileDidChange(PackageFileChange(*originalPackages[requestIndex], nullptr, requests[requestIndex].DestinationPath));
		}

		// With no existing package to return to, the entries the write locks created must not stay registered
		Lock lock(mMutex);
		for(u32 requestIndex = 0; requestIndex < requestCount; ++requestIndex)
		{
			if(originalPackages[requestIndex] != nullptr)
				continue;

			writeLocks[requestIndex]->RuntimePackageInformation->AcquiredWriteLock = false;
			writeLocks[requestIndex]->RuntimePackageInformation->LoadSignal.NotifyAll();

			mPackagesByPath.erase(requests[requestIndex].DestinationPath);
			writeLocks[requestIndex]->ClearPackageInformation();
		}

		return {};
	}

	for(const PackageSaveRequest& request : requests)
		request.PackageToSave->AssociateFileWithPackage(request.DestinationPath);

	{
		Lock lock(mMutex);

		// Every old package is unregistered before any new one is registered, as resources may have moved between them
		for(u32 requestIndex = 0; requestIndex < requestCount; ++requestIndex)
		{
			if(originalPackages[requestIndex] == nullptr)
				continue;

			mPackagesById.erase(originalPackages[requestIndex]->GetPackageId());
			ClearPackageResourceInformation(*originalPackages[requestIndex], writeLocks[requestIndex]->RuntimePackageInformation->VirtualPathPrefix);
		}

		for(u32 requestIndex = 0; requestIndex < requestCount; ++requestIndex)
		{
			const PackageSaveRequest& request = requests[requestIndex];
			RuntimePackageInformation* const runtimePackageInformation = writeLocks[requestIndex]->RuntimePackageInformation;

			if(originalPackages[requestIndex] != nullptr && request.Options.CopyLoadStatesOnOverwrite)
				request.PackageToSave->CopyResourceLoadStatesFromClone(*originalPackages[requestIndex]);

			mPackagesById[request.PackageToSave->GetPackageId()] = mPackagesByPath[request.DestinationPath];
			LoadPackageResourceInformation(*request.PackageToSave, request.DestinationPath, request.Options.VirtualPathPrefix);

			runtimePackageInformation->LoadedPackage = request.PackageToSave;
			runtimePackageInformation->VirtualPathPrefix = request.Options.VirtualPathPrefix;
		}
	}

	for(const Path& backupPath : backupPaths)
	{
		if(!backupPath.IsEmpty())
			FileSystem::Remove(backupPath);
	}

	for(u32 requestIndex = 0; requestIndex < requestCount; ++requestIndex)
	{
		if(originalPackages[requestIndex] != nullptr)
			OnPackageFileDidChange(PackageFileChange(*originalPackages[requestIndex], &resourceChanges[requestIndex], requests[requestIndex].DestinationPath));
	}

	return writeLocks;
}

void PackageManager::UnloadPackage(const Path& packagePath)
{
	if(!packagePath.IsAbsolute())
	{
		B3D_LOG(Warning, LogResources, "Cannot delete package. Provided path '{0}' is not absolute.", packagePath);
		return;
	}

	TUnique<PackageWriteLock> packageWriteLock;
	const AcquirePackageLockResult acquireLockResult = AcquireWriteLock(packagePath, AcquirePackageWriteLockOptions(), packageWriteLock);

	if(acquireLockResult != AcquirePackageLockResult::Acquired)
		return;

	if(!B3D_ENSURE(packageWriteLock != nullptr))
		return;

	const TShared<Package> package = packageWriteLock->GetPackage();
	OnPackageFileWillChange(*package, packagePath);

	// The file itself doesn't change, and removing the package below ends the protection of the write lock
	OnPackageFileDidChange(PackageFileChange(*package, nullptr, Path::kBlank));

	{
		Lock lock(mMutex);

		mPackagesById.erase(package->GetPackageId());
		ClearPackageResourceInformation(*package, packageWriteLock->RuntimePackageInformation->VirtualPathPrefix);

		package->AssociateFileWithPackage(Path::kBlank);

		// Clear the package here, because if anything releases the last instance of TShared<Package> while mMutex is held, it will try to
		// destroy the resources within the package, will try to acquire mMutex, and will deadlock.
		packageWriteLock->RuntimePackageInformation->LoadedPackage = nullptr;

		// Threads waiting for the package find it gone once woken
		packageWriteLock->RuntimePackageInformation->AcquiredWriteLock = false;
		packageWriteLock->RuntimePackageInformation->LoadSignal.NotifyAll();

		mPackagesByPath.erase(packagePath);
		packageWriteLock->ClearPackageInformation();
	}
}

bool PackageManager::ChangePhysicalPackagePath(const PackageWriteLock& packageWriteLock, const Path& newPath)
{
	if(!newPath.IsAbsolute())
	{
		B3D_LOG(Warning, LogResources, "Cannot change physical package path. Provided path '{0}' is not absolute.", newPath);
		return false;
	}

	const Path physicalPackagePath = packageWriteLock.RuntimePackageInformation->PhysicalPath;
	const TShared<Package>& package = packageWriteLock.GetPackage();
	{
		Lock lock(mMutex);

		const auto foundSourcePackage = mPackagesByPath.find(physicalPackagePath);
		if(!B3D_ENSURE(foundSourcePackage != mPackagesByPath.end()))
			return false;

		if(mPackagesByPath.find(newPath) != mPackagesByPath.end())
		{
			B3D_LOG(Warning, LogResources, "Cannot change physical package path. Another package already exists at location '{0}'.", newPath);
			return false;
		}

		// Reserves the destination until the file is in place. Others see the write lock we are holding, and wait for it.
		mPackagesByPath[newPath] = foundSourcePackage->second;
	}

	OnPackageFileWillChange(*package, physicalPackagePath);

	const bool moved = FileSystem::Move(physicalPackagePath, newPath, false);
	{
		Lock lock(mMutex);

		mPackagesByPath.erase(moved ? physicalPackagePath : newPath);

		if(moved)
		{
			packageWriteLock.RuntimePackageInformation->PhysicalPath = newPath;
			package->AssociateFileWithPackage(newPath);
		}
	}

	OnPackageFileDidChange(PackageFileChange(*package, nullptr, moved ? newPath : physicalPackagePath));

	return moved;
}

void PackageManager::ChangeVirtualPackagePath(const PackageWriteLock& packageWriteLock, const Path& newVirtualPathPrefix)
{
	const TShared<Package>& package = packageWriteLock.GetPackage();
	const Path& oldVirtualPathPrefix = packageWriteLock.RuntimePackageInformation->VirtualPathPrefix;
	{
		Lock lock(mMutex);

		const Vector<UUID>& resourceIds = package->CreateResourceIdList();
		for(const auto& resourceId : resourceIds)
		{
			const TShared<const PackageResourceMetaData>& resourceMetaData = package->GetResourceMetaData(resourceId);
			if(!B3D_ENSURE(resourceMetaData))
				continue;

			if(!oldVirtualPathPrefix.IsEmpty())
			{
				const Path& oldVirtualResourcePath = Path::Combine(oldVirtualPathPrefix, resourceMetaData->Path);
				mVirtualPathToResourcePackagePath.erase(oldVirtualResourcePath);
			}

			ResourcePackagePath resourcePackagePath;
			resourcePackagePath.PhysicalPackagePath = packageWriteLock.RuntimePackageInformation->PhysicalPath;
			resourcePackagePath.ResourcePathWithinPackage = resourceMetaData->Path;

			const Path& newVirtualResourcePath = Path::Combine(newVirtualPathPrefix, resourceMetaData->Path);
			mVirtualPathToResourcePackagePath.insert(std::make_pair(newVirtualResourcePath, resourcePackagePath));
		}
	}
}

bool PackageManager::SavePackageMetaData(const PackageWriteLock& packageWriteLock)
{
	const Path& physicalPathToPackage = packageWriteLock.RuntimePackageInformation->PhysicalPath;
	const TShared<Package>& package = packageWriteLock.GetPackage();

	if(!B3D_ENSURE(package != nullptr))
		return false;

	OnPackageFileWillChange(*package, physicalPathToPackage);

	bool result = false;
	{
		const TShared<DataStream> packageDataStream = FileSystem::OpenFile(physicalPathToPackage, FileAccessFlag::Read | FileAccessFlag::Write);
		if(B3D_ENSURE(packageDataStream != nullptr))
		{
			result = package->SaveMetaData(packageDataStream);
			B3D_ENSURE(packageDataStream->Close());
		}
	}

	// Package::SetResourceMetaData() replaces entries of a registered package
	{
		Lock lock(mMutex);

		const Vector<UUID>& resourceIds = package->CreateResourceIdList();
		for(const auto& resourceId : resourceIds)
		{
			const TShared<const PackageResourceMetaData>& resourceMetaData = package->GetResourceMetaData(resourceId);
			if(!B3D_ENSURE(resourceMetaData))
				continue;

			if(const auto found = mResourceInformationById.find(resourceId); found != mResourceInformationById.end())
				found->second.MetaData = resourceMetaData;
		}
	}

	OnPackageFileDidChange(PackageFileChange(*package, nullptr, physicalPathToPackage));
	
	return result;
}

TOptional<ResourcePackagePath> PackageManager::TryResolvePhysicalResourcePath(const Path& physicalResourcePath) const
{
	if(!physicalResourcePath.IsAbsolute())
		return {};

	ResourcePackagePath resourcePackagePath;
	if(Package::BreakCombinedPackagePath(physicalResourcePath, resourcePackagePath.PhysicalPackagePath, resourcePackagePath.ResourcePathWithinPackage))
		return resourcePackagePath;

	return {};
}

TOptional<ResourcePackagePath> PackageManager::TryResolveVirtualResourcePath(const Path& virtualResourcePath) const
{
	Lock lock(mMutex);
	if(auto found = mVirtualPathToResourcePackagePath.find(virtualResourcePath); found != mVirtualPathToResourcePackagePath.end())
		return found->second;

	return {};
}

TOptional<Path> PackageManager::TryGetPackagePathForResource(const UUID& resourceId)
{
	Lock lock(mMutex);
	if(auto foundResource = mResourceInformationById.find(resourceId); foundResource != mResourceInformationById.end())
	{
		if(auto foundPackage = mPackagesById.find(foundResource->second.PackageId); foundPackage != mPackagesById.end())
			return foundPackage->second->PhysicalPath;
	}

	return {};
}

TShared<const PackageResourceMetaData> PackageManager::GetResourceMetaData(const UUID& resourceId) const
{
	Lock lock(mMutex);

	const auto found = mResourceInformationById.find(resourceId);
	if(found == mResourceInformationById.end())
		return nullptr;

	return found->second.MetaData;
}

u64 PackageManager::GetResourceSizeInDataStream(const UUID& resourceId) const
{
	Lock lock(mMutex);

	const auto found = mResourceInformationById.find(resourceId);
	return found != mResourceInformationById.end() ? found->second.SizeInDataStream : 0;
}

Vector<UUID> PackageManager::CreateSubresourceIdList(const UUID& parentId) const
{
	Lock lock(mMutex);

	const auto found = mSubresourceIdsByParentId.find(parentId);
	if(found == mSubresourceIdsByParentId.end())
		return Vector<UUID>();

	return Vector<UUID>(found->second.begin(), found->second.end());
}

void PackageManager::EnumerateResourceMetaData(const Path& virtualFolderPath, const std::function<void(const Path&, const PackageResourceMetaData&)>& callback, u32 typeId)
{
	const Path folderPath = virtualFolderPath.GetDirectory();

	// Acquiring a package read lock locks the manager mutex as well, so candidates are collected up front and the mutex
	// released again before any of them is resolved.
	Vector<std::pair<Path, ResourcePackagePath>> candidates;
	{
		Lock lock(mMutex);

		// TODO - We're iterating all registered packages here, which could be pretty slow. An acceleration structure that allows per-folder filtering would be good here.
		// - Also optionally extend this method to search recursively as well
		for(const auto& entry : mVirtualPathToResourcePackagePath)
		{
			if(entry.first.GetDirectory().Equals(folderPath))
				candidates.push_back(entry);
		}
	}

	for(const auto& [virtualPath, resourcePackagePath] : candidates)
	{
		TUnique<PackageReadLock> readLock;
		AcquirePackageReadLockOptions readLockOptions(false, true, "Enumerate meta-data");

		const AcquirePackageLockResult lockResult = AcquireReadLock(resourcePackagePath.PhysicalPackagePath, readLockOptions, readLock);
		if(lockResult != AcquirePackageLockResult::Acquired || readLock == nullptr)
			continue;

		const TShared<Package>& package = readLock->GetPackage();
		if(!B3D_ENSURE(package != nullptr))
			continue;

		const TShared<const PackageResourceMetaData> metaData = package->GetResourceMetaData(resourcePackagePath.ResourcePathWithinPackage);
		if(metaData == nullptr)
			continue;

		if(typeId != 0 && metaData->TypeId != typeId)
			continue;

		callback(virtualPath, *metaData);
	}
}

AcquirePackageLockResult PackageManager::AcquireReadLock(const Path& physicalPackagePath, const AcquirePackageReadLockOptions& options, TUnique<PackageReadLock>& outLock)
{
	if(!physicalPackagePath.IsAbsolute())
	{
		B3D_LOG(Warning, LogResources, "Fail to acquire package read lock. Provided path \"{0}\" is not absolute.", physicalPackagePath);
		return AcquirePackageLockResult::NotAcquiredPackageNotFound;
	}

	{
		Lock lock(mMutex);

		while(true)
		{
			// Retrieve runtime package information, or create new package information
			const auto found = mPackagesByPath.find(physicalPackagePath);
			if(found == mPackagesByPath.end())
			{
				if(!options.LoadIfMissing) // Not currently loaded, and don't want to load the package
					return AcquirePackageLockResult::NotAcquiredPackageNotFound;

				// Create new runtime package information for package we're about to load.
				// Write lock flag will be set by default, which prevents any other read operation from loading the same package.
				mPackagesByPath[physicalPackagePath] = B3DMakeUnique<RuntimePackageInformation>();
				break;
			}

			const TShared<RuntimePackageInformation> runtimePackageInformation = found->second;
			if(!runtimePackageInformation->AcquiredWriteLock)
			{
				// No write lock held, we can acquire a read lock
				outLock = B3DMakeUnique<PackageReadLock>(*runtimePackageInformation, mMutex, options.LockReason);
				return AcquirePackageLockResult::Acquired;
			}
			else if(!options.BlockUntilAcquired)
			{
				// Write lock held, but we don't want to wait on it
				return AcquirePackageLockResult::NotAcquiredWriteLockHeld;
			}

			// Write lock held, wait until it is released, then re-do the checks above
			runtimePackageInformation->LoadSignal.Wait(lock, [&runtimePackageInformation]() {
				return !runtimePackageInformation->AcquiredWriteLock;
			});
		}
	}

	// Loading a brand new package. We only reach this point if we created a new RuntimePackageInformation above.
	TShared<Package> package;
	if(FileSystem::Exists(physicalPackagePath))
		package = Package::Load(physicalPackagePath);

	Lock lock(mMutex);
	{
		const auto found = mPackagesByPath.find(physicalPackagePath);
		if(!B3D_ENSURE(found != mPackagesByPath.end()))
			return AcquirePackageLockResult::NotAcquiredPackageNotFound;

		const TShared<RuntimePackageInformation>& runtimePackageInformation = found->second;
		B3D_ENSURE(runtimePackageInformation->AcquiredWriteLock);

		if(package)
		{
			mPackagesById[package->GetPackageId()] = runtimePackageInformation;

			const TShared<PackageMetaData>& packageMetaData = package->GetPackageMetaData();

			runtimePackageInformation->LoadedPackage = package;
			runtimePackageInformation->PhysicalPath = physicalPackagePath;
			runtimePackageInformation->AcquiredWriteLock = false;

			if(packageMetaData != nullptr && packageMetaData->IncludePackageNameInVirtualPath)
				runtimePackageInformation->VirtualPathPrefix = Path::Combine(options.VirtualPathPrefix, package->GetPackageName());
			else
				runtimePackageInformation->VirtualPathPrefix = options.VirtualPathPrefix;

			LoadPackageResourceInformation(*package, physicalPackagePath, runtimePackageInformation->VirtualPathPrefix);

			runtimePackageInformation->LoadSignal.NotifyAll();

			outLock = B3DMakeUnique<PackageReadLock>(*runtimePackageInformation, mMutex, options.LockReason);
			return AcquirePackageLockResult::Acquired;
		}
		else // Nothing was loaded, clear the runtime information entry we added
		{
			const TShared<RuntimePackageInformation> runtimePackageInformationCopy = std::move(found->second);
			mPackagesByPath.erase(found);

			runtimePackageInformationCopy->AcquiredWriteLock = false;
			runtimePackageInformationCopy->LoadSignal.NotifyAll();
			return AcquirePackageLockResult::NotAcquiredPackageNotFound;
		}
	}
}

AcquirePackageLockResult PackageManager::AcquireReadLock(const UUID& resourceId, const AcquirePackageReadLockOptions& options, TUnique<PackageReadLock>& outLock)
{
	Lock lock(mMutex);

	while(true)
	{
		const auto foundResource = mResourceInformationById.find(resourceId);
		const auto foundPackage = foundResource != mResourceInformationById.end() ? mPackagesById.find(foundResource->second.PackageId) : mPackagesById.end();
		if(foundPackage == mPackagesById.end())
			return AcquirePackageLockResult::NotAcquiredPackageNotFound;

		const TShared<RuntimePackageInformation> runtimePackageInformation = foundPackage->second;
		if(!runtimePackageInformation->AcquiredWriteLock)
		{
			outLock = B3DMakeUnique<PackageReadLock>(*runtimePackageInformation, mMutex, options.LockReason);
			return AcquirePackageLockResult::Acquired;
		}

		if(!options.BlockUntilAcquired)
			return AcquirePackageLockResult::NotAcquiredWriteLockHeld;

		// Then look the resource up again, as it may have been moved to another package or removed meanwhile
		runtimePackageInformation->LoadSignal.Wait(lock, [&runtimePackageInformation]() { return !runtimePackageInformation->AcquiredWriteLock; });
	}
}

AcquirePackageLockResult PackageManager::AcquireWriteLock(const Path& physicalPackagePath, const AcquirePackageWriteLockOptions& options, TUnique<PackageWriteLock>& outLock)
{
	if(!physicalPackagePath.IsAbsolute())
	{
		B3D_LOG(Warning, LogResources, "Fail to acquire package write lock. Provided path \"{0}\" is not absolute.", physicalPackagePath);
		return AcquirePackageLockResult::NotAcquiredPackageNotFound;
	}

	TShared<RuntimePackageInformation> runtimePackageInformation;
	{
		Lock lock(mMutex);

		while(true)
		{
			const auto found = mPackagesByPath.find(physicalPackagePath);
			if(found == mPackagesByPath.end())
			{
				if(!options.AllowCreateNew) // Package information not found, and caller doesn't want to create one
					return AcquirePackageLockResult::NotAcquiredPackageNotFound;

				// Create new runtime package information, and acquire the lock
				runtimePackageInformation = B3DMakeShared<RuntimePackageInformation>();
				runtimePackageInformation->PhysicalPath = physicalPackagePath;
				runtimePackageInformation->VirtualPathPrefix = options.VirtualPathPrefix;

				mPackagesByPath[physicalPackagePath] = runtimePackageInformation;

				outLock = B3DMakeUnique<PackageWriteLock>(runtimePackageInformation.get(), mMutex, options.LockReason);
				return AcquirePackageLockResult::Acquired;
			}

			runtimePackageInformation = found->second;

			// No other writer holds the lock or waits for it
			if(!runtimePackageInformation->AcquiredWriteLock && !runtimePackageInformation->WaitingForWriteLock)
				break;

			if(!options.BlockUntilAcquired)
				return AcquirePackageLockResult::NotAcquiredWriteLockHeld;

			// Wait for the other writer to release the lock, then repeat the checks above, as the package may have been removed meanwhile
			runtimePackageInformation->LoadSignal.Wait(lock, [&runtimePackageInformation]() {
				return !runtimePackageInformation->AcquiredWriteLock && !runtimePackageInformation->WaitingForWriteLock;
			});
		}

		// Wait for all active read locks to be released
		if(runtimePackageInformation->AcquiredReadLockCount > 0)
		{
			if(!options.BlockUntilAcquired)
				return AcquirePackageLockResult::NotAcquiredReadLockHeld;

			// Other writers wait for this one while it waits for the readers
			runtimePackageInformation->WaitingForWriteLock = true;
			runtimePackageInformation->LoadSignal.Wait(lock, [&runtimePackageInformation]() {
				return runtimePackageInformation->AcquiredReadLockCount == 0;
			});
			runtimePackageInformation->WaitingForWriteLock = false;
		}

		runtimePackageInformation->AcquiredWriteLock = true;
	}

	// Associate path with package
	if(runtimePackageInformation->LoadedPackage != nullptr)
		runtimePackageInformation->LoadedPackage->AssociateFileWithPackage(physicalPackagePath);

	outLock = B3DMakeUnique<PackageWriteLock>(runtimePackageInformation.get(), mMutex, options.LockReason);
	return AcquirePackageLockResult::Acquired;
}

AcquirePackageLockResult PackageManager::AcquireWriteLocks(const Vector<Path>& physicalPackagePaths, const AcquirePackageWriteLockOptions& options, Vector<TUnique<PackageWriteLock>>& outLocks)
{
	const u32 packageCount = (u32)physicalPackagePaths.size();
	for(u32 packageIndex = 0; packageIndex < packageCount; ++packageIndex)
	{
		const Path& physicalPackagePath = physicalPackagePaths[packageIndex];
		if(!physicalPackagePath.IsAbsolute())
		{
			B3D_LOG(Warning, LogResources, "Fail to acquire package write locks. Provided path \"{0}\" is not absolute.", physicalPackagePath);
			return AcquirePackageLockResult::NotAcquiredPackageNotFound;
		}

		const auto firstPathEnd = physicalPackagePaths.begin() + packageIndex;
		if(!B3D_ENSURE_LOG(std::find(physicalPackagePaths.begin(), firstPathEnd, physicalPackagePath) == firstPathEnd,
			"Fail to acquire package write locks. Path \"{0}\" is provided more than once.", physicalPackagePath))
			return AcquirePackageLockResult::NotAcquiredPackageNotFound;
	}

	Vector<TShared<RuntimePackageInformation>> runtimePackageInformations(packageCount);
	{
		Lock lock(mMutex);

		const auto fnIsFree = [](const RuntimePackageInformation& runtimePackageInformation)
		{
			return !runtimePackageInformation.AcquiredWriteLock && !runtimePackageInformation.WaitingForWriteLock && runtimePackageInformation.AcquiredReadLockCount == 0;
		};

		while(true)
		{
			TShared<RuntimePackageInformation> busyPackageInformation;
			for(const Path& physicalPackagePath : physicalPackagePaths)
			{
				const auto found = mPackagesByPath.find(physicalPackagePath);
				if(found == mPackagesByPath.end())
				{
					if(!options.AllowCreateNew)
						return AcquirePackageLockResult::NotAcquiredPackageNotFound;

					continue;
				}

				const RuntimePackageInformation& runtimePackageInformation = *found->second;
				if(fnIsFree(runtimePackageInformation))
					continue;

				if(!options.BlockUntilAcquired)
				{
					if(runtimePackageInformation.AcquiredWriteLock || runtimePackageInformation.WaitingForWriteLock)
						return AcquirePackageLockResult::NotAcquiredWriteLockHeld;

					return AcquirePackageLockResult::NotAcquiredReadLockHeld;
				}

				busyPackageInformation = found->second;
				break;
			}

			if(busyPackageInformation == nullptr)
				break;

			// Then check them all again, as any may have been locked or removed meanwhile
			busyPackageInformation->LoadSignal.Wait(lock, [&busyPackageInformation, &fnIsFree]() { return fnIsFree(*busyPackageInformation); });
		}

		for(u32 packageIndex = 0; packageIndex < packageCount; ++packageIndex)
		{
			const Path& physicalPackagePath = physicalPackagePaths[packageIndex];

			TShared<RuntimePackageInformation>& runtimePackageInformation = mPackagesByPath[physicalPackagePath];
			if(runtimePackageInformation == nullptr)
			{
				// Created with the write lock acquired
				runtimePackageInformation = B3DMakeShared<RuntimePackageInformation>();
				runtimePackageInformation->PhysicalPath = physicalPackagePath;
				runtimePackageInformation->VirtualPathPrefix = options.VirtualPathPrefix;
			}
			else
				runtimePackageInformation->AcquiredWriteLock = true;

			runtimePackageInformations[packageIndex] = runtimePackageInformation;
		}
	}

	outLocks.clear();
	for(u32 packageIndex = 0; packageIndex < packageCount; ++packageIndex)
	{
		const TShared<RuntimePackageInformation>& runtimePackageInformation = runtimePackageInformations[packageIndex];
		if(runtimePackageInformation->LoadedPackage != nullptr)
			runtimePackageInformation->LoadedPackage->AssociateFileWithPackage(physicalPackagePaths[packageIndex]);

		outLocks.push_back(B3DMakeUnique<PackageWriteLock>(runtimePackageInformation.get(), mMutex, options.LockReason));
	}

	return AcquirePackageLockResult::Acquired;
}

Vector<SubresourceReadLock> PackageManager::AcquireSubresourceReadLocks(const PackageReadLock& parentPackageReadLock, const UUID& parentId, const char* lockReason)
{
	// The caller's lock keeps its data version from changing
	const TShared<const PackageResourceMetaData> parentMetaData = parentPackageReadLock.GetPackage()->GetResourceMetaData(parentId);
	if(!B3D_ENSURE(parentMetaData != nullptr))
		return {};

	Lock lock(mMutex);

	while(true)
	{
		const auto foundSubresourceIds = mSubresourceIdsByParentId.find(parentId);
		if(foundSubresourceIds == mSubresourceIdsByParentId.end())
			return {};

		TShared<RuntimePackageInformation> busyPackageInformation;
		{
			// Must end before the wait below, during which other tasks on this thread may use the frame allocator
			FrameAllocatorScope frameScope;

			// Nothing is locked until no package is locked for writing, so this holds none of the locks while it waits
			FrameVector<std::pair<TShared<const PackageResourceMetaData>, RuntimePackageInformation*>> subresources;
			for(const UUID& subresourceId : foundSubresourceIds->second)
			{
				const auto foundSubresource = mResourceInformationById.find(subresourceId);
				const auto foundPackage = foundSubresource != mResourceInformationById.end() ? mPackagesById.find(foundSubresource->second.PackageId) : mPackagesById.end();
				if(foundPackage == mPackagesById.end())
				{
					B3D_LOG(Error, LogResources, "Cannot lock the package of subresource {0} of resource '{1}' ({2}). The package isn't registered.", subresourceId, parentMetaData->Path, parentId);
					continue;
				}

				const TShared<RuntimePackageInformation>& runtimePackageInformation = foundPackage->second;
				if(runtimePackageInformation->AcquiredWriteLock)
				{
					busyPackageInformation = runtimePackageInformation;
					break;
				}

				const TShared<const PackageResourceMetaData> metaData = runtimePackageInformation->LoadedPackage->GetResourceMetaData(subresourceId);
				if(B3D_ENSURE(metaData != nullptr) && metaData->ParentDataVersion == parentMetaData->DataVersion)
					subresources.push_back(std::make_pair(metaData, runtimePackageInformation.get()));
			}

			if(busyPackageInformation == nullptr)
			{
				Vector<SubresourceReadLock> subresourceReadLocks;
				for(const auto& [metaData, runtimePackageInformation] : subresources)
					subresourceReadLocks.push_back(SubresourceReadLock(metaData, B3DMakeUnique<PackageReadLock>(*runtimePackageInformation, mMutex, lockReason)));

				return subresourceReadLocks;
			}
		}

		// Then look them all up again, as any may have been saved, moved or removed meanwhile
		busyPackageInformation->LoadSignal.Wait(lock, [&busyPackageInformation]() { return !busyPackageInformation->AcquiredWriteLock; });
	}
}

void PackageManager::LoadPackageResourceInformation(Package& package, const Path& physicalPackagePath, const Path& virtualPathPrefix)
{
	package.SetIsTrackedByPackageManager(true);

	const Vector<UUID>& resourceIds = package.CreateResourceIdList();
	for(const auto& resourceId : resourceIds)
	{
		const TShared<const PackageResourceMetaData>& resourceMetaData = package.GetResourceMetaData(resourceId);
		if(!B3D_ENSURE(resourceMetaData))
			continue;

		mResourceInformationById.insert_or_assign(resourceId, RegisteredResourceInformation(package.GetPackageId(), resourceMetaData, package.GetResourceSizeInDataStream(resourceId)));

		if(!resourceMetaData->ParentId.Empty())
			mSubresourceIdsByParentId[resourceMetaData->ParentId].insert(resourceId);

		if(!virtualPathPrefix.IsEmpty())
		{
			ResourcePackagePath resourcePackagePath;
			resourcePackagePath.PhysicalPackagePath = physicalPackagePath;
			resourcePackagePath.ResourcePathWithinPackage = resourceMetaData->Path;

			const Path& virtualResourcePath = Path::Combine(virtualPathPrefix, resourceMetaData->Path);

#if B3D_BUILD_TYPE_DEVELOPMENT
			if(auto foundVirtualPath = mVirtualPathToResourcePackagePath.find(virtualResourcePath); foundVirtualPath != mVirtualPathToResourcePackagePath.end())
			{
				const Path existingPhysicalPath = Path::Combine(foundVirtualPath->second.PhysicalPackagePath, foundVirtualPath->second.ResourcePathWithinPackage);
				const Path newPhysicalPath = Path::Combine(physicalPackagePath, resourceMetaData->Path);

				if(existingPhysicalPath != newPhysicalPath)
				{
					B3D_LOG(Warning, LogResources, "Same virtual path '{0}' used for multiple resources: '{1}' and '{2}'. This will result in undefined behaviour when looking up the resources via virtual path.", virtualResourcePath, existingPhysicalPath, newPhysicalPath);
				}
			}
#endif

			mVirtualPathToResourcePackagePath[virtualResourcePath] = std::move(resourcePackagePath);
		}
	}
}

void PackageManager::ClearPackageResourceInformation(Package& package, const Path& virtualPathPrefix)
{
	package.SetIsTrackedByPackageManager(false);

	const Vector<UUID>& resourceIds = package.CreateResourceIdList();
	for(const auto& resourceId : resourceIds)
	{
		mResourceInformationById.erase(resourceId);

		const TShared<const PackageResourceMetaData>& resourceMetaData = package.GetResourceMetaData(resourceId);
		if(!B3D_ENSURE(resourceMetaData))
			continue;

		if(!resourceMetaData->ParentId.Empty())
		{
			if(const auto found = mSubresourceIdsByParentId.find(resourceMetaData->ParentId); found != mSubresourceIdsByParentId.end())
			{
				found->second.erase(resourceId);

				if(found->second.empty())
					mSubresourceIdsByParentId.erase(found);
			}
		}

		if(!virtualPathPrefix.IsEmpty())
		{
			const Path& virtualResourcePath = Path::Combine(virtualPathPrefix, resourceMetaData->Path);
			mVirtualPathToResourcePackagePath.erase(virtualResourcePath);
		}
	}
}

namespace b3d
{
B3D_EXPORT PackageManager& GetPackageManager()
{
	return PackageManager::Instance();
}
} // namespace b3d
