//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Resources/B3DResources.h"

#include "B3DApplication.h"
#include "B3DPackage.h"
#include "Resources/B3DResource.h"
#include "Resources/B3DIStreamable.h"
#include "Resources/B3DStreamingData.h"
#include "Serialization/B3DFileSerializer.h"
#include "FileSystem/B3DFileSystem.h"
#include "Utility/B3DUUID.h"
#include "Debug/B3DDebug.h"
#include "Utility/B3DUtility.h"
#include "Managers/B3DResourceListenerManager.h"
#include "Serialization/B3DBinarySerializer.h"
#include "Reflection/B3DRTTIType.h"
#include "Threading/B3DScheduler.h"

using namespace b3d;

const ResourceLoadOptions ResourceLoadOptions::kDefault;

/**
 * Attempts to acquire a read lock on the package containing the resource at the provided virtual/physical path. Returns true if the lock
 * was acquired, in which case also outputs the lock and the ID of the locked resource. Also see PackageManager::AcquireReadLock().
 */
static bool TryAcquirePackageLockForResourceLoad(const Path& resourcePath, const char* lockReason, TUnique<PackageReadLock>& outReadLock, UUID& outResourceId)
{
	PackageManager& packageManager = GetPackageManager();

	TOptional<ResourcePackagePath> maybeResourcePackagePath = packageManager.TryResolvePhysicalResourcePath(resourcePath);
	if(!maybeResourcePackagePath.has_value()) // Maybe it's a virtual path
		maybeResourcePackagePath = packageManager.TryResolveVirtualResourcePath(resourcePath);

	if(!maybeResourcePackagePath.has_value())
		return false;

	const ResourcePackagePath& resourcePackagePath = *maybeResourcePackagePath;

	AcquirePackageReadLockOptions readLockOptions(true, true, lockReason);
	const AcquirePackageLockResult lockResult = packageManager.AcquireReadLock(resourcePackagePath.PhysicalPackagePath, readLockOptions, outReadLock);
	if(!B3D_ENSURE(lockResult == AcquirePackageLockResult::Acquired && outReadLock != nullptr))
		return false;

	const TShared<Package>& package = outReadLock->GetPackage();
	if(!B3D_ENSURE(package != nullptr))
		return false;

	const TShared<const PackageResourceMetaData>& resourceMetaData = package->GetResourceMetaData(resourcePackagePath.ResourcePathWithinPackage);
	if(resourceMetaData == nullptr)
		return false;

	outResourceId = resourceMetaData->Id;
	return true;
}

/**
 * Attempts to acquire a read lock on the package containing the resource with the provided ID. Returns true if the lock was acquired, in which case also
 * outputs the lock. Also see PackageManager::AcquireReadLock().
 */
static bool TryAcquirePackageLockForResourceLoad(const UUID& resourceId, const char* lockReason, TUnique<PackageReadLock>& outReadLock)
{
	const AcquirePackageReadLockOptions readLockOptions(false, true, lockReason);
	return GetPackageManager().AcquireReadLock(resourceId, readLockOptions, outReadLock) == AcquirePackageLockResult::Acquired;
}

Resources::Resources()
{
	PackageManager& packageManager = GetPackageManager();

	mPackageFileWillChangeConnection = packageManager.OnPackageFileWillChange.Connect([this](const Package& package, const Path& filePath) { NotifyPackageFileWillChange(package, filePath); });
	mPackageFileDidChangeConnection = packageManager.OnPackageFileDidChange.Connect([this](const PackageFileChange& change) { NotifyPackageFileDidChange(change); });
}

Resources::~Resources()
{
	mPackageFileWillChangeConnection.Disconnect();
	mPackageFileDidChangeConnection.Disconnect();

	UnloadAll();
}

HResource Resources::Load(const Path& resourcePath, const ResourceLoadOptions& loadOptions)
{
	TUnique<PackageReadLock> packageReadLock;
	UUID resourceId;
	if(!TryAcquirePackageLockForResourceLoad(resourcePath, "Load resource", packageReadLock, resourceId))
	{
		B3D_LOG(Warning, LogResources, "Cannot load resource. File at path '{0}' doesn't exist.", resourcePath);
		return nullptr;
	}

	return LoadFromPackage(std::move(packageReadLock), resourceId, loadOptions);
}

HResource Resources::Load(const UUID& resourceId, const ResourceLoadOptions& loadOptions)
{
	Function<TOptional<HResource>(bool)> fnTryGetLoadedResource = [this, &resourceId, &loadOptions](bool allowUnloadedDependencies) -> TOptional<HResource>
	{
		Lock lock(mLoadedResourceMutex);
		if(mInProgressDestroys.find(resourceId) != mInProgressDestroys.end())
			return {};

		if(auto found = mLoadedResourceInformation.find(resourceId); found != mLoadedResourceInformation.end())
		{
			LoadedResourceInformation* const loadedResourceInformation = found->second.get();
			B3D_ASSERT(loadedResourceInformation != nullptr);

			if(!allowUnloadedDependencies && loadOptions.LoadDependencies && !loadedResourceInformation->DependenciesLoaded)
				return {};

			// Deserialized as part of a dependencies load still in progress, which reports it loaded once all of its entries are done
			if(!loadedResourceInformation->LoadReported)
				return {};

			HResource handle = loadedResourceInformation->ResourceHandle.Lock();
			if(handle == nullptr)
				return {};

			if(loadOptions.KeepInternalReference)
			{
				loadedResourceInformation->InternalReferenceCount++;
				loadedResourceInformation->ResourceHandle.IncrementStrongReferenceCount();
			}

			return handle;
		}

		return {};
	};

	// Try the quick path first by checking loaded resources. This will check for any runtime resources (i.e. resources without a package), or previously loaded
	// package resources. But only if we don't need to load dependencies, in which case we fall back to the package load path to ensure dependencies are handled.
	{
		auto result = fnTryGetLoadedResource(false);
		if(result.has_value())
			return *result;
	}

	TUnique<PackageReadLock> packageReadLock;
	if(!TryAcquirePackageLockForResourceLoad(resourceId, "Load resource", packageReadLock))
	{
		// Package cannot be found, look up the loaded resources again as this could be a runtime created resource. This time ignore dependency loads.
		auto result = fnTryGetLoadedResource(true);
		if(result.has_value())
			return *result;

		B3D_LOG(Warning, LogResources, "Cannot load resource. Resource with ID '{0}' doesn't exist.", resourceId);
		return nullptr;
	}

	return LoadFromPackage(std::move(packageReadLock), resourceId, loadOptions);
}

