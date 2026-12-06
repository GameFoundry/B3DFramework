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
			return found->second->ResourceHandle.Lock();
	}

	TUnique<PackageReadLock> packageReadLock;
	Path packagePath;
	return TryAcquirePackageLockForResourceLoad(resourceId, "Check resource exists", packageReadLock, packagePath);
}

bool Resources::WouldCreateLoadDependencyCycle(const UUID& resourceId, const UUID& dependencyId) const
{
	if(resourceId == dependencyId)
		return true;

	if(mDependantResourceLoads.find(resourceId) == mDependantResourceLoads.end())
		return false;

	FrameAllocatorScope frameScope;
	FrameVector<UUID> stack;
	FrameUnorderedSet<UUID> visited;
	stack.push_back(resourceId);
	visited.insert(resourceId);

	while(!stack.empty())
	{
		const UUID currentId = stack.back();
		stack.pop_back();

		const auto found = mDependantResourceLoads.find(currentId);
		if(found == mDependantResourceLoads.end())
			continue;

		for(const TShared<InProgressLoadInformation>& dependantLoad : found->second)
		{
			const UUID& dependantId = dependantLoad->ResourceId;
			if(dependantId == dependencyId)
				return true;

			if(visited.insert(dependantId).second)
				stack.push_back(dependantId);
		}
	}

	return false;
}

