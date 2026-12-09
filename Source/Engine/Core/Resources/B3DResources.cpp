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
 * Attempts to acquire a write lock on the package containing the resource with the provided ID. Returns true if the lock was acquired, in which case also
 * outputs the lock and the physical path of the package containing the resource . Also see PackageManager::AcquireWriteLock().
 */
static bool TryAcquirePackageLockForResourceLoad(const UUID& resourceId, const char* lockReason, TUnique<PackageReadLock>& outReadLock, Path& outPackagePath)
{
	PackageManager& packageManager = GetPackageManager();

	const TOptional<Path> maybePackagePath = packageManager.TryGetPackagePathForResource(resourceId);
	if(!maybePackagePath.has_value())
		return false;

	outPackagePath = *maybePackagePath;

	AcquirePackageReadLockOptions readLockOptions(true, true, lockReason);
	const AcquirePackageLockResult lockResult = packageManager.AcquireReadLock(outPackagePath, readLockOptions, outReadLock);
	if(!B3D_ENSURE(lockResult == AcquirePackageLockResult::Acquired && outReadLock != nullptr))
		return false;

	return true;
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
	Path packagePath;
	if(!TryAcquirePackageLockForResourceLoad(resourceId, "Load resource", packageReadLock, packagePath))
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
	Path packagePath;
	return TryAcquirePackageLockForResourceLoad(resourceId, "Check resource exists", packageReadLock, packagePath);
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

	// Disable async load if not supported. StreamingData follow the resource, so a resource that loads synchronously completes before
	// this returns.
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
			resourceLoad->StreamingMetaData = metaData->StreamingMetaData;
			resourceLoad->DataVersion = metaData->DataVersion;
			resourceLoad->ReportLoaded = flags.IsSet(LoadStartFlag::ReportLoaded);
			resourceLoad->InternalReferenceCount = flags.IsSet(LoadStartFlag::KeepInternalReference) ? 1 : 0;
			resourceLoad->RemainingWaitCount = 1; // Until deserialized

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

	// Its own count, released once deserialized, keeps this from finishing before every StreamingData resource load is started
	if(metaData->StreamingMetaData != nullptr)
	{
		LoadStartFlags streamingDataStartFlags(LoadStartFlag::ReportLoaded);
		if(asyncLoad)
			streamingDataStartFlags.Set(LoadStartFlag::Asynchronous);

		Vector<HResource> streamingDataHandles;
		streamingDataHandles.reserve(metaData->StreamingMetaData->StreamingDataIds.size());

		for(const UUID& streamingDataId : metaData->StreamingMetaData->StreamingDataIds)
		{
			B3D_ASSERT(streamingDataId != resourceId);
			streamingDataHandles.push_back(GetOrCreateResourceHandle(streamingDataId));

			TUnique<PackageReadLock> streamingDataPackageReadLock;
			Path streamingDataPackagePath;
			if(!TryAcquirePackageLockForResourceLoad(streamingDataId, "Load resource", streamingDataPackageReadLock, streamingDataPackagePath))
			{
				B3D_LOG(Warning, LogResources, "Cannot load resource. Resource with ID '{0}' doesn't exist.", streamingDataId);
				continue;
			}

			StartResourceLoad(std::move(streamingDataPackageReadLock), streamingDataId, streamingDataStartFlags, resourceLoad);
		}

		Lock lock(mLoadedResourceMutex);
		resourceLoad->StreamingDataResourceHandles = std::move(streamingDataHandles);
	}

	auto fnDeserialize = [this, resourceLoad, package, resourceId]()
	{
		TShared<Resource> deserializedResource = package->DeserializeResource(resourceId);

		{
			Lock lock(mLoadedResourceMutex);
			resourceLoad->DeserializedResource = std::move(deserializedResource);

			if(B3D_ENSURE(resourceLoad->RemainingWaitCount > 0))
				resourceLoad->RemainingWaitCount--;
		}

		TryFinalizeResourceLoad(resourceLoad);
	};

	if(asyncLoad)
	{
		const String resourceFileName = metaData->Path.GetFilename();
		GetApplication().GetTaskScheduler().Post(SchedulerTask(fnDeserialize, "Load resource", SchedulerTaskFlag::None, resourceFileName));
	}
	else
	{
		fnDeserialize();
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
		FrameAllocatorScope frameScope;
		FrameUnorderedSet<UUID> visitedIds;
		visitedIds.insert(dependenciesLoad->ResourceId);

		FrameVector<UUID> idsToVisit(metaData->Dependencies.begin(), metaData->Dependencies.end());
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
			Path dependencyPackagePath;
			if(!TryAcquirePackageLockForResourceLoad(dependencyId, "Load resource", dependencyPackageReadLock, dependencyPackagePath))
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

	// StreamingData raise no events, so ResourceListenerManager doesn't keep handles to them
	if(!handle.IsLoaded(false) || handle.GetShared()->IsDerivedFrom(StreamingData::GetRttiStatic()))
		return HResource();

	return handle;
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

void Resources::TryFinalizeResourceLoad(const TShared<InProgressLoadInformation>& resourceLoad)
{
	B3D_ASSERT(resourceLoad->Type == InProgressLoadType::Resource);
	const UUID& resourceId = resourceLoad->ResourceId;

	HResource resourceHandle;
	TShared<Resource> deserializedResource;
	TShared<const StreamingMetaData> streamingMetaData;
	Vector<HResource> streamingDataHandles;
	TUnique<PackageReadLock> packageReadLock;
	{
		Lock lock(mLoadedResourceMutex);

		const bool isReadyToFinalizeLoad = resourceLoad->RemainingWaitCount == 0 && !resourceLoad->Finished;
		if(!isReadyToFinalizeLoad)
			return;

		// Mark the load as finished so we don't finalize twice
		resourceLoad->Finished = true;

		resourceHandle = std::move(resourceLoad->ResourceHandle);
		deserializedResource = std::move(resourceLoad->DeserializedResource);
		streamingMetaData = resourceLoad->StreamingMetaData;
		streamingDataHandles = std::move(resourceLoad->StreamingDataResourceHandles);
		packageReadLock = std::move(resourceLoad->PackageReadLock);
	}

	const bool isMainThread = GetApplication().GetMainThreadId() == B3D_CURRENT_THREAD_ID;

	// Assign StreamingData outside mLoadedResourceMutex before exposing the resource
	if(deserializedResource != nullptr && streamingMetaData != nullptr)
	{
		IStreamable* const streamable = deserializedResource->AsInterface<IStreamable>();
		if(streamable == nullptr)
			B3D_LOG(Error, LogResources, "Cannot give resource '{0}' ({1}) its streaming data. It has streaming meta-data, but doesn't implement IStreamable.", deserializedResource->GetName(), deserializedResource->GetId());
		else
		{
			for(const HResource& streamingDataHandle : streamingDataHandles)
			{
				const UUID& streamingDataId = streamingDataHandle.GetId();

				TShared<StreamingData> streamingData;
				if(streamingDataHandle.IsLoaded(false))
				{
					const TShared<Resource> loadedResource = streamingDataHandle.GetShared();
					streamingData = B3DRTTICast<StreamingData>(loadedResource);
					if(loadedResource != nullptr && streamingData == nullptr)
						B3D_LOG(Warning, LogResources, "Cannot load streaming data {0}. The resource with that ID isn't StreamingData.", streamingDataId);
				}

				if(streamingData == nullptr)
				{
					B3D_LOG(Error, LogResources, "Resource '{0}' ({1}) is missing part of its data. Its streaming data {2} couldn't be loaded.", deserializedResource->GetName(), deserializedResource->GetId(), streamingDataId);
					continue;
				}

				streamable->AssignStreamingData(*streamingMetaData, *streamingData);
			}
		}
	}

	// Release StreamingData handles before publishing the parent resource so they are unloaded as soon as loading completes
	streamingDataHandles.clear();

	HResource loadedEventHandle;
	TInlineArray<TShared<InProgressLoadInformation>, 4> dependantLoads;
	{
		Lock lock(mLoadedResourceMutex);

		resourceHandle.AssociateResourceWithHandle(deserializedResource, resourceId);
		if(deserializedResource != nullptr)
			deserializedResource->SetHandle(resourceHandle.GetWeak());

		if(const auto found = mInProgressResourceLoads.find(resourceId); B3D_ENSURE(found != mInProgressResourceLoads.end() && found->second == resourceLoad))
			mInProgressResourceLoads.erase(found);

		if(deserializedResource != nullptr)
		{
			B3D_ENSURE(mLoadedResourceInformation.find(resourceId) == mLoadedResourceInformation.end());

			TUnique<LoadedResourceInformation> newLoadedResourceInformation = B3DMakeUnique<LoadedResourceInformation>();
			newLoadedResourceInformation->ResourceHandle = resourceHandle.GetWeak();
			newLoadedResourceInformation->LoadReported = false;
			newLoadedResourceInformation->DataVersion = resourceLoad->DataVersion;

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
			// The deserialization failed. Notifying the handle lets BlockUntilLoaded() return, after which IsLoaded() returns false.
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

	// Release the package read lock only after the resource is published in mLoadedResourceInformation so package file change notifications reach it
	packageReadLock = nullptr;

	if(loadedEventHandle != nullptr)
	{
		OnResourceLoaded(loadedEventHandle);

		if(isMainThread)
			ResourceListenerManager::Instance().NotifyListeners(resourceId);
	}

	// Release our strong handles before notifying dependants so StreamingData handles drop to zero when the parent releases them
	loadedEventHandle = nullptr;
	resourceHandle = nullptr;
	deserializedResource = nullptr;

	resourceLoad->LoadingEvent.Signal();

	// Finish the loads waiting for this one whose count reached 0: the resource load of the parent of StreamingData, or dependencies loads
	for(const auto& dependantLoad : dependantLoads)
	{
		if(dependantLoad->Type == InProgressLoadType::Dependencies)
			TryFinalizeDependenciesLoad(dependantLoad);
		else
			TryFinalizeResourceLoad(dependantLoad);
	}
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
	FrameAllocatorScope frameScope;
	FrameVector<HResource> resourcesToUnload;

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
	FrameAllocatorScope frameScope;
	FrameVector<HResource> resourcesToUnload;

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
	{
		FrameAllocatorScope frameScope;
		while(true)
		{
			FrameVector<TShared<InProgressLoadInformation>> inProgressLoadsToWaitOn;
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
					inProgressLoadsToWaitOn.push_back(found->second);

				if(const auto found = mInProgressDependencyLoads.find(resourceId); found != mInProgressDependencyLoads.end())
					inProgressLoadsToWaitOn.push_back(found->second);

				if(inProgressLoadsToWaitOn.empty())
				{
					// A handle whose load failed holds no resource and has nothing registered, while its ID may be registered by a newer
					// handle, so only the handle is reset
					if(handleData.Object == nullptr)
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
	}

	// Notify external systems before we actually destroy it (skip StreamingData, which are transient internal subresources)
	const bool isStreamingData = handleData.Object != nullptr && handleData.Object->IsDerivedFrom(StreamingData::GetRttiStatic());
	if(!isStreamingData)
		OnResourceDestroyed(resourceId);

	// Must be acquired before locking the loaded resources, as a thread holding a write lock on the package might be waiting on them
	PackageManager& packageManager = GetPackageManager();
	TUnique<PackageReadLock> packageReadLock;
	if(const auto& packagePath = packageManager.TryGetPackagePathForResource(resourceId); packagePath.has_value())
		packageManager.AcquireReadLock(*packagePath, AcquirePackageReadLockOptions(false, true, "Destroy resource"), packageReadLock);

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

	if(handleData.Object != nullptr)
		handleData.Object->Destroy();

	handleData.Object = nullptr;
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

	if(!resource.IsLoaded(false))
	{
		B3D_LOG(Warning, LogResources, "Cannot save resource at path {0}/{1}.b3d. Provided resource is null or not loaded.", folder, name);
		return false;
	}

	const String& packageFilename = name + Package::kPackageExtension;
	const Path packagePath = Path::Combine(folder, packageFilename);

	const TShared<Package> package = Package::Create(name);
	package->AddResource(name, resource);

	if(IStreamable* const streamable = resource->AsInterface<IStreamable>())
	{
		// Keep the IDs of the StreamingData listed by the package the resource is in. Its read lock must be released before saving.
		TShared<const StreamingMetaData> previousMetaData;
		{
			TUnique<PackageReadLock> previousPackageReadLock;
			Path previousPackagePath;
			if(TryAcquirePackageLockForResourceLoad(resource.GetId(), "Save resource", previousPackageReadLock, previousPackagePath) && previousPackageReadLock->GetPackage() != nullptr)
			{
				if(const TShared<const PackageResourceMetaData> previousResourceMetaData = previousPackageReadLock->GetPackage()->GetResourceMetaData(resource.GetId()))
					previousMetaData = previousResourceMetaData->StreamingMetaData;
			}
		}

		const CreatedStreamingData createdStreamingData = streamable->CreateStreamingData(previousMetaData);
		StreamingData::AddToPackages(*package, resource.GetId(), createdStreamingData, *package, Path(name + ".StreamingData"));
	}

	PackageManagerSavePackageOptions packageSaveOptions;
	packageSaveOptions.Compress = saveOptions.Compress;
	packageSaveOptions.Overwrite = saveOptions.Overwrite;
	packageSaveOptions.VirtualPathPrefix = saveOptions.VirtualPathPrefix;

	PackageManager& packageManager = GetPackageManager();
	const TUnique<PackageWriteLock> packageWriteLock = packageManager.SavePackage(package, packagePath, packageSaveOptions);
	if(packageWriteLock == nullptr)
		return false;

	// The resource's object holds the data just saved
	if(const TShared<const PackageResourceMetaData> savedMetaData = packageWriteLock->GetPackage()->GetResourceMetaData(resource.GetId()))
	{
		Lock lock(mLoadedResourceMutex);

		if(const auto found = mLoadedResourceInformation.find(resource.GetId()); found != mLoadedResourceInformation.end())
			found->second->DataVersion = savedMetaData->DataVersion;
	}

	return true;
}

void Resources::UpdateHandle(HResource& handle, const TShared<Resource>& resource)
{
	const UUID& uuid = handle.GetId();
	handle.AssociateResourceWithHandle(resource, uuid);
	handle.NotifyLoadComplete();

	OnResourceModified(handle);

	// Notify listeners immediately if on main thread
	if(GetApplication().GetMainThreadId() == B3D_CURRENT_THREAD_ID)
		ResourceListenerManager::Instance().NotifyListeners(uuid);
}

void Resources::DestroyHandleData(ResourceHandleData& handleData)
{
	Lock lock(mResourceHandleMutex);

	if(const auto found = mHandles.find(handleData.Id); found != mHandles.end() && found->second == &handleData)
		mHandles.erase(found);
}

void Resources::UpdateResourcesFromPackage(const TUnique<PackageWriteLock>& packageWriteLock)
{
	if(!B3D_ENSURE(packageWriteLock != nullptr))
		return;

	const TShared<Package>& package = packageWriteLock->GetPackage();
	if(package == nullptr)
		return;

	const Vector<UUID> packageResourceIds = package->CreateResourceIdList();
	for(const auto& resourceId : packageResourceIds)
	{
		// Folders hold no object
		const TShared<const PackageResourceMetaData> resourceMetaData = package->GetResourceMetaData(resourceId);
		if(resourceMetaData == nullptr || resourceMetaData->Flags.IsSet(PackageResourceFlag::Folder))
			continue;

		const TShared<Resource> resource = package->GetResource(resourceId);

		HResource resourceHandle;
		UUID loadedDataVersion;
		{
			Lock lock(mLoadedResourceMutex);

			if(const auto found = mLoadedResourceInformation.find(resourceId); found != mLoadedResourceInformation.end())
			{
				resourceHandle = found->second->ResourceHandle.Lock();
				loadedDataVersion = found->second->DataVersion;

				if(resource != nullptr)
					found->second->DataVersion = resourceMetaData->DataVersion;
			}
		}

		if(resource != nullptr)
		{
			if(resourceHandle != nullptr && resourceHandle.GetShared() != resource)
				UpdateHandle(resourceHandle, resource);

			package->UnloadResource(resourceId);
		}
		else if(resourceHandle != nullptr)
		{
			// An entry that holds no object must have kept its data, which the loaded resource's object already holds
			B3D_ENSURE_LOG(loadedDataVersion == resourceMetaData->DataVersion, "Resource '{0}' in package '{1}' has new data, but the package doesn't "
				"hold its object. The loaded resource keeps its old data.", resourceId, packageWriteLock->RuntimePackageInformation->PhysicalPath);
		}
	}
}

TShared<Resource> Resources::FindLoadedResource(const UUID& resourceId) const
{
	Lock lock(mLoadedResourceMutex);

	// Includes resources whose handles a dependencies load hasn't notified yet. They are loaded, and may be reading from their package.
	if(const auto found = mLoadedResourceInformation.find(resourceId); found != mLoadedResourceInformation.end())
	{
		if(const ResourceHandleData* handleData = found->second->ResourceHandle.GetHandleData(); handleData != nullptr)
			return handleData->Object;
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

float Resources::GetLoadProgress(const HResource& resource)
{
	UnorderedMap<UUID, LoadProgress> loadProgressMap;
	GetLoadProgressRecursive(resource, loadProgressMap);

	u64 totalSize = 0;
	u64 loadedSize = 0;
	for(const auto& entry : loadProgressMap)
	{
		totalSize += entry.second.TotalSize;
		loadedSize += (u64)((double)entry.second.TotalSize * entry.second.Progress);
	}

	return totalSize != 0 ? (float)((double)loadedSize / (double)totalSize) : 0.0f;
}

void Resources::GetLoadProgressRecursive(const HResource& resource, UnorderedMap<UUID, LoadProgress>& loadProgressMap)
{
	const UUID& resourceId = resource.GetId();
	if(resourceId.Empty() || loadProgressMap.find(resourceId) != loadProgressMap.end())
		return;

	auto fnGetLoadProgress = [](const UUID& resourceId) -> LoadProgress
	{
		PackageManager& packageManager = GetPackageManager();

		TOptional<Path> maybePackagePath = packageManager.TryGetPackagePathForResource(resourceId);
		if(!maybePackagePath.has_value())
			return LoadProgress();

		const Path& packagePath = *maybePackagePath;

		AcquirePackageReadLockOptions readLockOptions(false, true, "GetLoadProgress");
		TUnique<PackageReadLock> packageReadLock;
		const AcquirePackageLockResult lockResult = packageManager.AcquireReadLock(packagePath, readLockOptions, packageReadLock);
		if(lockResult != AcquirePackageLockResult::Acquired || packageReadLock == nullptr)
			return LoadProgress();

		const TShared<Package>& package = packageReadLock->GetPackage();
		if(!B3D_ENSURE(package != nullptr))
			return LoadProgress();

		const float progress = package->GetResourceLoadProgress(resourceId);
		const u64 size = package->GetResourceSizeInDataStream(resourceId);

		return LoadProgress(size, progress);
	};

	LoadProgress selfLoadProgress = fnGetLoadProgress(resourceId);

	UnorderedMap<UUID, HResource> uniqueDependencies;

	{
		Lock lock(mLoadedResourceMutex);

		if(const auto found = mInProgressResourceLoads.find(resourceId); found != mInProgressResourceLoads.end())
		{
			for(const auto& streamingData : found->second->StreamingDataResourceHandles)
				uniqueDependencies[streamingData.GetId()] = streamingData;
		}
		else
		{
			// Either loaded or not being loaded at all
			if(const auto foundLoaded = mLoadedResourceInformation.find(resourceId); foundLoaded != mLoadedResourceInformation.end())
				selfLoadProgress.Progress = 1.0f;
			else
				selfLoadProgress.Progress = 0.0f;
		}

		if(const auto found = mInProgressDependencyLoads.find(resourceId); found != mInProgressDependencyLoads.end())
		{
			for(const auto& dependency : found->second->DependencyResourceHandles)
				uniqueDependencies[dependency.GetId()] = dependency;
		}
	}

	loadProgressMap[resourceId] = selfLoadProgress;

	for(const auto& dependency : uniqueDependencies)
		GetLoadProgressRecursive(dependency.second, loadProgressMap);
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