bool Resources::Exists(const Path& resourcePath) const
{
	TUnique<PackageReadLock> packageReadLock;
	UUID resourceId;
	return TryAcquirePackageLockForResourceLoad(resourcePath, "Check resource exists", packageReadLock, resourceId);
}

bool Resources::Exists(const UUID& resourceId) const
{
	// Check loaded resources first. This includes any runtime created resources (without a package), and is also a quick
	// way to avoid package lookups for already loaded resources.
	{
		Lock lock(mLoadedResourceMutex);
		if(auto found = mLoadedResourceInformation.find(resourceId); found != mLoadedResourceInformation.end())
			return found->second->ResourceHandle.GetReferenceCount() > 0;
	}

	TUnique<PackageReadLock> packageReadLock;
	return TryAcquirePackageLockForResourceLoad(resourceId, "Check resource exists", packageReadLock);
}

HResource Resources::LoadFromPackage(TUnique<PackageReadLock> packageReadLock, const UUID& resourceId, const ResourceLoadOptions& loadOptions)
{
	if(packageReadLock->GetPackage()->GetResourceMetaData(resourceId) == nullptr)
	{
		B3D_LOG(Warning, LogResources, "Cannot load resource. Resource with ID: {0} cannot be found in the package.", resourceId);
		return HResource();
	}

	HResource resourceHandle = GetOrCreateResourceHandle(resourceId);

	LoadStartFlags startFlags;
	if(loadOptions.AsynchronousLoad)
		startFlags.Set(LoadStartFlag::Asynchronous);

	if(loadOptions.KeepInternalReference)
		startFlags.Set(LoadStartFlag::KeepInternalReference);

	TShared<InProgressLoadInformation> loadToWaitFor;
	if(loadOptions.LoadDependencies)
		loadToWaitFor = StartDependenciesLoad(std::move(packageReadLock), resourceId, startFlags);
	else
	{
		startFlags.Set(LoadStartFlag::ReportLoaded);
		loadToWaitFor = StartResourceLoad(std::move(packageReadLock), resourceId, startFlags, nullptr);
	}

	if(!loadOptions.AsynchronousLoad)
	{
		if(loadToWaitFor != nullptr)
			loadToWaitFor->LoadingEvent.Wait();

		if(GetApplication().GetMainThreadId() == B3D_CURRENT_THREAD_ID)
			ResourceListenerManager::Instance().NotifyListeners(resourceId);
	}

	return resourceHandle;
}

TShared<Resources::InProgressLoadInformation> Resources::StartResourceLoad(TUnique<PackageReadLock> packageReadLock, const UUID& resourceId,
	LoadStartFlags flags, const TShared<InProgressLoadInformation>& waitingLoad)
{
	const TShared<Package> package = packageReadLock->GetPackage();
	const TShared<const PackageResourceMetaData> metaData = package->GetResourceMetaData(resourceId);
	if(metaData == nullptr)
	{
		B3D_LOG(Warning, LogResources, "Cannot load resource. Resource with ID: {0} cannot be found in the package.", resourceId);
		return nullptr;
	}

	// Disable async load if not supported
	bool asyncLoad = flags.IsSet(LoadStartFlag::Asynchronous);
	RTTIType* const rttiType = IReflectable::GetRTTITypeFromTypeId(metaData->TypeId);
	if(asyncLoad && rttiType != nullptr)
	{
		if(const Resource* defaultObject = B3DRTTICast<Resource>(rttiType->GetDefaultObject()))
			asyncLoad = defaultObject->AllowAsyncLoading();
	}

	HResource resourceHandle = GetOrCreateResourceHandle(resourceId);

	TShared<InProgressLoadInformation> resourceLoad;
	HResource loadedEventHandle;
	{
		Lock lock(mLoadedResourceMutex);
		WaitForDestroy(lock, resourceId);

		if(const auto found = mLoadedResourceInformation.find(resourceId); found != mLoadedResourceInformation.end())
		{
			LoadedResourceInformation& loadedResourceInformation = *found->second;
			if(flags.IsSet(LoadStartFlag::KeepInternalReference))
			{
				loadedResourceInformation.InternalReferenceCount++;
				loadedResourceInformation.ResourceHandle.IncrementStrongReferenceCount();
			}

			if(flags.IsSet(LoadStartFlag::ReportLoaded))
				loadedEventHandle = NotifyLoadCompleteAndGetEventHandle(loadedResourceInformation);
		}
		else if(const auto foundInProgress = mInProgressResourceLoads.find(resourceId); foundInProgress != mInProgressResourceLoads.end())
		{
			// Join the resource load in progress, which finishes no earlier than this lock is released
			const TShared<InProgressLoadInformation>& inProgressResourceLoad = foundInProgress->second;
			if(flags.IsSet(LoadStartFlag::ReportLoaded))
				inProgressResourceLoad->ReportLoaded = true;

			if(flags.IsSet(LoadStartFlag::KeepInternalReference))
				inProgressResourceLoad->InternalReferenceCount++;

			if(waitingLoad != nullptr)
			{
				mDependantResourceLoads[resourceId].Add(waitingLoad);
				waitingLoad->RemainingWaitCount++;
			}

			return inProgressResourceLoad;
		}
		else
		{
			resourceLoad = B3DMakeShared<InProgressLoadInformation>(InProgressLoadType::Resource, resourceId, resourceHandle);
			resourceLoad->PackageReadLock = std::move(packageReadLock);
			resourceLoad->SizeInDataStream = CalculateLoadSizeInDataStream(resourceId);
			resourceLoad->ReportLoaded = flags.IsSet(LoadStartFlag::ReportLoaded);
			resourceLoad->InternalReferenceCount = flags.IsSet(LoadStartFlag::KeepInternalReference) ? 1 : 0;

			mInProgressResourceLoads[resourceId] = resourceLoad;

			if(waitingLoad != nullptr)
			{
				mDependantResourceLoads[resourceId].Add(waitingLoad);
				waitingLoad->RemainingWaitCount++;
			}
		}
	}

	if(resourceLoad == nullptr)
	{
		// Raised outside mLoadedResourceMutex, and before the handle may release the last reference
		if(loadedEventHandle != nullptr)
			OnResourceLoaded(loadedEventHandle);

		return nullptr;
	}

	const StreamingDataLoadFlags streamingDataLoadFlags = asyncLoad ? StreamingDataLoadFlag::None : StreamingDataLoadFlag::Blocking;
	auto fnLoad = [this, resourceLoad, package, metaData, streamingDataLoadFlags]()
	{
		TShared<Resource> resource = package->DeserializeResource(resourceLoad->ResourceId);
		if(resource != nullptr && !TryLoadStreamingData(*resourceLoad, *resource, *metaData, streamingDataLoadFlags))
			resource = nullptr;

		FinalizeResourceLoad(resourceLoad, std::move(resource));
	};

	if(asyncLoad)
	{
		const String resourceFileName = metaData->Path.GetFilename();
		GetApplication().GetTaskScheduler().Post(SchedulerTask(fnLoad, "Load resource", SchedulerTaskFlag::None, resourceFileName));
	}
	else
	{
		fnLoad();
	}

	return resourceLoad;
}