HResource Resources::LoadFromPackage(TUnique<PackageReadLock> packageReadLock, const UUID& resourceId, const ResourceLoadOptions& loadOptions)
{
	const TShared<Package>& package = packageReadLock->GetPackage();
	const TShared<const PackageResourceMetaData>& metaData = package->GetResourceMetaData(resourceId);

	if(metaData == nullptr)
	{
		B3D_LOG(Warning, LogResources, "Cannot load resource. Resource with ID: {0} cannot be found in the package.", resourceId);
		return HResource();
	}

	bool asyncLoad = loadOptions.AsynchronousLoad;

	// Disable async load if not supported. StreamingData follow the resource, so a resource that loads synchronously completes before
	// this returns.
	RTTIType* const rttiType = IReflectable::GetRTTITypeFromTypeId(metaData->TypeId);
	if(asyncLoad && rttiType != nullptr)
	{
		if(const Resource* defaultObject = B3DRTTICast<Resource>(rttiType->GetDefaultObject()))
			asyncLoad = defaultObject->AllowAsyncLoading();
	}

	HResource resourceHandle = GetOrCreateResourceHandle(resourceId);

	FrameAllocatorScope frameScope;
	FrameVector<UUID> dependenciesToLoad;
	FrameVector<UUID> streamingDataToLoad;

	TShared<InProgressLoadInformation> inProgressLoadInformation;
	TShared<InProgressLoadInformation> existingLoadToWaitOn;
	bool needsSelfDeserialization = true;
	{
		Lock lock(mLoadedResourceMutex);

		// Wait for any pending or in-progress destroy of this resource to finish before loading
		mDestroyCompletedCondition.Wait(lock, [this, &resourceId]()
		{
			if(mInProgressDestroys.find(resourceId) != mInProgressDestroys.end())
				return false;

			// A handle's last strong reference may have just dropped before its Destroy() enters mLoadedResourceMutex, in which case
			// the UUID won't be in mInProgressDestroys yet.
			if(const auto found = mLoadedResourceInformation.find(resourceId); found != mLoadedResourceInformation.end())
			{
				if(found->second->ResourceHandle.mData != nullptr && found->second->ResourceHandle.mData->StrongReferenceCount.load(std::memory_order_acquire) == 0)
					return false;
			}

			return true;
		});

		// Is the resource and (optionally) its dependencies already loaded?
		bool isAlreadyLoaded = false;
		if(const auto found = mLoadedResourceInformation.find(resourceId); found != mLoadedResourceInformation.end())
		{
			LoadedResourceInformation* const loadedResourceInformation = found->second.get();
			if(!B3D_ENSURE(loadedResourceInformation != nullptr))
				return HResource();

			HResource loadedHandle = loadedResourceInformation->ResourceHandle.Lock();
			if(loadedHandle != nullptr)
			{
				if(!loadOptions.LoadDependencies || loadedResourceInformation->DependenciesLoaded)
				{
					if(loadOptions.KeepInternalReference)
					{
						loadedResourceInformation->InternalReferenceCount++;
						loadedResourceInformation->ResourceHandle.IncrementStrongReferenceCount();
					}

					return loadedHandle;
				}

				isAlreadyLoaded = true;
			}
		}

		// Check if the resource is already being loaded so we don't deserialize it (or its dependencies / StreamingData) twice
		bool hasInProgressSelfLoad = false;
		if(const auto foundInProgress = mInProgressLoadInformation.find(resourceId); foundInProgress != mInProgressLoadInformation.end())
		{
			const TInlineArray<TShared<InProgressLoadInformation>, 1>& loadsPerResource = foundInProgress->second;
			for(const TShared<InProgressLoadInformation>& entry : loadsPerResource)
			{
				if(entry->NeedsSelfDeserialization)
					hasInProgressSelfLoad = true;

				if(loadOptions.LoadDependencies)
				{
					if(entry->LoadOptions.LoadDependencies)
					{
						existingLoadToWaitOn = entry;
						break;
					}
				}
				else
				{
					// Prefer joining a self-only load if one exists so we don't wait unnecessarily on another caller's dependencies
					if(existingLoadToWaitOn == nullptr || !entry->LoadOptions.LoadDependencies)
						existingLoadToWaitOn = entry;
				}
			}
		}

		if(existingLoadToWaitOn != nullptr)
		{
			if(loadOptions.KeepInternalReference)
				existingLoadToWaitOn->InternalReferenceCount++;
		}
		else
		{
			needsSelfDeserialization = !isAlreadyLoaded && !hasInProgressSelfLoad;

			// Create structure to track in-progress load for the resource, its StreamingData, and its dependencies
			inProgressLoadInformation = B3DMakeShared<InProgressLoadInformation>();
			inProgressLoadInformation->PackageReadLock = std::move(packageReadLock);
			inProgressLoadInformation->ResourceId = resourceId;
			inProgressLoadInformation->ResourceHandle = resourceHandle;
			inProgressLoadInformation->LoadOptions = loadOptions;
			inProgressLoadInformation->NeedsSelfDeserialization = needsSelfDeserialization;
			inProgressLoadInformation->InternalReferenceCount = loadOptions.KeepInternalReference ? 1 : 0;
			inProgressLoadInformation->RemainingResourcesToLoadCount = 1; // Self deserialization if needsSelfDeserialization, otherwise setup sentinel

			// If self deserialization is already in progress under a LoadDependencies=false load, wait for it to finish before finalizing this dependency load
			if(hasInProgressSelfLoad)
			{
				mDependantResourceLoads[resourceId].Add(inProgressLoadInformation);
				inProgressLoadInformation->RemainingResourcesToLoadCount++;
			}

			auto fnRegisterDependencies = [this, &resourceId, &inProgressLoadInformation](const Vector<UUID>& dependencyIds, Vector<HResource>& outHandles, FrameVector<UUID>& outIdsToLoad)
			{
				outHandles.reserve(dependencyIds.size());
				outIdsToLoad.reserve(dependencyIds.size());

				for(const UUID& dependencyId : dependencyIds)
				{
					if(dependencyId == resourceId)
						continue;

					HResource dependencyResourceHandle = GetOrCreateResourceHandle(dependencyId);
					outHandles.push_back(std::move(dependencyResourceHandle));

					const bool isDependencyLoaded = mLoadedResourceInformation.find(dependencyId) != mLoadedResourceInformation.end();
					if(isDependencyLoaded)
					{
						outIdsToLoad.push_back(dependencyId);
						continue;
					}

					if(WouldCreateLoadDependencyCycle(resourceId, dependencyId))
						continue;

					TInlineArray<TShared<InProgressLoadInformation>, 4>& dependantLoads = mDependantResourceLoads[dependencyId];
					if(std::find(dependantLoads.begin(), dependantLoads.end(), inProgressLoadInformation) != dependantLoads.end())
						continue;

					dependantLoads.Add(inProgressLoadInformation);
					inProgressLoadInformation->RemainingResourcesToLoadCount++;
					outIdsToLoad.push_back(dependencyId);
				}
			};

			if(loadOptions.LoadDependencies)
				fnRegisterDependencies(metaData->Dependencies, inProgressLoadInformation->DependencyResourceHandles, dependenciesToLoad);

			if(needsSelfDeserialization && metaData->StreamingMetaData != nullptr)
			{
				for(const UUID& streamingDataId : metaData->StreamingMetaData->StreamingDataIds)
					B3D_ASSERT(streamingDataId != resourceId);

				inProgressLoadInformation->StreamingMetaData = metaData->StreamingMetaData;
				fnRegisterDependencies(metaData->StreamingMetaData->StreamingDataIds, inProgressLoadInformation->StreamingDataResourceHandles, streamingDataToLoad);
			}

			mInProgressLoadInformation[resourceId].Add(inProgressLoadInformation);
		}
	}

	// Joined an already in-progress load that covers our request
	if(existingLoadToWaitOn != nullptr)
	{
		packageReadLock = nullptr;

		if(!loadOptions.AsynchronousLoad)
		{
			existingLoadToWaitOn->LoadingEvent.Wait();

			if(GetApplication().GetMainThreadId() == B3D_CURRENT_THREAD_ID)
				ResourceListenerManager::Instance().NotifyListeners(resourceId);
		}

		return resourceHandle;
	}

	auto fnLoadDependencies = [this, &inProgressLoadInformation](const FrameVector<UUID>& dependencyIds, const ResourceLoadOptions& dependencyLoadOptions)
	{
		for(const UUID& dependencyId : dependencyIds)
		{
			const HResource dependency = Load(dependencyId, dependencyLoadOptions);
			if(dependency != nullptr)
				continue;

			// The dependency doesn't exist, so no load of it will ever complete. Stop waiting on it, or this load never completes either.
			Lock lock(mLoadedResourceMutex);
			if(const auto found = mDependantResourceLoads.find(dependencyId); found != mDependantResourceLoads.end())
			{
				TInlineArray<TShared<InProgressLoadInformation>, 4>& dependantLoads = found->second;
				for(auto it = dependantLoads.begin(); it != dependantLoads.end(); ++it)
				{
					if(*it != inProgressLoadInformation)
						continue;

					dependantLoads.erase(it);

					if(B3D_ENSURE(inProgressLoadInformation->RemainingResourcesToLoadCount > 0))
						inProgressLoadInformation->RemainingResourcesToLoadCount--;

					break;
				}

				if(dependantLoads.Empty())
					mDependantResourceLoads.erase(found);
			}
		}
	};

	// Issue load request for all dependencies
	if(!dependenciesToLoad.empty())
	{
		ResourceLoadOptions dependencyLoadOptions;
		dependencyLoadOptions.LoadDependencies = false;
		dependencyLoadOptions.AsynchronousLoad = loadOptions.AsynchronousLoad;

		fnLoadDependencies(dependenciesToLoad, dependencyLoadOptions);
	}

	// Issue load request for all StreamingData (always loaded regardless of LoadDependencies, without keeping internal references)
	if(!streamingDataToLoad.empty())
	{
		ResourceLoadOptions streamingDataLoadOptions;
		streamingDataLoadOptions.LoadDependencies = false;
		streamingDataLoadOptions.AsynchronousLoad = asyncLoad;
		streamingDataLoadOptions.KeepInternalReference = false;

		fnLoadDependencies(streamingDataToLoad, streamingDataLoadOptions);
	}

	if(needsSelfDeserialization)
	{
		auto fnLoadFromPackageAndFinalize = [this, inProgressLoadInformationWeak = WeakSPtr<InProgressLoadInformation>(inProgressLoadInformation), package, resourceId]()
		{
			const TShared<InProgressLoadInformation> inProgressLoadInformation = inProgressLoadInformationWeak.lock();
			if(!B3D_ENSURE(inProgressLoadInformation != nullptr))
				return;

			inProgressLoadInformation->DeserializedResource = package->DeserializeResource(resourceId);

			{
				Lock lock(mLoadedResourceMutex);
				if(B3D_ENSURE(inProgressLoadInformation->RemainingResourcesToLoadCount > 0))
					inProgressLoadInformation->RemainingResourcesToLoadCount--;
			}

			TryFinalizeLoad(inProgressLoadInformation);
		};

		if(asyncLoad)
		{
			const String resourceFileName = metaData->Path.GetFilename();
			GetApplication().GetTaskScheduler().Post(SchedulerTask(fnLoadFromPackageAndFinalize, "Load resource", SchedulerTaskFlag::None, resourceFileName));
		}
		else
		{
			fnLoadFromPackageAndFinalize();
		}
	}
	else
	{
		// Release the setup sentinel count now that all dependency loads have been kicked off
		{
			Lock lock(mLoadedResourceMutex);
			if(B3D_ENSURE(inProgressLoadInformation->RemainingResourcesToLoadCount > 0))
				inProgressLoadInformation->RemainingResourcesToLoadCount--;
		}

		TryFinalizeLoad(inProgressLoadInformation);
	}

	if(!loadOptions.AsynchronousLoad)
	{
		inProgressLoadInformation->LoadingEvent.Wait();

		if(GetApplication().GetMainThreadId() == B3D_CURRENT_THREAD_ID)
			ResourceListenerManager::Instance().NotifyListeners(resourceId);
	}

	return resourceHandle;
}