TShared<Resources::InProgressLoadInformation> Resources::StartDependenciesLoad(TUnique<PackageReadLock> packageReadLock, const UUID& resourceId, LoadStartFlags flags)
{
	B3D_ASSERT(!flags.IsSet(LoadStartFlag::ReportLoaded));

	const TShared<const PackageResourceMetaData> metaData = packageReadLock->GetPackage()->GetResourceMetaData(resourceId);
	if(metaData == nullptr)
	{
		B3D_LOG(Warning, LogResources, "Cannot load resource. Resource with ID: {0} cannot be found in the package.", resourceId);
		return nullptr;
	}

	HResource resourceHandle = GetOrCreateResourceHandle(resourceId);

	TShared<InProgressLoadInformation> dependenciesLoad;
	{
		Lock lock(mLoadedResourceMutex);
		WaitForDestroy(lock, resourceId);

		if(const auto found = mLoadedResourceInformation.find(resourceId); found != mLoadedResourceInformation.end() && found->second->DependenciesLoaded)
		{
			LoadedResourceInformation& loadedResourceInformation = *found->second;
			if(flags.IsSet(LoadStartFlag::KeepInternalReference))
			{
				loadedResourceInformation.InternalReferenceCount++;
				loadedResourceInformation.ResourceHandle.IncrementStrongReferenceCount();
			}

			return nullptr;
		}
		else if(const auto foundInProgress = mInProgressDependencyLoads.find(resourceId); foundInProgress != mInProgressDependencyLoads.end())
		{
			// Join the dependencies load in progress, which finishes no earlier than this lock is released
			if(flags.IsSet(LoadStartFlag::KeepInternalReference))
				foundInProgress->second->InternalReferenceCount++;

			return foundInProgress->second;
		}
		else
		{
			dependenciesLoad = B3DMakeShared<InProgressLoadInformation>(InProgressLoadType::Dependencies, resourceId, resourceHandle);
			dependenciesLoad->RemainingWaitCount = 1; // Until the walk has started every resource load
			dependenciesLoad->InternalReferenceCount = flags.IsSet(LoadStartFlag::KeepInternalReference) ? 1 : 0;

			mInProgressDependencyLoads[resourceId] = dependenciesLoad;
		}
	}

	// The resource's own resource load uses the package lock this already holds. Its internal reference is added by the dependencies load,
	// and the resources it depends on get none: the resources that reference them keep them loaded.
	LoadStartFlags resourceLoadStartFlags;
	if(flags.IsSet(LoadStartFlag::Asynchronous))
		resourceLoadStartFlags.Set(LoadStartFlag::Asynchronous);

	StartResourceLoad(std::move(packageReadLock), resourceId, resourceLoadStartFlags, dependenciesLoad);

	// Finding the rest means reading the package entry of every resource the resource depends on, at every level, so an asynchronous
	// load does it on a worker
	auto fnLoadDependencies = [this, dependenciesLoad, metaData, resourceLoadStartFlags]()
	{
		// Not allocated from the frame allocator, as the walk waits for package locks, during which other tasks on this thread may use it
		UnorderedSet<UUID> visitedIds;
		visitedIds.insert(dependenciesLoad->ResourceId);

		Vector<UUID> idsToVisit(metaData->Dependencies.begin(), metaData->Dependencies.end());
		while(!idsToVisit.empty())
		{
			const UUID dependencyId = idsToVisit.back();
			idsToVisit.pop_back();

			if(dependencyId.Empty() || !visitedIds.insert(dependencyId).second)
				continue;

			HResource dependencyHandle = GetOrCreateResourceHandle(dependencyId);
			{
				// Listed as soon as it is reached, so GetLoadProgress() counts it while the walk goes on. The walk's count keeps the
				// dependencies load from finishing, and taking the list, before the walk ends.
				Lock lock(mLoadedResourceMutex);
				dependenciesLoad->DependencyResourceHandles.push_back(std::move(dependencyHandle));
			}

			TUnique<PackageReadLock> dependencyPackageReadLock;
			if(!TryAcquirePackageLockForResourceLoad(dependencyId, "Load resource", dependencyPackageReadLock))
			{
				// Resources created at runtime have no package
				if(!IsLoaded(dependencyId, false))
					B3D_LOG(Warning, LogResources, "Cannot load resource. Resource with ID '{0}' doesn't exist.", dependencyId);

				continue;
			}

			if(const TShared<const PackageResourceMetaData> dependencyMetaData = dependencyPackageReadLock->GetPackage()->GetResourceMetaData(dependencyId))
			{
				for(const UUID& id : dependencyMetaData->Dependencies)
				{
					if(visitedIds.find(id) == visitedIds.end())
						idsToVisit.push_back(id);
				}
			}

			StartResourceLoad(std::move(dependencyPackageReadLock), dependencyId, resourceLoadStartFlags, dependenciesLoad);
		}

		{
			Lock lock(mLoadedResourceMutex);
			if(B3D_ENSURE(dependenciesLoad->RemainingWaitCount > 0))
				dependenciesLoad->RemainingWaitCount--;
		}

		TryFinalizeDependenciesLoad(dependenciesLoad);
	};

	if(flags.IsSet(LoadStartFlag::Asynchronous))
	{
		const String resourceFileName = metaData->Path.GetFilename();
		GetApplication().GetTaskScheduler().Post(SchedulerTask(fnLoadDependencies, "Load resource dependencies", SchedulerTaskFlag::None, resourceFileName));
	}
	else
	{
		fnLoadDependencies();
	}

	return dependenciesLoad;
}

HResource Resources::NotifyLoadCompleteAndGetEventHandle(LoadedResourceInformation& loadedResourceInformation)
{
	if(loadedResourceInformation.LoadReported)
		return HResource();

	loadedResourceInformation.LoadReported = true;

	HResource handle = loadedResourceInformation.ResourceHandle.Lock();
	if(handle == nullptr)
		return HResource();

	handle.NotifyLoadComplete();

	return handle.IsLoaded(false) ? handle : HResource();
}

void Resources::WaitForDestroy(Lock& lock, const UUID& resourceId)
{
	mDestroyCompletedCondition.Wait(lock, [this, &resourceId]()
	{
		if(mInProgressDestroys.find(resourceId) != mInProgressDestroys.end())
			return false;

		// A handle's last strong reference may have just dropped before its Destroy() enters mLoadedResourceMutex, in which case
		// the UUID won't be in mInProgressDestroys yet, but it will be soon and we must count it as a destroy operation.
		// (Needed due to the fact that resource handles just use atomics, and don't lock mLoadedResourceMutex when decrementing their strong reference count.)
		if(const auto found = mLoadedResourceInformation.find(resourceId); found != mLoadedResourceInformation.end())
		{
			if(found->second->ResourceHandle.mData != nullptr && found->second->ResourceHandle.mData->StrongReferenceCount.load(std::memory_order_acquire) == 0)
				return false;
		}

		return true;
	});
}

bool Resources::TryLoadStreamingData(InProgressLoadInformation& resourceLoad, Resource& resource, const PackageResourceMetaData& metaData,
	StreamingDataLoadFlags flags)
{
	const UUID& resourceId = resourceLoad.ResourceId;

	IStreamable* const streamable = resource.AsInterface<IStreamable>();
	if(streamable == nullptr)
	{
		if(metaData.Flags.IsSet(PackageResourceFlag::HasStreamingData))
			B3D_LOG(Error, LogResources, "Resource '{0}' ({1}) loads without its bulk data. Its package entry says it has streaming data, but it doesn't implement IStreamable.", metaData.Path, resourceId);

		return true;
	}

	Vector<StreamingDataSource> sources;
	if(metaData.Flags.IsSet(PackageResourceFlag::HasStreamingData))
	{
		flags |= StreamingDataLoadFlag::StreamIn;

		resourceLoad.SubresourceReadLocks = GetPackageManager().AcquireSubresourceReadLocks(*resourceLoad.PackageReadLock, resourceId, "Load resource");

		// Starts after the locks are acquired, as frame memory must not be held while waiting for them
		FrameAllocatorScope frameScope;

		Vector<StreamingDataPackageEntry> entries;
		FrameUnorderedMap<UUID, const Package*> packagesByStreamingDataId;
		FrameUnorderedSet<String> missingPartNames; // Starts with every part, and ends with those that are only in unsupported formats

		for(const SubresourceReadLock& subresourceReadLock : resourceLoad.SubresourceReadLocks)
		{
			const PackageResourceMetaData& subresourceMetaData = *subresourceReadLock.MetaData;
			const TShared<const StreamingMetaData> streamingMetaData = B3DRTTICast<StreamingMetaData>(subresourceMetaData.ResourceMetaData);
			if(streamingMetaData == nullptr)
				continue;

			entries.push_back(StreamingDataPackageEntry(subresourceMetaData.Id, subresourceMetaData.GetResourceName(), streamingMetaData, subresourceMetaData.ParentDataVersion));
			packagesByStreamingDataId[subresourceMetaData.Id] = subresourceReadLock.PackageReadLock->GetPackage().get();
			missingPartNames.insert(entries.back().Name);
		}

		for(StreamingDataPackageEntry& entry : SelectStreamingDataToLoad(std::move(entries)))
		{
			missingPartNames.erase(entry.Name);

			const Package& subresourcePackage = *packagesByStreamingDataId[entry.Id];
			const TOptional<StreamingDataLocation> location = subresourcePackage.TryGetStreamingDataLocation(entry.Id);
			if(!location.has_value())
			{
				B3D_LOG(Error, LogResources, "Resource '{0}' ({1}) is missing part of its data. Package '{2}' doesn't store where the bytes of its streaming data {3} are.",
					metaData.Path, resourceId, subresourcePackage.GetPackageName(), entry.Id);
				continue;
			}

			sources.push_back(StreamingDataSource(std::move(entry), *location));
		}

		if(!missingPartNames.empty())
		{
			B3D_LOG(Error, LogResources, "Resource '{0}' ({1}) is missing part of its data. {2} of its parts, such as '{3}', are only stored in formats that aren't supported.",
				metaData.Path, resourceId, missingPartNames.size(), *missingPartNames.begin());
		}
		else if(sources.empty())
		{
			u32 otherDataVersionCount = 0;
			for(const StreamingDataPackageEntry& entry : StreamingData::CreatePackageEntryList(resourceId))
			{
				if(entry.ParentDataVersion != metaData.DataVersion)
					otherDataVersionCount++;
			}

			B3D_LOG(Error, LogResources, "No readable streaming data matches the data version of resource '{0}' ({1}) in package '{2}'. Registered packages contain {3} entries of other versions.", metaData.Path, resourceId, resourceLoad.PackageReadLock->GetPackage()->GetPackageName(), otherDataVersionCount);
		}
	}

	const TAsyncOp<Result> loadOperation = streamable->LoadStreamingData(sources, flags);
	loadOperation.BlockUntilComplete(false);

	const Result loadResult = loadOperation.GetReturnValue();
	if(!loadResult.IsSuccessful())
	{
		B3D_LOG(Error, LogResources, "Cannot load resource '{0}' ({1}). Its bulk data failed to load: {2}", metaData.Path, resourceId, loadResult.GetFullErrorMessage());
		return false;
	}

	return true;
}