void Resources::TryFinalizeLoad(const TShared<InProgressLoadInformation>& inProgressLoadInformation)
{
	UUID resourceId;
	TShared<Resource> deserializedResource;
	TShared<const StreamingMetaData> streamingMetaData;
	Vector<HResource> streamingDataHandles;
	Vector<HResource> dependencyHandles;
	TUnique<PackageReadLock> packageReadLock;
	bool needsSelfDeserialization = false;
	{
		Lock lock(mLoadedResourceMutex);

		const bool isReadyToFinalizeLoad = inProgressLoadInformation->RemainingResourcesToLoadCount == 0 && !inProgressLoadInformation->LoadFinished;
		if(!isReadyToFinalizeLoad)
			return;

		// Mark the load as complete so we don't finalize twice
		inProgressLoadInformation->LoadFinished = true;

		resourceId = inProgressLoadInformation->ResourceId;
		needsSelfDeserialization = inProgressLoadInformation->NeedsSelfDeserialization;
		deserializedResource = std::move(inProgressLoadInformation->DeserializedResource);
		streamingMetaData = inProgressLoadInformation->StreamingMetaData;
		streamingDataHandles = std::move(inProgressLoadInformation->StreamingDataResourceHandles);
		dependencyHandles = std::move(inProgressLoadInformation->DependencyResourceHandles);
		packageReadLock = std::move(inProgressLoadInformation->PackageReadLock);
	}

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
	dependencyHandles.clear();

	HResource resourceHandle;
	bool asynchronousLoad = false;
	bool isStreamingData = false;
	{
		Lock lock(mLoadedResourceMutex);

		if(needsSelfDeserialization)
		{
			inProgressLoadInformation->ResourceHandle.AssociateResourceWithHandle(deserializedResource, resourceId);

			if(deserializedResource != nullptr)
				deserializedResource->SetHandle(inProgressLoadInformation->ResourceHandle.GetWeak());
		}

		// Remove from in-progress map
		if(auto found = mInProgressLoadInformation.find(resourceId); B3D_ENSURE(found != mInProgressLoadInformation.end()))
		{
			TInlineArray<TShared<InProgressLoadInformation>, 1>& loadsPerResource = found->second;
			for(auto it = loadsPerResource.begin(); it != loadsPerResource.end(); ++it)
			{
				if((*it) == inProgressLoadInformation)
				{
					loadsPerResource.erase(it);
					break;
				}
			}

			if(loadsPerResource.Empty())
				mInProgressLoadInformation.erase(found);
		}

		// Add or update the loaded resource map
		const bool isResourceValid = needsSelfDeserialization ? (deserializedResource != nullptr) : inProgressLoadInformation->ResourceHandle.IsLoaded(false);
		if(isResourceValid)
		{
			LoadedResourceInformation* loadedResourceInformation;
			if(const auto foundLoadedResource = mLoadedResourceInformation.find(resourceId); foundLoadedResource != mLoadedResourceInformation.end())
			{
				loadedResourceInformation = foundLoadedResource->second.get();

				if(loadedResourceInformation->ResourceHandle == nullptr)
					loadedResourceInformation->ResourceHandle = inProgressLoadInformation->ResourceHandle.GetWeak();
			}
			else
			{
				TUnique<LoadedResourceInformation> newLoadedResourceInformation = B3DMakeUnique<LoadedResourceInformation>();
				newLoadedResourceInformation->ResourceHandle = inProgressLoadInformation->ResourceHandle.GetWeak();

				loadedResourceInformation = newLoadedResourceInformation.get();

				mLoadedResourceInformation[resourceId] = std::move(newLoadedResourceInformation);
			}

			if(inProgressLoadInformation->LoadOptions.LoadDependencies)
				loadedResourceInformation->DependenciesLoaded = true;

			if(inProgressLoadInformation->InternalReferenceCount > 0)
			{
				loadedResourceInformation->InternalReferenceCount += inProgressLoadInformation->InternalReferenceCount;
				for(u32 i = 0; i < inProgressLoadInformation->InternalReferenceCount; ++i)
					loadedResourceInformation->ResourceHandle.IncrementStrongReferenceCount();
			}
		}

		inProgressLoadInformation->ResourceHandle.NotifyLoadComplete();

		resourceHandle = std::move(inProgressLoadInformation->ResourceHandle);
		asynchronousLoad = inProgressLoadInformation->LoadOptions.AsynchronousLoad;

		if(resourceHandle.IsLoaded(false))
			isStreamingData = resourceHandle.GetShared()->IsDerivedFrom(StreamingData::GetRttiStatic());
	}

	// Release the package read lock only after the resource is published in mLoadedResourceInformation so package file change notifications reach it
	packageReadLock = nullptr;

	// Notify external code (skip StreamingData so ResourceListenerManager doesn't retain handles to transient streaming data)
	if(!isStreamingData)
	{
		if(resourceHandle.IsLoaded(false))
			OnResourceLoaded(resourceHandle);

		if(!asynchronousLoad && GetApplication().GetMainThreadId() == B3D_CURRENT_THREAD_ID)
			ResourceListenerManager::Instance().NotifyListeners(resourceId);
	}

	// Release our strong handle before notifying dependants so StreamingData handles drop to zero when the parent releases them
	resourceHandle = nullptr;
	deserializedResource = nullptr;

	// Record any dependants we need to notify, and decrement their load counts
	TInlineArray<TShared<InProgressLoadInformation>, 4> dependantLoads;
	{
		Lock lock(mLoadedResourceMutex);

		if(const auto found = mDependantResourceLoads.find(resourceId); found != mDependantResourceLoads.end())
		{
			dependantLoads = std::move(found->second);
			mDependantResourceLoads.erase(found);
		}

		for(const auto& dependantLoad : dependantLoads)
		{
			if(B3D_ENSURE(dependantLoad->RemainingResourcesToLoadCount > 0))
				dependantLoad->RemainingResourcesToLoadCount--;
		}
	}

	inProgressLoadInformation->LoadingEvent.Signal();

	// See if any dependant load's remaining resource count reached 0, and try to finalize them
	for(const auto& dependantLoad : dependantLoads)
		TryFinalizeLoad(dependantLoad);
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

				// Wait for any in-progress loads to complete before destroying the resource
				if(const auto found = mInProgressLoadInformation.find(resourceId); found != mInProgressLoadInformation.end())
				{
					for(const TShared<InProgressLoadInformation>& entry : found->second)
						inProgressLoadsToWaitOn.push_back(entry);
				}

				// Mark the resource as being destroyed so no new loads can start while it's being destroyed
				if(inProgressLoadsToWaitOn.empty())
				{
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
		package->SetStreamingMetaData(resource.GetId(), createdStreamingData.MetaData);

		for(const TShared<StreamingData>& streamingData : createdStreamingData.Entries)
			package->AddResource(Path(name + ".StreamingData/" + streamingData->GetId().ToString()), streamingData, resource.GetId());
	}

	PackageManagerSavePackageOptions packageSaveOptions;
	packageSaveOptions.Compress = saveOptions.Compress;
	packageSaveOptions.Overwrite = saveOptions.Overwrite;
	packageSaveOptions.VirtualPathPrefix = saveOptions.VirtualPathPrefix;

	PackageManager& packageManager = GetPackageManager();
	return packageManager.SavePackage(package, packagePath, packageSaveOptions) != nullptr;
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
		HResource resourceHandle;
		{
			Lock lock(mLoadedResourceMutex);

			if(const auto found = mLoadedResourceInformation.find(resourceId); found != mLoadedResourceInformation.end())
				resourceHandle = found->second->ResourceHandle.Lock();
		}

		if(resourceHandle == nullptr)
		{
			package->UnloadResource(resourceId);
			continue;
		}

		const TShared<Resource> resource = package->LoadResource(resourceId);
		if(resource == nullptr)
		{
			B3D_LOG(Warning, LogResources, "Failed to update resource '{0}' with new data from the package. Unknown error.", resourceId);
			continue;
		}

		if(resourceHandle.GetShared() != resource)
			UpdateHandle(resourceHandle, resource);
	}
}