void Resources::FinalizeResourceLoad(const TShared<InProgressLoadInformation>& resourceLoad, TShared<Resource> resource)
{
	B3D_ASSERT(resourceLoad->Type == InProgressLoadType::Resource);
	const UUID& resourceId = resourceLoad->ResourceId;

	const bool isMainThread = GetApplication().GetMainThreadId() == B3D_CURRENT_THREAD_ID;

	HResource resourceHandle = std::move(resourceLoad->ResourceHandle);
	HResource loadedEventHandle;
	TInlineArray<TShared<InProgressLoadInformation>, 4> dependantLoads;
	{
		Lock lock(mLoadedResourceMutex);

		resourceHandle.AssociateResourceWithHandle(resource, resourceId);
		if(resource != nullptr)
			resource->SetHandle(resourceHandle.GetWeak());

		if(const auto found = mInProgressResourceLoads.find(resourceId); B3D_ENSURE(found != mInProgressResourceLoads.end() && found->second == resourceLoad))
			mInProgressResourceLoads.erase(found);

		if(resource != nullptr)
		{
			B3D_ENSURE(mLoadedResourceInformation.find(resourceId) == mLoadedResourceInformation.end());

			TUnique<LoadedResourceInformation> newLoadedResourceInformation = B3DMakeUnique<LoadedResourceInformation>();
			newLoadedResourceInformation->ResourceHandle = resourceHandle.GetWeak();
			newLoadedResourceInformation->LoadReported = false;
			newLoadedResourceInformation->SizeInDataStream = resourceLoad->SizeInDataStream;

			LoadedResourceInformation* const loadedResourceInformation = newLoadedResourceInformation.get();
			mLoadedResourceInformation[resourceId] = std::move(newLoadedResourceInformation);

			loadedResourceInformation->InternalReferenceCount += resourceLoad->InternalReferenceCount;
			for(u32 i = 0; i < resourceLoad->InternalReferenceCount; ++i)
				loadedResourceInformation->ResourceHandle.IncrementStrongReferenceCount();

			// If part of dependencies load this will be false, because we only report after all entries in the dependenceis load are done
			if(resourceLoad->ReportLoaded)
				loadedEventHandle = NotifyLoadCompleteAndGetEventHandle(*loadedResourceInformation);
		}
		else
		{
			// The load failed. Notifying the handle lets BlockUntilLoaded() return, after which IsLoaded() returns false.
			resourceHandle.NotifyLoadComplete();
		}

		// Tell the loads waiting for this one
		if(const auto found = mDependantResourceLoads.find(resourceId); found != mDependantResourceLoads.end())
		{
			dependantLoads = std::move(found->second);
			mDependantResourceLoads.erase(found);
		}

		for(const auto& dependantLoad : dependantLoads)
		{
			if(B3D_ENSURE(dependantLoad->RemainingWaitCount > 0))
				dependantLoad->RemainingWaitCount--;
		}
	}

	// Release the package read locks only after the resource is published in mLoadedResourceInformation so package file change notifications reach it
	resourceLoad->SubresourceReadLocks.clear();
	resourceLoad->PackageReadLock = nullptr;

	if(loadedEventHandle != nullptr)
	{
		OnResourceLoaded(loadedEventHandle);

		if(isMainThread)
			ResourceListenerManager::Instance().NotifyListeners(resourceId);
	}

	// Release our references before the threads waiting for the load continue
	loadedEventHandle = nullptr;
	resourceHandle = nullptr;
	resource = nullptr;

	resourceLoad->LoadingEvent.Signal();

	// Finish the dependencies loads waiting for this one whose count reached 0
	for(const auto& dependantLoad : dependantLoads)
		TryFinalizeDependenciesLoad(dependantLoad);
}

void Resources::TryFinalizeDependenciesLoad(const TShared<InProgressLoadInformation>& dependenciesLoad)
{
	B3D_ASSERT(dependenciesLoad->Type == InProgressLoadType::Dependencies);
	const UUID& resourceId = dependenciesLoad->ResourceId;

	HResource resourceHandle;
	Vector<HResource> dependencyHandles;
	Vector<HResource> loadedEventHandles;
	{
		Lock lock(mLoadedResourceMutex);

		const bool isReadyToFinalizeLoad = dependenciesLoad->RemainingWaitCount == 0 && !dependenciesLoad->Finished;
		if(!isReadyToFinalizeLoad)
			return;

		// Mark the load as finished so we don't finalize twice
		dependenciesLoad->Finished = true;

		resourceHandle = std::move(dependenciesLoad->ResourceHandle);
		dependencyHandles = std::move(dependenciesLoad->DependencyResourceHandles);

		if(const auto found = mInProgressDependencyLoads.find(resourceId); B3D_ENSURE(found != mInProgressDependencyLoads.end() && found->second == dependenciesLoad))
			mInProgressDependencyLoads.erase(found);

		// Notify loaded dependencies
		for(const HResource& dependencyHandle : dependencyHandles)
		{
			if(const auto found = mLoadedResourceInformation.find(dependencyHandle.GetId()); found != mLoadedResourceInformation.end())
			{
				if(HResource loadedEventHandle = NotifyLoadCompleteAndGetEventHandle(*found->second); loadedEventHandle != nullptr)
					loadedEventHandles.push_back(std::move(loadedEventHandle));
			}
		}

		// The resource itself last, so once its handle reports it loaded, so do the handles of everything it depends on. A resource whose
		// resource load failed isn't registered, and its handle was notified when that load finished.
		if(const auto found = mLoadedResourceInformation.find(resourceId); found != mLoadedResourceInformation.end())
		{
			LoadedResourceInformation& loadedResourceInformation = *found->second;
			loadedResourceInformation.DependenciesLoaded = true;

			loadedResourceInformation.InternalReferenceCount += dependenciesLoad->InternalReferenceCount;
			for(u32 i = 0; i < dependenciesLoad->InternalReferenceCount; ++i)
				loadedResourceInformation.ResourceHandle.IncrementStrongReferenceCount();

			if(HResource loadedEventHandle = NotifyLoadCompleteAndGetEventHandle(loadedResourceInformation); loadedEventHandle != nullptr)
				loadedEventHandles.push_back(std::move(loadedEventHandle));
		}
	}

	const bool isMainThread = GetApplication().GetMainThreadId() == B3D_CURRENT_THREAD_ID;
	for(const HResource& loadedEventHandle : loadedEventHandles)
	{
		OnResourceLoaded(loadedEventHandle);

		if(isMainThread)
			ResourceListenerManager::Instance().NotifyListeners(loadedEventHandle.GetId());
	}

	loadedEventHandles.clear();
	dependencyHandles.clear();
	resourceHandle = nullptr;

	dependenciesLoad->LoadingEvent.Signal();
}