TShared<Resource> Resources::FindLoadedResource(const UUID& resourceId) const
{
	Lock lock(mLoadedResourceMutex);

	if(const auto found = mLoadedResourceInformation.find(resourceId); found != mLoadedResourceInformation.end())
	{
		if(found->second->ResourceHandle.IsLoaded(false))
			return found->second->ResourceHandle.GetShared();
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

		if(auto found = mInProgressLoadInformation.find(uuid); checkInProgress && found != mInProgressLoadInformation.end())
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

		if(const auto found = mInProgressLoadInformation.find(resourceId); found != mInProgressLoadInformation.end())
		{
			const TInlineArray<TShared<InProgressLoadInformation>, 1>& inProgressLoadsPerResource = found->second;
			for(const TShared<InProgressLoadInformation>& entry : inProgressLoadsPerResource)
			{
				if(!B3D_ENSURE(entry != nullptr))
					continue;

				for(const auto& dependency : entry->DependencyResourceHandles)
					uniqueDependencies[dependency.GetId()] = dependency;

				for(const auto& streamingData : entry->StreamingDataResourceHandles)
					uniqueDependencies[streamingData.GetId()] = streamingData;
			}
		}
		else
		{
			// Either fully loaded or not being loaded at all, we don't even care about dependencies
			if(const auto foundLoaded = mLoadedResourceInformation.find(resourceId); foundLoaded != mLoadedResourceInformation.end())
				selfLoadProgress.Progress = 1.0f;
			else
				selfLoadProgress.Progress = 0.0f;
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
	HResource newHandle(resource, resourceId);

	{
		Lock handleLock(mResourceHandleMutex);

		if(resource)
		{
			Lock lock(mLoadedResourceMutex);

			// Ensure no handles with the same ID already exist
			auto found = mLoadedResourceInformation.find(resourceId);
			if(!B3D_ENSURE(found == mLoadedResourceInformation.end()))
				return {};

			resource->SetHandle(newHandle.GetWeak());

			TUnique<LoadedResourceInformation> loadedResourceInformation = B3DMakeUnique<LoadedResourceInformation>();
			loadedResourceInformation->ResourceHandle = newHandle.GetWeak();

			mLoadedResourceInformation[resourceId] = std::move(loadedResourceInformation);
		}

		mHandles[resourceId] = newHandle.GetHandleData();
	}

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