void Resources::ReleaseInternalReference(ResourceHandle& resource)
{
	const UUID& resourceId = resource.GetId();

	HResource resourceToDestroy;
	{
		Lock lock(mLoadedResourceMutex);
		if(auto found = mLoadedResourceInformation.find(resourceId); found != mLoadedResourceInformation.end())
		{
			LoadedResourceInformation& loadedResourceInformation = *found->second;
			resourceToDestroy = loadedResourceInformation.ResourceHandle.Lock(); // Make sure resource goes out of scope outside of the mutex

			B3D_ASSERT(loadedResourceInformation.InternalReferenceCount > 0);
			loadedResourceInformation.InternalReferenceCount--;

			resource.DecrementStrongReferenceCount();
		}
	}

	resourceToDestroy = nullptr;
}

void Resources::UnloadAllUnused()
{
	if(!EnsureMainThread())
		return;

	// Not allocated from the frame allocator, as Destroy() can wait, during which other tasks on this thread may use it
	Vector<HResource> resourcesToUnload;

	{
		Lock lock(mLoadedResourceMutex);
		for(auto it = mLoadedResourceInformation.begin(); it != mLoadedResourceInformation.end(); ++it)
		{
			const LoadedResourceInformation& loadedResourceInformation = *it->second;

			const std::uint32_t referenceCount = loadedResourceInformation.ResourceHandle.mData->StrongReferenceCount.load(std::memory_order_acquire);
			if(referenceCount == 0) // Already being destroyed on another thread
				continue;

			if(referenceCount == loadedResourceInformation.InternalReferenceCount) // Only internal references exist, free it
				resourcesToUnload.push_back(loadedResourceInformation.ResourceHandle.Lock());
		}
	}

	// Note: When unloading multiple resources it's possible that unloading one will also unload
	// another resource in "resourcesToUnload". This is fine because "unload" deals with invalid
	// handles gracefully.
	for(auto& resource : resourcesToUnload)
	{
		ResourceHandleData* handleData = resource.GetHandleData();
		if(handleData == nullptr)
			continue;

		Destroy(*handleData);
	}
}

void Resources::UnloadAll()
{
	if(!EnsureMainThread())
		return;

	// Not allocated from the frame allocator, as Destroy() can wait, during which other tasks on this thread may use it
	Vector<HResource> resourcesToUnload;

	// Unload and invalidate all resources
	{
		Lock lock(mLoadedResourceMutex);
		for(auto it = mLoadedResourceInformation.begin(); it != mLoadedResourceInformation.end(); ++it)
		{
			const LoadedResourceInformation& loadedResourceInformation = *it->second;
			resourcesToUnload.push_back(loadedResourceInformation.ResourceHandle.Lock());
		}
	}

	for(auto& resource : resourcesToUnload)
	{
		ResourceHandleData* handleData = resource.GetHandleData();
		if(handleData == nullptr)
			continue;

		Destroy(*handleData);
	}
}

void Resources::Destroy(ResourceHandleData& handleData)
{
	const UUID resourceId = handleData.Id;

	// Wait for any in-progress loads or another in-progress destroy for this resource before tearing it down
	while(true)
	{
		TInlineArray<TShared<InProgressLoadInformation>, 2> inProgressLoadsToWaitOn;
		{
			Lock lock(mLoadedResourceMutex);

			// Wait for any other in-progress destroy
			mDestroyCompletedCondition.Wait(lock, [this, &resourceId]()
			{
				return mInProgressDestroys.find(resourceId) == mInProgressDestroys.end();
			});

			// If the other destroy completed and removed the resource, we're done
			if(!handleData.IsCreated)
				return;

			// Wait for any in-progress loads to complete before destroying the resource. A dependencies load still has to report the
			// resource loaded, until which the check above would skip the destroy.
			if(const auto found = mInProgressResourceLoads.find(resourceId); found != mInProgressResourceLoads.end())
				inProgressLoadsToWaitOn.Add(found->second);

			if(const auto found = mInProgressDependencyLoads.find(resourceId); found != mInProgressDependencyLoads.end())
				inProgressLoadsToWaitOn.Add(found->second);

			if(inProgressLoadsToWaitOn.Empty())
			{
				// A handle whose load failed holds no resource and has nothing registered, while its ID may be registered by a newer
				// handle, so only the handle is reset
				if(handleData.GetResource() == nullptr)
				{
					handleData.IsCreated = false;
					return;
				}

				// Mark the resource as being destroyed so no new loads can start while it's being destroyed
				mInProgressDestroys.insert(resourceId);
				break;
			}
		}

		for(const TShared<InProgressLoadInformation>& entry : inProgressLoadsToWaitOn)
			entry->LoadingEvent.Wait();
	}

	// Notify external systems before we actually destroy it
	TShared<Resource> resource = handleData.GetResource();
	OnResourceDestroyed(resourceId);

	// Must be acquired before locking the loaded resources, as a thread holding a write lock on the package might be waiting on them
	TUnique<PackageReadLock> packageReadLock;
	GetPackageManager().AcquireReadLock(resourceId, AcquirePackageReadLockOptions(false, true, "Destroy resource"), packageReadLock);

	{
		Lock lock(mLoadedResourceMutex);

		TUnique<LoadedResourceInformation> loadedResourceInformation;
		if(auto found = mLoadedResourceInformation.find(resourceId); found != mLoadedResourceInformation.end())
		{
			loadedResourceInformation = std::move(found->second);
			mLoadedResourceInformation.erase(found);
		}

		if(loadedResourceInformation != nullptr)
		{
			while(loadedResourceInformation->InternalReferenceCount > 0)
			{
				loadedResourceInformation->InternalReferenceCount--;
				loadedResourceInformation->ResourceHandle.DecrementStrongReferenceCount();
			}
		}

		if(packageReadLock != nullptr)
		{
			const TShared<Package>& package = packageReadLock->GetPackage();
			if(B3D_ENSURE(package != nullptr))
				package->UnloadResource(resourceId);
		}
	}

	packageReadLock = nullptr;

	if(resource != nullptr)
		resource->Destroy();

	resource = nullptr;
	handleData.SetResource(nullptr);
	handleData.IsCreated = false;

	{
		Lock lock(mLoadedResourceMutex);
		mInProgressDestroys.erase(resourceId);
	}
	mDestroyCompletedCondition.NotifyAll();
}

bool Resources::SaveAsSinglePackage(const HResource& resource, const Path& folder, const String& name, const ResourceSaveOptions& saveOptions)
{
	if(folder.IsEmpty())
	{
		B3D_LOG(Warning, LogResources, "Cannot save resource. Provided folder is empty.");
		return false;
	}

	if(name.empty())
	{
		B3D_LOG(Warning, LogResources, "Cannot save resource. Provided name is empty.");
		return false;
	}

	if(!folder.IsAbsolute())
	{
		B3D_LOG(Warning, LogResources, "Cannot save resource. Provided folder is not absolute.");
		return false;
	}

	const TShared<Resource> resourceToSave = resource.IsLoaded(false) ? resource.GetShared() : nullptr;
	if(resourceToSave == nullptr)
	{
		B3D_LOG(Warning, LogResources, "Cannot save resource at path {0}/{1}.b3d. Provided resource is null or not loaded.", folder, name);
		return false;
	}

	const String& packageFilename = name + Package::kPackageExtension;
	const Path packagePath = Path::Combine(folder, packageFilename);

	const TShared<Package> package = Package::Create(name);
	package->AddResource(name, resourceToSave);

	if(IStreamable* const streamable = resourceToSave->AsInterface<IStreamable>())
	{
		// The StreamingData in registered packages keep their IDs
		const Vector<TShared<StreamingData>> streamingData = streamable->CreateStreamingData(StreamingData::CreatePackageEntryList(resource.GetId()));
		StreamingData::AddToPackages(*package, resource.GetId(), streamingData, *package, Path(name + ".StreamingData"));
	}

	PackageManagerSavePackageOptions packageSaveOptions;
	packageSaveOptions.Compress = saveOptions.Compress;
	packageSaveOptions.Overwrite = saveOptions.Overwrite;
	packageSaveOptions.VirtualPathPrefix = saveOptions.VirtualPathPrefix;

	PackageManager& packageManager = GetPackageManager();
	const TUnique<PackageWriteLock> packageWriteLock = packageManager.SavePackage(package, packagePath, packageSaveOptions);
	if(packageWriteLock == nullptr)
		return false;

	// Loads always call Deserialize(), so no need to keep the resource in memory after saving.
	packageWriteLock->GetPackage()->UnloadAllResources();
	return true;
}

void Resources::DestroyHandleData(ResourceHandleData& handleData)
{
	Lock lock(mResourceHandleMutex);

	if(const auto found = mHandles.find(handleData.Id); found != mHandles.end() && found->second == &handleData)
		mHandles.erase(found);
}

TShared<Resource> Resources::FindLoadedResource(const UUID& resourceId) const
{
	Lock lock(mLoadedResourceMutex);

	// Includes resources whose handles a dependencies load hasn't notified yet. They are loaded, and may be reading from their package.
	if(const auto found = mLoadedResourceInformation.find(resourceId); found != mLoadedResourceInformation.end())
	{
		if(const ResourceHandleData* handleData = found->second->ResourceHandle.GetHandleData(); handleData != nullptr)
			return handleData->GetResource();
	}

	return nullptr;
}

void Resources::NotifyPackageFileWillChange(const Package& package, const Path& filePath)
{
	const Vector<UUID> packageResourceIds = package.CreateResourceIdList();
	for(const auto& resourceId : packageResourceIds)
	{
		const TShared<Resource> resource = FindLoadedResource(resourceId);
		if(resource != nullptr)
			resource->OnPackageFileWillChange(filePath);
	}
}

void Resources::NotifyPackageFileDidChange(const PackageFileChange& change)
{
	const Vector<UUID> packageResourceIds = change.PreviousPackage.CreateResourceIdList();
	for(const auto& resourceId : packageResourceIds)
	{
		const TShared<Resource> resource = FindLoadedResource(resourceId);
		if(resource == nullptr)
			continue;

		TOptional<i64> dataOffsetChange;
		if(change.ResourceChanges != nullptr)
		{
			const auto found = std::find_if(change.ResourceChanges->begin(), change.ResourceChanges->end(), [&resourceId](const PackageResourceChange& entry) { return entry.Id == resourceId; });
			if(found != change.ResourceChanges->end())
				dataOffsetChange = found->DataOffsetChange;
		}
		else if(!change.FilePath.IsEmpty())
			dataOffsetChange = 0;

		resource->OnPackageFileDidChange(change.FilePath, dataOffsetChange);
	}
}

bool Resources::IsLoaded(const UUID& uuid, bool checkInProgress)
{
	{
		Lock loadedLock(mLoadedResourceMutex);

		if(auto found = mLoadedResourceInformation.find(uuid); found != mLoadedResourceInformation.end())
			return true;

		if(auto found = mInProgressResourceLoads.find(uuid); checkInProgress && found != mInProgressResourceLoads.end())
			return true;
	}

	return false;
}

void Resources::SetSupportedStreamingDataFormats(Vector<StreamingDataFormat> formats)
{
	{
		Lock lock(mLoadedResourceMutex);
		B3D_ASSERT(mInProgressResourceLoads.empty());
	}

	mSupportedStreamingDataFormats = std::move(formats);
}

Vector<StreamingDataPackageEntry> Resources::SelectStreamingDataToLoad(Vector<StreamingDataPackageEntry> entries) const
{
	FrameAllocatorScope frameScope;

	// Lower is better. The generic format comes after all others, and unsupported formats have no value.
	const auto fnTryGetPriority = [this](const StreamingDataPackageEntry& entry) -> TOptional<u64>
	{
		const StreamingDataFormat& format = entry.MetaData->Format;
		if(format.IsGeneric())
			return mSupportedStreamingDataFormats.size();

		const auto found = std::find(mSupportedStreamingDataFormats.begin(), mSupportedStreamingDataFormats.end(), format);
		if(found == mSupportedStreamingDataFormats.end())
			return {};

		return (u64)(found - mSupportedStreamingDataFormats.begin());
	};

	Vector<StreamingDataPackageEntry> output;
	FrameUnorderedMap<String, u64> outputIndicesByName;
	for(StreamingDataPackageEntry& entry : entries)
	{
		const TOptional<u64> priority = fnTryGetPriority(entry);
		if(!priority.has_value())
			continue;

		const auto [found, isFirstForPart] = outputIndicesByName.try_emplace(entry.Name, output.size());
		if(isFirstForPart)
			output.push_back(std::move(entry));
		else if(*priority < *fnTryGetPriority(output[found->second]))
			output[found->second] = std::move(entry);
	}

	return output;
}

u64 Resources::CalculateLoadSizeInDataStream(const UUID& resourceId) const
{
	const PackageManager& packageManager = GetPackageManager();
	const TShared<const PackageResourceMetaData> metaData = packageManager.GetResourceMetaData(resourceId);
	if(metaData == nullptr)
		return 0;

	u64 sizeInDataStream = packageManager.GetResourceSizeInDataStream(resourceId);
	if(metaData->Flags.IsSet(PackageResourceFlag::HasStreamingData))
	{
		Vector<StreamingDataPackageEntry> entries = StreamingData::CreatePackageEntryList(resourceId);
		entries.erase(std::remove_if(entries.begin(), entries.end(), [&metaData](const StreamingDataPackageEntry& entry) { return entry.ParentDataVersion != metaData->DataVersion; }), entries.end());

		for(const StreamingDataPackageEntry& entry : SelectStreamingDataToLoad(std::move(entries)))
			sizeInDataStream += packageManager.GetResourceSizeInDataStream(entry.Id);
	}

	return sizeInDataStream;
}

float Resources::GetLoadProgress(const HResource& resource)
{
	const UUID& resourceId = resource.GetId();

	u64 totalSize = 0;
	u64 loadedSize = 0;
	auto fnAddResource = [this, &totalSize, &loadedSize](const UUID& id)
	{
		if(const auto foundLoaded = mLoadedResourceInformation.find(id); foundLoaded != mLoadedResourceInformation.end())
		{
			totalSize += foundLoaded->second->SizeInDataStream;
			loadedSize += foundLoaded->second->SizeInDataStream;
		}
		else if(const auto foundInProgress = mInProgressResourceLoads.find(id); foundInProgress != mInProgressResourceLoads.end())
			totalSize += foundInProgress->second->SizeInDataStream;
		else // A dependency whose load is yet to start, e.g. because its package is being saved, or one that failed to load
			totalSize += CalculateLoadSizeInDataStream(id);
	};

	Lock lock(mLoadedResourceMutex);

	fnAddResource(resourceId);
	if(const auto found = mInProgressDependencyLoads.find(resourceId); found != mInProgressDependencyLoads.end())
	{
		for(const auto& dependency : found->second->DependencyResourceHandles)
			fnAddResource(dependency.GetId());
	}

	// Resources that weren't loaded from a package have no size
	if(totalSize == 0)
		return mLoadedResourceInformation.find(resourceId) != mLoadedResourceInformation.end() ? 1.0f : 0.0f;

	return (float)((double)loadedSize / (double)totalSize);
}

HResource Resources::CreateResourceHandle(const TShared<Resource>& resource)
{
	if(resource == nullptr)
		return nullptr;

	const UUID& uuid = resource->GetId().Empty() ? UUIDGenerator::GenerateRandom() : resource->GetId();
	return CreateResourceHandle(resource, uuid);
}

HResource Resources::CreateResourceHandle(const TShared<Resource>& resource, const UUID& resourceId)
{
	Lock handleLock(mResourceHandleMutex);
	Lock lock(mLoadedResourceMutex);

	// Ensure no other handle holds, or is loading, a resource with the same ID. Checked before the handle is created, since releasing it
	// would destroy the resource with that ID.
	if(resource != nullptr)
	{
		const bool isRegistered = mLoadedResourceInformation.find(resourceId) != mLoadedResourceInformation.end();
		const bool isLoading = mInProgressResourceLoads.find(resourceId) != mInProgressResourceLoads.end();
		if(!B3D_ENSURE(!isRegistered && !isLoading))
			return {};
	}

	HResource newHandle(resource, resourceId);
	if(resource != nullptr)
	{
		resource->SetHandle(newHandle.GetWeak());

		TUnique<LoadedResourceInformation> loadedResourceInformation = B3DMakeUnique<LoadedResourceInformation>();
		loadedResourceInformation->ResourceHandle = newHandle.GetWeak();

		mLoadedResourceInformation[resourceId] = std::move(loadedResourceInformation);
	}

	mHandles[resourceId] = newHandle.GetHandleData();
	return newHandle;
}

HResource Resources::GetOrCreateResourceHandle(const UUID& resourceId)
{
	Lock handleLock(mResourceHandleMutex);
	if(auto found = mHandles.find(resourceId); found != mHandles.end()) // Not loaded, but handle does exist
	{
		if(found->second->IncrementStrongReferenceCountIfNonZero())
		{
			HResource handle;
			handle.mData = found->second;
			return handle;
		}
	}

	// Create new handle (also replaces any expired handle data whose strong refcount has already reached zero)
	HResource handle(resourceId);
	mHandles[resourceId] = handle.GetHandleData();

	return handle;
}

namespace b3d
{
B3D_EXPORT Resources& GetResources()
{
	return Resources::Instance();
}
} // namespace b3d
