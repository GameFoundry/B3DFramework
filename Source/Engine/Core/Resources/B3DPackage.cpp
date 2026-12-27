//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Resources/B3DPackage.h"
#include "RTTI/B3DPackageRTTI.h"
#include "B3DResource.h"
#include "B3DResources.h"
#include "Resources/B3DIStreamable.h"
#include "Resources/B3DStreamingData.h"
#include "FileSystem/B3DDataStream.h"
#include "FileSystem/B3DFileSystem.h"
#include "Serialization/B3DBinaryCloner.h"
#include "Serialization/B3DBinarySerializer.h"
#include "Serialization/B3DFileSerializer.h"
#include "Utility/B3DScopeGuard.h"
#include "Utility/B3DUtility.h"

using namespace b3d;

/** Resource header in packages with PackageVersion::Initial. */
struct SerializedResourceHeaderV0
{
	UUID Id = UUID::kEmpty;
	u64 OffsetInDataStream = 0;
	u64 SizeInDataStream = 0;
};

/** Resource header in packages with PackageVersion::Latest, letting us know where in the serialized data stream to find the resource data. */
struct SerializedResourceHeader
{
	SerializedResourceHeader() = default;
	SerializedResourceHeader(const SerializedResourceHeaderV0& header)
		: Id(header.Id), OffsetInDataStream(header.OffsetInDataStream), SizeInDataStream(header.SizeInDataStream)
	{ }

	UUID Id = UUID::kEmpty;
	u64 OffsetInDataStream = 0; /**< Offset at which the resource begins in the data stream (in bytes). */
	u64 SizeInDataStream = 0; /**< Size of the resources when serialized to the data stream (in bytes). */
	u32 StreamingDataOffset = 0; /**< Offset of a StreamingData's bytes from OffsetInDataStream (in bytes). 0 if the resource isn't StreamingData. */
	u32 StreamingDataByteCount = 0; /**< Number of those bytes. */
};

/** Reads resource headers stored as @p HeaderType, and converts them to the latest version. */
template<class HeaderType>
static Vector<SerializedResourceHeader> ReadResourceHeaders(const DataStream& stream, u32 resourceCount)
{
	Vector<HeaderType> storedHeaders(resourceCount);
	stream.Read(storedHeaders.data(), storedHeaders.size() * sizeof(HeaderType));

	return Vector<SerializedResourceHeader>(storedHeaders.begin(), storedHeaders.end());
}

RTTIType* PackageResourceMetaData::GetRttiStatic()
{
	return PackageResourceMetaDataRTTI::Instance();
}

RTTIType* PackageResourceMetaData::GetRtti() const
{
	return GetRttiStatic();
}

RTTIType* PackageResourceUserMetaData::GetRttiStatic()
{
	return PackageResourceUserMetaDataRTTI::Instance();
}

RTTIType* PackageResourceUserMetaData::GetRtti() const
{
	return GetRttiStatic();
}

RTTIType* PackageMetaData::GetRttiStatic()
{
	return PackageMetaDataRTTI::Instance();
}

RTTIType* PackageMetaData::GetRtti() const
{
	return GetRttiStatic();
}

PackageHierarchy::Entry::~Entry()
{
	for (auto& entry : Children)
	{
		if(B3D_ENSURE(entry != nullptr))
			B3DPoolDelete(entry);
	}
}

PackageHierarchy::~PackageHierarchy()
{
	if(Root != nullptr)
		B3DPoolDelete(Root);
}

PackageHierarchy& PackageHierarchy::operator=(PackageHierarchy&& other)
{
	if(&other != this)
	{
		if(Root != nullptr)
			B3DPoolDelete(Root);

		Root = std::exchange(other.Root, nullptr);
	}

	return *this;
}

PackageHierarchy::Entry* PackageHierarchy::FindEntry(const Path& path) const
{
	auto fnFindEntryRecursive = [](Entry* parent, const Path& path, u32 pathEntryIndex, u32 pathEntryCount, const auto& fnFindEntryRecursive) -> Entry*
	{
		if(!B3D_ENSURE(parent))
			return nullptr;

		const String& pathEntryName = pathEntryIndex < path.GetDirectoryCount() ? path.GetDirectory(pathEntryIndex) : path.GetFilename();

		Entry* childEntry = nullptr;
		for (auto& child : parent->Children)
		{
			if (child->Name == pathEntryName)
			{
				childEntry = child;
				break;
			}
		}

		if (childEntry == nullptr)
			return nullptr;

		const bool isLastEntry = (pathEntryIndex + 1) == pathEntryCount;
		if (isLastEntry)
			return childEntry;

		if (childEntry->Type == EntryType::Resource)
			return nullptr;

		return fnFindEntryRecursive(childEntry, path, pathEntryIndex + 1, pathEntryCount, fnFindEntryRecursive);
	};

	const u32 pathEntryCount = path.GetDirectoryCount() + (path.IsFile() ? 1 : 0);
	return fnFindEntryRecursive(Root, path, 0, pathEntryCount, fnFindEntryRecursive);
}

Package::Package(String name, const UUID& id) :
mName(std::move(name)), mId(id)
{
	if (mId.Empty())
		mId = UUIDGenerator::GenerateRandom();
}

void Package::SetPackageId(const UUID& id)
{
	if(!ValidateNotTrackedByPackageManager("change the package ID"))
		return;

	Lock lock(mMetaDataMutex);
	mId = id;
}

void Package::SetPackageName(const String& name)
{
	Lock lock(mMetaDataMutex);
	mName = name;
}

const TShared<PackageMetaData>& Package::GetPackageMetaData() const
{
	Lock lock(mMetaDataMutex);
	return mPackageMetaData;
}

void Package::SetPackageMetaData(const TShared<PackageMetaData>& metaData)
{
	Lock lock(mMetaDataMutex);
	mPackageMetaData = metaData;
}

bool Package::IsEmpty() const
{
	Lock lock(mMetaDataMutex);
	return mResourceInformationByUUID.empty();
}

Vector<UUID> Package::CreateResourceIdList() const
{
	Vector<UUID> output;

	Lock lock(mMetaDataMutex);
	output.reserve(mResourceInformationByUUID.size());

	for (const auto& entry : mResourceInformationByUUID)
		output.push_back(entry.first);

	return output;
}

PackageHierarchy Package::CreateHierarchy() const
{
	PackageHierarchy output;
	output.Root = B3DPoolNew<PackageHierarchy::Entry>(PackageHierarchy::EntryType::Folder);

	auto fnCreateEntriesRecursive = [](PackageHierarchy::Entry* parent, const Path& path, u32 pathEntryIndex, u32 pathEntryCount, const TShared<PackageResourceMetaData>& metaData, const auto& fnCreateEntriesRecursive)
	{
		if(!B3D_ENSURE(parent))
			return;

		const String& pathEntryName = pathEntryIndex < path.GetDirectoryCount() ? path.GetDirectory(pathEntryIndex) : path.GetFilename();

		PackageHierarchy::Entry* foundChild = nullptr;
		for (const auto& child : parent->Children)
		{
			if (child->Name == pathEntryName)
			{
				foundChild = child;
				break;
			}
		}

		const bool isLastEntry = (pathEntryIndex + 1) == pathEntryCount;
		const bool isFolder = !isLastEntry || metaData == nullptr || metaData->Flags.IsSet(PackageResourceFlag::Folder);
		if (!foundChild)
		{
			Path entryPath = path.GetSubPath(pathEntryIndex + 1);
			if (pathEntryIndex == path.GetDirectoryCount())
				entryPath.SetFilename(path.GetFilename());

			foundChild = B3DPoolNew<PackageHierarchy::Entry>(isFolder ? PackageHierarchy::EntryType::Folder : PackageHierarchy::EntryType::Resource, pathEntryName, entryPath, metaData);
			parent->Children.push_back(foundChild);
		}

		if (foundChild->Type == PackageHierarchy::EntryType::Resource)
		{
			B3D_ASSERT(!isFolder);
			return;
		}

		if (!isLastEntry)
			fnCreateEntriesRecursive(foundChild, path, pathEntryIndex + 1, pathEntryCount, metaData, fnCreateEntriesRecursive);
	};

	Lock lock(mMetaDataMutex);
	{
		for (const auto& entry : mResourceInformationByUUID)
		{
			const TShared<PackageResourceMetaData>& metaData = entry.second->MetaData;

			const u32 pathEntryCount = metaData->Path.GetDirectoryCount() + (metaData->Path.IsFile() ? 1 : 0);
			fnCreateEntriesRecursive(output.Root, metaData->Path, 0, pathEntryCount, metaData, fnCreateEntriesRecursive);
		}
	}

	return output;
}

bool Package::BreakCombinedPackagePath(const Path& combinedPath, Path& outPathToPackage, Path& outPathToResource)
{
	outPathToPackage.Clear();
	outPathToResource.Clear();

	const u32 directoryCount = combinedPath.GetDirectoryCount();

	for(u32 directoryIndex = 0; directoryIndex < directoryCount; directoryIndex++)
	{
		const String& directory = combinedPath.GetDirectory(directoryIndex);

		if(StringUtility::EndsWith(directory, kPackageExtension))
		{
			outPathToPackage = combinedPath.GetSubPath(directoryIndex);
			outPathToPackage.SetFilename(directory);

			continue;
		}

		if(!outPathToPackage.IsEmpty())
			outPathToResource.PushDirectory(directory);
	}

	if(combinedPath.IsFile())
	{
		if(!outPathToPackage.IsEmpty())
		{
			outPathToResource.SetFilename(combinedPath.GetFilename());
		}
	}

	return !outPathToResource.IsEmpty();
}

bool Package::Contains(const UUID& id) const
{
	Lock lock(mMetaDataMutex);
	return GetResourceInformation(id, false) != nullptr;
}

bool Package::Contains(const Path& path) const
{
	Lock lock(mMetaDataMutex);
	return GetResourceInformation(path, false) != nullptr;
}

TShared<const PackageResourceMetaData> Package::GetResourceMetaData(const UUID& id) const
{
	Lock lock(mMetaDataMutex);
	const ResourceInformation* const resourceInformation = GetResourceInformation(id);

	return resourceInformation ? resourceInformation->MetaData : nullptr;
}

TShared<const PackageResourceMetaData> Package::GetResourceMetaData(const Path& path) const
{
	Lock lock(mMetaDataMutex);
	const ResourceInformation* const resourceInformation = GetResourceInformation(path);

	return resourceInformation ? resourceInformation->MetaData : nullptr;
}

void Package::SetResourceMetaData(const UUID& id, const TShared<PackageResourceUserMetaData>& data)
{
	Lock lock(mMetaDataMutex);
	ResourceInformation* const resourceInformation = GetResourceInformation(id);

	if (resourceInformation)
	{
		// Always make a copy and user might be reading from the meta-data, and we cannot modify it in a thread safe way
		const TShared<PackageResourceMetaData> metaDataCopy = B3DRTTIClone(resourceInformation->MetaData);

		metaDataCopy->AdditionalMetaData = data;
		resourceInformation->MetaData = metaDataCopy;
	}
}

void Package::SetResourceMetaData(const Path& path, const TShared<PackageResourceUserMetaData>& data)
{
	Lock lock(mMetaDataMutex);
	ResourceInformation* const resourceInformation = GetResourceInformation(path);

	if (resourceInformation)
	{
		// Always make a copy and user might be reading from the meta-data, and we cannot modify it in a thread safe way
		const TShared<PackageResourceMetaData> metaDataCopy = B3DRTTIClone(resourceInformation->MetaData);

		metaDataCopy->AdditionalMetaData = data;
		resourceInformation->MetaData = metaDataCopy;
	}
}

PackageResourceLoadState Package::GetResourceLoadState(const UUID& id) const
{
	Lock lock(mMetaDataMutex);
	const ResourceInformation* const resourceInformation= GetResourceInformation(id);

	return resourceInformation ? resourceInformation->LoadState : PackageResourceLoadState::Unloaded;
}

float Package::GetResourceLoadProgress(const UUID& id) const
{
	Lock lock(mMetaDataMutex);
	const ResourceInformation* const resourceInformation= GetResourceInformation(id);

	return resourceInformation ? resourceInformation->LoadProgress.load(std::memory_order_relaxed) : 0.0f;
}

void Package::AddResource(const Path& path, const HResource& resource, const UUID& parentId, const UUID& parentDataVersion)
{
	B3D_ASSERT(!resource.IsLoaded(false) || resource->GetId() == resource.GetId());
	AddResource(path, resource.GetShared(), parentId, parentDataVersion);
}

void Package::AddResource(const Path& path, const TShared<Resource>& resource, const UUID& parentId, const UUID& parentDataVersion)
{
	if(!ValidateNotTrackedByPackageManager("add a resource"))
		return;

	UUID id;
	if (resource != nullptr)
	{
		id = resource->GetId();

		if (id.Empty())
		{
			B3D_LOG(Error, LogResources, "Cannot register resource in package {0} ({1}) at path {2}. Provided resource id is empty.", mName, mAssociatedPackageFilePath, path);
			return;
		}

		if (parentId == id)
		{
			B3D_LOG(Error, LogResources, "Cannot register resource in package {0} ({1}) at path {2}. A resource cannot be its own parent.", mName, mAssociatedPackageFilePath, path);
			return;
		}

		if (parentId.Empty() != parentDataVersion.Empty())
		{
			B3D_LOG(Error, LogResources, "Cannot register resource in package {0} ({1}) at path {2}. A subresource needs both the ID and the data version of its "
				"parent, and other resources neither.", mName, mAssociatedPackageFilePath, path);
			return;
		}
	}
	else
	{
		if (!parentId.Empty() || !parentDataVersion.Empty())
		{
			B3D_LOG(Error, LogResources, "Cannot register folder in package {0} ({1}) at path {2}. Folders cannot have a parent.", mName, mAssociatedPackageFilePath, path);
			return;
		}

		id = UUIDGenerator::GenerateRandom();
	}

	if (path.IsAbsolute())
	{
		B3D_LOG(Error, LogResources, "Cannot register resource in package {0} ({1}) at path {2}. Provided path must be relative. ", mName, mAssociatedPackageFilePath, path);
		return;
	}

	if (path.IsEmpty())
	{
		B3D_LOG(Error, LogResources, "Cannot register resource in package {0} ({1}). Provided path must not be empty. ", mName, mAssociatedPackageFilePath);
		return;
	}

	TShared<PackageResourceMetaData> metaData = B3DMakeShared<PackageResourceMetaData>();
	metaData->Path = path;
	metaData->Id = id;
	metaData->ParentId = parentId;
	metaData->ParentDataVersion = parentDataVersion;
	metaData->TypeId = resource != nullptr ? resource->GetTypeId() : 0;
	metaData->ResourceMetaData = resource != nullptr ? resource->GetMetaData() : nullptr;

	if(resource != nullptr)
	{
		const Vector<ResourceDependency> resourceDependencies = Utility::FindResourceDependencies(*resource);
		metaData->Dependencies.reserve(resourceDependencies.size());

		for(const auto& entry : resourceDependencies)
			metaData->Dependencies.push_back(entry.Resource.GetId());

		if(!resource->IsCompressible())
			metaData->Flags.Set(PackageResourceFlag::DontCompress);

		if(resource->AsInterface<IStreamable>() != nullptr)
			metaData->Flags.Set(PackageResourceFlag::HasStreamingData);

		metaData->DataVersion = UUIDGenerator::GenerateRandom();
	}
	else
	{
		metaData->Flags.Set(PackageResourceFlag::Folder);
	}

	TUnique<ResourceInformation> resourceInformation = B3DMakeUnique<ResourceInformation>();
	resourceInformation->LoadedResource = resource;
	resourceInformation->MetaData = metaData;
	resourceInformation->LoadState = PackageResourceLoadState::Loaded;
	resourceInformation->LoadProgress = 1.0f;
	resourceInformation->IsLoadedResourceDirty = true;

	Lock lock(mMetaDataMutex);

	if (mResourceInformationByPath.find(path) != mResourceInformationByPath.end())
	{
		B3D_LOG(Error, LogResources, "Cannot register resource in package {0} ({1}) at path {2}. Resource at path already exists. ", mName, mAssociatedPackageFilePath, path);
		return;
	}

	if (mResourceInformationByUUID.find(id) != mResourceInformationByUUID.end())
	{
		B3D_LOG(Error, LogResources, "Cannot register resource in package {0} ({1}) at path {2}. Resource with UUID {3} already exists. ", mName, mAssociatedPackageFilePath, path, id);
	}

	mResourceInformationByPath[path] = resourceInformation.get();
	mResourceInformationByUUID[id] = std::move(resourceInformation);
	mResourceListChanged = true;
}

void Package::RemoveResource(const Path& path, bool recursive)
{
	if(!ValidateNotTrackedByPackageManager("remove a resource"))
		return;

	Lock lock(mMetaDataMutex);

	RemoveResourceUnlocked(path, recursive);
}

void Package::RemoveResourceUnlocked(const Path& path, bool recursive)
{
	mResourceListChanged = true;

	if(!recursive)
	{
		if(const auto found = mResourceInformationByPath.find(path); found != mResourceInformationByPath.end())
		{
			const UUID& id = found->second->MetaData->Id;

			mResourceInformationByPath.erase(found);
			mResourceInformationByUUID.erase(id);
		}
	}
	else
	{
		for (auto it = mResourceInformationByPath.begin(); it != mResourceInformationByPath.end();)
		{
			if (path.Includes(it->first, true))
			{
				const UUID& id = it->second->MetaData->Id;

				it = mResourceInformationByPath.erase(it);
				mResourceInformationByUUID.erase(id);
			}
			else
			{
				++it;
			}
		}
	}
}

void Package::RemoveResource(const UUID& id, bool recursive)
{
	if(!ValidateNotTrackedByPackageManager("remove a resource"))
		return;

	Lock lock(mMetaDataMutex);

	if (const auto found = mResourceInformationByUUID.find(id); found != mResourceInformationByUUID.end())
	{
		// A copy, as the path is stored in the entry being removed
		const Path path = found->second->MetaData->Path;
		RemoveResourceUnlocked(path, recursive);

		return;
	}

	B3D_LOG(Warning, LogResources, "Cannot remove resource {0} from package {1} ({2}). Provided resource is not part of this package.", id, mName, mAssociatedPackageFilePath);
}

void Package::SetResource(const TShared<Resource>& resource, bool markAsDirty)
{
	if(!ValidateNotTrackedByPackageManager("change a resource"))
		return;

	if(resource == nullptr)
	{
		B3D_LOG(Error, LogResources, "Cannot change resource in package {0} ({1}). Provided resource is null.", mName, mAssociatedPackageFilePath);
		return;
	}

	const UUID& id = resource->GetId();
	if (id.Empty())
	{
		B3D_LOG(Error, LogResources, "Cannot change resource in package {0} ({1}). Provided resource id is empty.", mName, mAssociatedPackageFilePath);
		return;
	}

	Lock lock(mMetaDataMutex);
	ResourceInformation* const resourceInformation = GetResourceInformation(id);

	if (!resourceInformation)
		return;

	// Wait if load in progress
	resourceInformation->LoadSignal.Wait(lock, [resourceInformation] { return resourceInformation->LoadState != PackageResourceLoadState::InProgress; });

	// Always make a copy and user might be reading from the meta-data, and we cannot modify it in a thread safe way
	const TShared<PackageResourceMetaData> metaDataCopy = B3DRTTIClone(resourceInformation->MetaData);
	metaDataCopy->TypeId = resource->GetTypeId();
	metaDataCopy->ResourceMetaData = resource->GetMetaData();

	const Vector<ResourceDependency> resourceDependencies = Utility::FindResourceDependencies(*resource);
	metaDataCopy->Dependencies.clear();
	metaDataCopy->Dependencies.reserve(resourceDependencies.size());

	for(const auto& entry : resourceDependencies)
		metaDataCopy->Dependencies.push_back(entry.Resource.GetId());

	if(resource->IsCompressible())
		metaDataCopy->Flags.Unset(PackageResourceFlag::DontCompress);
	else
		metaDataCopy->Flags.Set(PackageResourceFlag::DontCompress);

	if(resource->AsInterface<IStreamable>() != nullptr)
		metaDataCopy->Flags.Set(PackageResourceFlag::HasStreamingData);
	else
		metaDataCopy->Flags.Unset(PackageResourceFlag::HasStreamingData);

	if(markAsDirty)
		metaDataCopy->DataVersion = UUIDGenerator::GenerateRandom();

	resourceInformation->LoadedResource = resource;
	resourceInformation->MetaData = metaDataCopy;
	resourceInformation->LoadState = PackageResourceLoadState::Loaded;
	resourceInformation->LoadProgress = 1.0f;
	resourceInformation->IsLoadedResourceDirty = resourceInformation->IsLoadedResourceDirty || markAsDirty;
}

bool Package::SetResourcePath(const UUID& id, const Path& path, bool recursive)
{
	if (id.Empty())
	{
		B3D_LOG(Error, LogResources, "Unable to set resource path '{2}' in package {0} ({1}). Provided resource id is empty.", mName, mAssociatedPackageFilePath, path);
		return false;
	}

	if(path.IsAbsolute())
	{
		B3D_LOG(Error, LogResources, "Unable to set resource path '{2}' in package {0} ({1}). Provided path must be relative. ", mName, mAssociatedPackageFilePath, path);
		return false;
	}

	if(path.IsEmpty())
	{
		B3D_LOG(Error, LogResources, "Unable to set resource path in package {0} ({1}). Provided path must not be empty. ", mName, mAssociatedPackageFilePath);
		return false;
	}

	Path currentPath;
	{
		Lock lock(mMetaDataMutex);

		const ResourceInformation* const resourceInformation = GetResourceInformation(id);
		if (!resourceInformation)
			return false;

		currentPath = resourceInformation->MetaData->Path;
	}

	return SetResourcePath(currentPath, path, recursive);
}

bool Package::SetResourcePath(const Path& path, const Path& newPath, bool recursive)
{
	if(!ValidateNotTrackedByPackageManager("change a resource path"))
		return false;

	if(path.IsAbsolute())
	{
		B3D_LOG(Error, LogResources, "Unable to set resource path '{2}' in package {0} ({1}). Provided path must be relative. ", mName, mAssociatedPackageFilePath, path);
		return false;
	}

	if(path.IsEmpty())
	{
		B3D_LOG(Error, LogResources, "Unable to set resource path in package {0} ({1}). Provided path must not be empty. ", mName, mAssociatedPackageFilePath);
		return false;
	}

	if(path == newPath)
		return true;

	Lock lock(mMetaDataMutex);

	auto fnChangePath = [this](ResourceInformation* const resourceInformation, const Path& oldPath, const Path& newPath) -> bool
	{
		if (const auto foundNew = mResourceInformationByPath.find(newPath); foundNew != mResourceInformationByPath.end())
		{
			B3D_LOG(Error, LogResources, "Unable to set resource path '{2}' in package {0} ({1}). Resource at path already exists. ", mName, mAssociatedPackageFilePath, newPath);
			return false;
		}

		// Always make a copy and user might be reading from the meta-data, and we cannot modify it in a thread safe way
		const TShared<PackageResourceMetaData> metaDataCopy = B3DRTTIClone(resourceInformation->MetaData);
		metaDataCopy->Path = newPath;

		resourceInformation->MetaData = metaDataCopy;
		if(resourceInformation->LoadedResource != nullptr)
		{
			resourceInformation->LoadedResource->SetName(metaDataCopy->GetResourceName());
		}

		mResourceInformationByPath[newPath] = resourceInformation; 
		mResourceInformationByPath.erase(oldPath);

		return true;
	};

	if(!recursive)
	{
		const auto foundExisting = mResourceInformationByPath.find(path);
		if(foundExisting == mResourceInformationByPath.end())
			return false;

		return fnChangePath(foundExisting->second, path, newPath);
	}
	else
	{
		bool foundAny = false;
		bool changedAll = true;

		UnorderedMap<Path, ResourceInformation*, PathHashFunction<true>, PathEqualsFunction<true>> resourceInformationCopy = mResourceInformationByPath;
		for(const auto& resourceInformationPair : resourceInformationCopy)
		{
			if(!path.Includes(resourceInformationPair.first, true))
				continue;

			foundAny = true;

			const Path newResourcePath = resourceInformationPair.first.GetRelative(path).GetAbsolute(newPath);
			changedAll &= fnChangePath(resourceInformationPair.second, resourceInformationPair.first, newResourcePath);
		}

		return foundAny && changedAll;
	}
}

TShared<Resource> Package::LoadResource(const Path& path)
{
	UUID id;
	{
		Lock lock(mMetaDataMutex);

		if(const auto found = mResourceInformationByPath.find(path); found != mResourceInformationByPath.end())
			id = found->second->MetaData->Id;
		else
		{
			B3D_LOG(Warning, LogResources, "Failed to load resource at path '{2}' from package {0} ({1}). Resource is not found in the package.", mName, mAssociatedPackageFilePath, path);
			return nullptr;
		}
	}

	return LoadResource(id);
}

TShared<Resource> Package::LoadResource(const UUID& id)
{
	u64 offsetInDataStream = 0;
	u64 sizeInDataStream = 0;
	CompressionType compressionType = CompressionType::Uncompressed;
	bool canStartLoad = false;
	std::atomic<float>* progress = nullptr;
	{
		Lock lock(mMetaDataMutex);

		ResourceInformation* resourceInformation = GetResourceInformation(id);
		if (!resourceInformation)
			return nullptr;

		// Already loaded
		if(resourceInformation->LoadState == PackageResourceLoadState::Loaded)
		{
			B3D_ENSURE(resourceInformation->LoadedResource != nullptr);
			B3D_ENSURE(!resourceInformation->LoadedResource->IsDestroyed()); // Package should be responsible for destroying the resource

			return resourceInformation->LoadedResource;
		}

		// Start load if unloaded
		if (resourceInformation->LoadState == PackageResourceLoadState::Unloaded)
		{
			resourceInformation->LoadProgress.store(0.0f, std::memory_order_relaxed);
			resourceInformation->LoadState = PackageResourceLoadState::InProgress;

			offsetInDataStream = resourceInformation->OffsetInDataStream;
			sizeInDataStream = resourceInformation->SizeInDataStream;
			compressionType = resourceInformation->MetaData->CompressionType;
			progress = &resourceInformation->LoadProgress;

			canStartLoad = true;
		}
		else
		{
			// Wait if in progress
			resourceInformation->LoadSignal.Wait(lock, [resourceInformation] { return resourceInformation->LoadState != PackageResourceLoadState::InProgress; });

			if(resourceInformation->LoadState == PackageResourceLoadState::Loaded)
			{
				B3D_ENSURE(resourceInformation->LoadedResource != nullptr);
				B3D_ENSURE(!resourceInformation->LoadedResource->IsDestroyed()); // Package should be responsible for destroying the resource

				return resourceInformation->LoadedResource;
			}
		}
	}

	if (canStartLoad)
	{
		// Note: It's important that associated ResourceInformation is not destroyed while load is in progress, as we're referencing the progress field
		const TShared<Resource> resource = LoadAndDeserializeResource(id, offsetInDataStream, sizeInDataStream, compressionType, *progress);

		Lock lock(mMetaDataMutex);

		ResourceInformation* resourceInformation = GetResourceInformation(id);
		if (!resourceInformation)
		{
			// Resource was likely removed from the package by another thread
			return nullptr;
		}

		if (resource == nullptr)
		{
			// Load error occurred, reset the state
			B3D_ASSERT(resourceInformation->LoadState == PackageResourceLoadState::InProgress);
			resourceInformation->LoadState = PackageResourceLoadState::Unloaded;
			resourceInformation->LoadProgress.store(0.0f, std::memory_order_relaxed);

			resourceInformation->LoadSignal.NotifyAll();
			return nullptr;
		}

		B3D_ASSERT(resourceInformation->MetaData != nullptr);
		resource->SetName(resourceInformation->MetaData->GetResourceName());

		B3D_ASSERT(resourceInformation->LoadState == PackageResourceLoadState::InProgress);
		resourceInformation->LoadState = PackageResourceLoadState::Loaded;
		resourceInformation->LoadProgress.store(1.0f, std::memory_order_relaxed);
		resourceInformation->LoadedResource = resource;

		resourceInformation->LoadSignal.NotifyAll();

		return resourceInformation->LoadedResource;
	}

	// Resource was unloaded by another thread, try the load again.
	return LoadResource(id);
}

TShared<Resource> Package::DeserializeResource(const Path& path) const
{
	UUID id;
	{
		Lock lock(mMetaDataMutex);

		if(const auto found = mResourceInformationByPath.find(path); found != mResourceInformationByPath.end())
			id = found->second->MetaData->Id;
		else
		{
			B3D_LOG(Warning, LogResources, "Failed to deserialize resource at path '{2}' from package {0} ({1}). Resource is not found in the package.", mName, mAssociatedPackageFilePath, path);
			return nullptr;
		}
	}

	return DeserializeResource(id);
}

TShared<Resource> Package::DeserializeResource(const UUID& id) const
{
	u64 offsetInDataStream;
	u64 sizeInDataStream;
	CompressionType compressionMethod;
	{
		Lock lock(mMetaDataMutex);

		ResourceInformation* resourceInformation = GetResourceInformation(id);
		if (!resourceInformation)
			return nullptr;

		offsetInDataStream = resourceInformation->OffsetInDataStream;
		sizeInDataStream = resourceInformation->SizeInDataStream;
		compressionMethod = resourceInformation->MetaData->CompressionType;
	}

	std::atomic<float> progress;
	TShared<Resource> resource = LoadAndDeserializeResource(id, offsetInDataStream, sizeInDataStream, compressionMethod, progress);

	if (resource == nullptr)
		return nullptr;

	Lock lock(mMetaDataMutex);

	ResourceInformation* const resourceInformation = GetResourceInformation(id);

	if(!resourceInformation)
	{
		// Resource was likely removed from the package by another thread
		return nullptr;
	}

	B3D_ASSERT(resourceInformation->MetaData != nullptr);
	resource->SetName(resourceInformation->MetaData->GetResourceName());

	return resource;
}

TShared<Resource> Package::GetResource(const Path& path) const
{
	UUID id;
	{
		Lock lock(mMetaDataMutex);

		if (const auto found = mResourceInformationByPath.find(path); found != mResourceInformationByPath.end())
			id = found->second->MetaData->Id;
		else
		{
			B3D_LOG(Warning, LogResources, "Failed to get resource at path '{2}' from package {0} ({1}). Resource is not found in the package.", mName, mAssociatedPackageFilePath, path);
			return nullptr;
		}
	}

	return GetResource(id);
}

TShared<Resource> Package::GetResource(const UUID& id) const
{
	Lock lock(mMetaDataMutex);

	ResourceInformation* resourceInformation = GetResourceInformation(id);
	if (!resourceInformation)
	{
		B3D_LOG(Warning, LogResources, "Failed to get resource with id '{2}' from package {0} ({1}). Resource is not found in the package.", mName, mAssociatedPackageFilePath, id);
		return nullptr;
	}

	if (resourceInformation->LoadState == PackageResourceLoadState::Loaded)
	{
		B3D_ENSURE(resourceInformation->LoadedResource != nullptr);
		B3D_ENSURE(!resourceInformation->LoadedResource->IsDestroyed()); // Package should be responsible for destroying the resource

		return resourceInformation->LoadedResource;
	}

	return nullptr;
}

void Package::UnloadResource(const UUID& id)
{
	if(id.Empty())
	{
		B3D_LOG(Warning, LogResources, "Failed to unload resource with from package {0} ({1}). Provided id is empty.", mName, mAssociatedPackageFilePath, id);
		return;
	}

	{
		Lock lock(mMetaDataMutex);

		if(const auto found = mResourceInformationByUUID.find(id); found != mResourceInformationByUUID.end())
		{
			ResourceInformation* resourceInformation = found->second.get();

			// Wait for the load to complete if in progress, we don't have a mechanism to abort the load
			resourceInformation->LoadSignal.Wait(lock, [resourceInformation] { return resourceInformation->LoadState != PackageResourceLoadState::InProgress; });

			if(resourceInformation->LoadState == PackageResourceLoadState::Loaded)
				UnloadResource(resourceInformation);

			return;
		}
	}

	B3D_LOG(Warning, LogResources, "Failed to unload resource with id '{2}' from package {0} ({1}). Resource is not found in the package.", mName, mAssociatedPackageFilePath, id);
}

void Package::UnloadAllResources()
{
	Lock lock(mMetaDataMutex);

	for (const auto& entryPair : mResourceInformationByUUID)
	{
		ResourceInformation *const resourceInformation= entryPair.second.get();

		// Wait for the load to complete if in progress, we don't have a mechanism to abort the load
		resourceInformation->LoadSignal.Wait(lock, [resourceInformation] { return resourceInformation->LoadState != PackageResourceLoadState::InProgress; });

		if (resourceInformation->LoadState == PackageResourceLoadState::Loaded)
			UnloadResource(resourceInformation);
	}
}

u64 Package::GetResourceSizeInDataStream(const UUID& id) const
{
	Lock lock(mMetaDataMutex);
	const ResourceInformation* const resourceInformation= GetResourceInformation(id);

	return resourceInformation ? resourceInformation->SizeInDataStream : 0;
}

TOptional<StreamingDataLocation> Package::TryGetStreamingDataLocation(const UUID& id) const
{
	Lock lock(mMetaDataMutex);

	// Data changed since the last save isn't in the file yet
	const ResourceInformation* const resourceInformation = GetResourceInformation(id, false);
	if(resourceInformation == nullptr || resourceInformation->StreamingDataOffset == 0 || resourceInformation->IsLoadedResourceDirty)
		return {};

	Lock pathLock(mPathMutex);
	if(mAssociatedPackageFilePath.IsEmpty())
		return {};

	return StreamingDataLocation(mAssociatedPackageFilePath, resourceInformation->OffsetInDataStream + resourceInformation->StreamingDataOffset, resourceInformation->StreamingDataByteCount);
}

TShared<Resource> Package::LoadAndDeserializeResource(const UUID& id, u64 offsetInStream, u64 sizeInStream, CompressionType compressionType, std::atomic<float>& outProgress) const
{
	Path packagePath;
	FileAccessFlags fileAccess = FileAccessFlag::Read | FileAccessFlag::Async;
	{
		Lock lock(mPathMutex);
		packagePath = mAssociatedPackageFilePath;

		// Windows suspends BypassIO for a file while anything reads it through the OS cache, so for the StreamingData in it too
		if(mHoldsStreamingDataBytes)
			fileAccess |= FileAccessFlag::Unbuffered;
	}

	// Note: File content must be synchronized at a higher level via package locks, to avoid multiple packages accessing the same file.
	TShared<DataStream> dataStream = FileSystem::OpenFile(packagePath, fileAccess);

	if (!dataStream)
	{
		B3D_LOG(Error, LogResources, "Cannot deserialize package resource with id '{2}' in package {0} ({1}). The package has not been serialized or the package file is missing.", mName, packagePath, id);
		return nullptr;
	}

	if (!dataStream->IsReadable())
	{
		B3D_LOG(Error, LogResources, "Cannot deserialize package resource with id '{2}' in package {0} ({1}). The data stream from package file is not readable.", mName, packagePath, id);
		return nullptr;
	}

	if (offsetInStream >= dataStream->Size())
	{
		B3D_LOG(Error, LogResources, "Cannot deserialize package resource with id '{2}' in package {0} ({1}). Data stream from package file reached end prematurely.", mName, packagePath, id);
		return nullptr;
	}

	dataStream->Seek(offsetInStream);

	RTTIOperationEngineContext rttiOperationContext;

	TShared<IReflectable> loadedData;
	if (compressionType == CompressionType::Uncompressed)
	{
		BinarySerializer binarySerializer;
		loadedData = binarySerializer.Decode(dataStream, (u32)sizeInStream, rttiOperationContext, BinarySerializerFlag::None,
			[&outProgress](float progress) { outProgress.exchange(progress, std::memory_order_relaxed); });
	}
	else
	{
		static constexpr float kCompressionProgressWeight = 0.9f; // Assuming compression will take 90% of the deserialization time.
		const TShared<MemoryDataStream> uncompressedStream = B3DMakeShared<MemoryDataStream>();

		const bool decompressionSuccessful = Compression::Decompress(*dataStream, *uncompressedStream, sizeInStream, compressionType, [&outProgress](float progress) {
			outProgress.exchange(progress * kCompressionProgressWeight, std::memory_order_relaxed);
		});

		uncompressedStream->Seek(0);

		if (decompressionSuccessful)
		{
			BinarySerializer bs;
			loadedData = bs.Decode(uncompressedStream, (u32)uncompressedStream->Size(), rttiOperationContext, BinarySerializerFlag::None,
								   [&outProgress](float progress) {
									   outProgress.exchange(kCompressionProgressWeight + progress * (1.0f - kCompressionProgressWeight), std::memory_order_relaxed);
								   });
		}
		else
		{
			B3D_LOG(Error, LogResources, "Cannot deserialize package resource with id '{2}' in package {0} ({1}). Data decompression failed.", mName, packagePath, id);
			return nullptr;
		}
	}

	if (loadedData == nullptr)
	{
		B3D_LOG(Error, LogResources, "Cannot deserialize package resource with id '{2}' in package {0} ({1}). Unknown deserialization error.", mName, packagePath, id);
		return nullptr;
	}

	if (!loadedData->IsDerivedFrom(Resource::GetRttiStatic()))
	{
		B3D_LOG(Error, LogResources, "Cannot deserialize package resource with id '{2}' in package {0} ({1}). Deserialized object is not a Resource type.", mName, packagePath, id);
		return nullptr;
	}

	return std::static_pointer_cast<Resource>(loadedData);
}

void Package::UnloadResource(ResourceInformation* resourceInformation)
{
	if (resourceInformation->SizeInDataStream == 0)
		B3D_LOG(Error, LogResources, "Resource with id '{2}' in package {0} ({1}) is being unloaded but it was never saved. You will not be able to reload this resource.", mName, mAssociatedPackageFilePath, resourceInformation->MetaData->Id);

	if (resourceInformation->IsLoadedResourceDirty)
		B3D_LOG(Error, LogResources, "Resource with id '{2}' in package {0} ({1}) is being unloaded but it has changes that were never saved. You will not be able to reload this resource.", mName, mAssociatedPackageFilePath, resourceInformation->MetaData->Id);

	resourceInformation->LoadedResource = nullptr;
	resourceInformation->LoadProgress.store(0.0f, std::memory_order_relaxed);
	resourceInformation->LoadState = PackageResourceLoadState::Unloaded;
	resourceInformation->LoadSignal.NotifyAll();
}

TShared<Package> Package::Create(const String& name, const UUID& id)
{
	return B3DMakeShared<Package>(name, id);
}

bool Package::SaveMetaData(const TShared<DataStream>& stream)
{
	Lock metaDataLock(mMetaDataMutex);

	// Each resource in the meta-data must have a matching resource header, and those stay as they are
	if(mResourceListChanged)
		return false;

	// Resource data stays in place, so the new meta-data must fit into the space the old meta-data occupies
	TShared<MemoryDataStream> metaDataStream = B3DMakeShared<MemoryDataStream>();
	FileEncoder metaDataEncoder(metaDataStream);
	metaDataEncoder.Encode(this);

	const u64 metaDataSize = (u64)metaDataStream->Tell();
	if(metaDataSize > mSerializedMetaDataEnd)
		return false;

	mMetaDataPaddingByteCount = mSerializedMetaDataEnd - metaDataSize;

	FileEncoder fileEncoder(stream);
	fileEncoder.Encode(this);

	return true;
}

TResult<Vector<PackageResourceChange>> Package::Save(const TShared<DataStream>& stream, const SavePackageOptions& options)
{
	using SaveResult = TResult<Vector<PackageResourceChange>>;

	Lock metaDataLock(mMetaDataMutex);

	// Package structure:
	// 1. Meta data
	// 2. Per-resource headers (uuid, offset, size, location of StreamingData bytes)
	// 3. Per-resource data

	const u32 resourceCount = (u32)mResourceInformationByUUID.size();

	Path existingPackagePath;
	FileAccessFlags existingFileAccess = FileAccessFlag::Read;
	{
		Lock lock(mPathMutex);
		existingPackagePath = mAssociatedPackageFilePath;

		// StreamingData can be read from the file during the save, see LoadAndDeserializeResource()
		if(mHoldsStreamingDataBytes)
			existingFileAccess |= FileAccessFlag::Unbuffered;
	}

	TShared<DataStream> existingPackageFileStream;
	if(!existingPackagePath.IsEmpty())
		existingPackageFileStream = FileSystem::OpenFile(existingPackagePath, existingFileAccess);

	FrameAllocatorScope frameScope;
	FrameVector<TShared<PackageResourceMetaData>> previousMetaDataPerResource(resourceCount);
	FrameVector<bool> serializeFromObjectPerResource(resourceCount);

	u32 resourceIndex = 0;
	for (auto& entryPair : mResourceInformationByUUID)
	{
		ResourceInformation* const resourceInformation = entryPair.second.get();
		previousMetaDataPerResource[resourceIndex] = resourceInformation->MetaData;

		// Always make a copy and user might be reading from the meta-data, and we cannot modify it in a thread safe way
		const TShared<PackageResourceMetaData> metaDataCopy = B3DMakeShared<PackageResourceMetaData>();
		*metaDataCopy = *resourceInformation->MetaData;

		const bool compress = options.CompressResources && !metaDataCopy->Flags.IsSet(PackageResourceFlag::DontCompress);
		metaDataCopy->CompressionType = compress ? CompressionType::Default : CompressionType::Uncompressed;

		serializeFromObjectPerResource[resourceIndex] = !metaDataCopy->Flags.IsSet(PackageResourceFlag::Folder) && resourceInformation->LoadedResource != nullptr &&
			(resourceInformation->IsLoadedResourceDirty || resourceInformation->SizeInDataStream == 0 || existingPackageFileStream == nullptr);

		resourceInformation->MetaData = metaDataCopy;

		resourceIndex++;
	}

	const u64 previousMetaDataPaddingByteCount = mMetaDataPaddingByteCount;
	mMetaDataPaddingByteCount = options.MetaDataPaddingByteCount;

	const PackageVersion previousVersion = mVersion;
	mVersion = PackageVersion::Latest;

	// The package must remain able to read from its existing file if the save fails
	const auto fnAbortSave = [this, &previousMetaDataPerResource, previousMetaDataPaddingByteCount, previousVersion](const char* errorMessage)
	{
		u32 metaDataIndex = 0;
		for (auto& entry : mResourceInformationByUUID)
			entry.second->MetaData = previousMetaDataPerResource[metaDataIndex++];

		mMetaDataPaddingByteCount = previousMetaDataPaddingByteCount;
		mVersion = previousVersion;

		return SaveResult::Fail(errorMessage);
	};

	FileEncoder fileEncoder(stream);
	fileEncoder.Encode(this);

	if(mMetaDataPaddingByteCount > 0)
		B3D_ENSURE(stream->Skip(mMetaDataPaddingByteCount) == mMetaDataPaddingByteCount);

	BinarySerializer serializer;

	const size_t dataBlockOffset = stream->Tell(); // After meta-data (plus optional padding)
	const size_t resourceHeaderSize = resourceCount * sizeof(SerializedResourceHeader);

	stream->Skip(resourceHeaderSize);

	FrameVector<SerializedResourceHeader> resourceHeaders(resourceCount);
	Vector<PackageResourceChange> resourceChanges;

	resourceIndex = 0;
	for (auto& entry : mResourceInformationByUUID)
	{
		const TShared<Resource>& loadedResource = entry.second->LoadedResource;
		const CompressionType compressionType = entry.second->MetaData->CompressionType;
		const CompressionType previousCompressionType = previousMetaDataPerResource[resourceIndex]->CompressionType;

		resourceHeaders[resourceIndex].Id = entry.first;
		resourceHeaders[resourceIndex].OffsetInDataStream = stream->Tell();

		if (entry.second->MetaData->Flags.IsSet(PackageResourceFlag::Folder))
		{
			resourceHeaders[resourceIndex].SizeInDataStream = 0;
		}
		else if (serializeFromObjectPerResource[resourceIndex])
		{
			// Serialized without its bulk data: its StreamingData hold it, as entries of their own
			RTTIOperationEngineContext encodeContext;
			if(entry.second->MetaData->Flags.IsSet(PackageResourceFlag::HasStreamingData))
				encodeContext.Flags = SerializationFlag::StreamingData;

			bool encoded;
			if (compressionType != CompressionType::Uncompressed)
			{
				TShared<MemoryDataStream> serializedResourceStream = B3DMakeShared<MemoryDataStream>();
				encoded = serializer.Encode(loadedResource.get(), serializedResourceStream, encodeContext);

				if(encoded)
				{
					serializedResourceStream->Seek(0);
					resourceHeaders[resourceIndex].SizeInDataStream = Compression::Compress(*serializedResourceStream, *stream, 0, compressionType);
				}
			}
			else
			{
				encoded = serializer.Encode(loadedResource.get(), stream, encodeContext);
				resourceHeaders[resourceIndex].SizeInDataStream = stream->Tell() - resourceHeaders[resourceIndex].OffsetInDataStream;

				// Encoded straight into the package's stream, so the reported position is where the bytes are in it
				if(encoded && encodeContext.EncodedStreamingData.has_value())
				{
					const RTTIEncodedField& encodedStreamingData = *encodeContext.EncodedStreamingData;
					resourceHeaders[resourceIndex].StreamingDataOffset = (u32)(encodedStreamingData.BitOffset / 8 - resourceHeaders[resourceIndex].OffsetInDataStream);
					resourceHeaders[resourceIndex].StreamingDataByteCount = (u32)(encodedStreamingData.BitCount / 8);
				}
			}

			if(!encoded)
			{
				B3D_LOG(Error, LogResources, "Cannot save resource with id {2} to package {0} ({1}). Failed to serialize the resource.", mName, existingPackagePath, entry.second->MetaData->Id);
				return fnAbortSave("Failed to serialize a resource.");
			}
		}
		else
		{
			if (!existingPackageFileStream || entry.second->SizeInDataStream == 0)
			{
				B3D_LOG(Error, LogResources, "Cannot save resource with id {2} to package {0} ({1}). Original data for resource cannot be found in the associated package file.", mName, existingPackagePath, entry.second->MetaData->Id);
				return fnAbortSave("Original data for a resource cannot be found.");
			}
			else
			{
				if (previousCompressionType == compressionType)
				{
					// Moves the bytes of StreamingData by a multiple of their alignment, so they stay aligned. The gap is always smaller than the alignment,
					// and the wrap-around of the subtraction doesn't change the result, as the alignment is a power of two.
					if(entry.second->StreamingDataOffset != 0)
					{
						const u64 alignment = StreamingData::GetAlignment(entry.second->StreamingDataByteCount);
						const u64 gapByteCount = (entry.second->OffsetInDataStream - stream->Tell()) % alignment;
						stream->Skip(gapByteCount);

						resourceHeaders[resourceIndex].OffsetInDataStream = stream->Tell();
						resourceHeaders[resourceIndex].StreamingDataOffset = entry.second->StreamingDataOffset;
						resourceHeaders[resourceIndex].StreamingDataByteCount = entry.second->StreamingDataByteCount;
					}

					existingPackageFileStream->Seek(entry.second->OffsetInDataStream);

					static constexpr u32 kBufferSize = 32768;
					u8* chunkBuffer = (u8*)B3DStackAllocate(kBufferSize);

					u64 remainingByteCount = entry.second->SizeInDataStream;
					while(remainingByteCount > 0)
					{
						const u64 bytesToRead = Math::Min(kBufferSize, remainingByteCount);
						const u64 readByteCount = existingPackageFileStream->Read(chunkBuffer, bytesToRead);
						B3D_ENSURE(bytesToRead == readByteCount);

						stream->Write(chunkBuffer, readByteCount);
						remainingByteCount -= bytesToRead;
					}

					B3DStackFree(chunkBuffer);

					resourceHeaders[resourceIndex].SizeInDataStream = entry.second->SizeInDataStream;
					resourceChanges.push_back(PackageResourceChange(entry.first, (i64)resourceHeaders[resourceIndex].OffsetInDataStream - (i64)entry.second->OffsetInDataStream));
				}
				else
				{
					existingPackageFileStream->Seek(entry.second->OffsetInDataStream);

					u64 uncompressedDataSize;
					TShared<DataStream> uncompressedDataStream;
					if(previousCompressionType != CompressionType::Uncompressed)
					{
						uncompressedDataStream = B3DMakeShared<MemoryDataStream>();
						if(!Compression::Decompress(*existingPackageFileStream, *uncompressedDataStream, entry.second->SizeInDataStream, previousCompressionType))
						{
							B3D_LOG(Error, LogResources, "Cannot save resource with id {2} to package {0} ({1}). Decompression failed for original resource data.", mName, existingPackagePath, entry.second->MetaData->Id);
							return fnAbortSave("Failed to decompress original resource data.");
						}

						uncompressedDataStream->Seek(0);
						uncompressedDataSize = uncompressedDataStream->Size();
					}
					else
					{
						uncompressedDataStream = existingPackageFileStream;
						uncompressedDataSize = entry.second->SizeInDataStream;
					}

					if (compressionType != CompressionType::Uncompressed)
					{
						resourceHeaders[resourceIndex].SizeInDataStream = Compression::Compress(*uncompressedDataStream, *stream, uncompressedDataSize, compressionType);
					}
					else
					{
						B3D_ASSERT(existingPackageFileStream != uncompressedDataStream && !uncompressedDataStream->IsFile()); // Must be a temporary uncompressed memory stream

						const TShared<MemoryDataStream> uncompressedMemoryDataStream = std::static_pointer_cast<MemoryDataStream>(uncompressedDataStream);
						stream->Write(uncompressedMemoryDataStream->Data(), uncompressedMemoryDataStream->Size());
						resourceHeaders[resourceIndex].SizeInDataStream = uncompressedMemoryDataStream->Size();
					}
				}
			}
		}

		resourceIndex++;
	}

	if(existingPackageFileStream != nullptr)
		existingPackageFileStream->Close();

	stream->Seek(dataBlockOffset);
	stream->Write(resourceHeaders.data(), resourceHeaders.size() * sizeof(SerializedResourceHeader));

	bool holdsStreamingDataBytes = false;
	resourceIndex = 0;
	for (auto& entry : mResourceInformationByUUID)
	{
		entry.second->OffsetInDataStream = resourceHeaders[resourceIndex].OffsetInDataStream;
		entry.second->SizeInDataStream = resourceHeaders[resourceIndex].SizeInDataStream;
		entry.second->StreamingDataOffset = resourceHeaders[resourceIndex].StreamingDataOffset;
		entry.second->StreamingDataByteCount = resourceHeaders[resourceIndex].StreamingDataByteCount;
		entry.second->IsLoadedResourceDirty = false;

		holdsStreamingDataBytes |= entry.second->StreamingDataOffset != 0;
		resourceIndex++;
	}

	{
		Lock lock(mPathMutex);
		mHoldsStreamingDataBytes = holdsStreamingDataBytes;
	}

	mSerializedMetaDataEnd = dataBlockOffset;
	mResourceListChanged = false;

	return SaveResult::Success(std::move(resourceChanges));
}

bool Package::ValidateNotTrackedByPackageManager(const char* operation) const
{
	if(!mIsTrackedByPackageManager)
		return true;

	B3D_LOG(Error, LogResources, "Cannot {0} in package {1} ({2}). The package is tracked by the package manager; change a clone of it instead (see Package::Clone()).", operation, mName, mAssociatedPackageFilePath);
	return false;
}

void Package::AssociateFileWithPackage(const Path& path)
{
	Lock lock(mPathMutex);
	mAssociatedPackageFilePath = path;
}

TShared<Package> Package::Clone() const
{
	Lock lock(mMetaDataMutex);

	TShared<Package> output = Create(mName, mId);
	output->mVersion = mVersion;
	{
		Lock pathLock(mPathMutex);
		output->mAssociatedPackageFilePath = mAssociatedPackageFilePath;
		output->mHoldsStreamingDataBytes = mHoldsStreamingDataBytes;
	}
	output->mPackageMetaData = B3DRTTIClone(mPackageMetaData, false);

	for (const auto& entry : mResourceInformationByUUID)
	{
		// We cannot clone a package with in-progress loads, so we need to wait for them to complete
		const ResourceInformation* const resourceInformation = entry.second.get();
		resourceInformation->LoadSignal.Wait(lock, [resourceInformation] { return resourceInformation->LoadState != PackageResourceLoadState::InProgress; });

		B3D_ASSERT(entry.second->LoadState != PackageResourceLoadState::InProgress);

		TUnique<ResourceInformation> resourceInformationClone = B3DMakeUnique<ResourceInformation>();
		resourceInformationClone->MetaData = B3DRTTIClone(resourceInformation->MetaData);
		resourceInformationClone->LoadState = resourceInformation->LoadState;
		resourceInformationClone->LoadProgress.store(resourceInformation->LoadProgress.load());
		resourceInformationClone->OffsetInDataStream = resourceInformation->OffsetInDataStream;
		resourceInformationClone->SizeInDataStream = resourceInformation->SizeInDataStream;
		resourceInformationClone->StreamingDataOffset = resourceInformation->StreamingDataOffset;
		resourceInformationClone->StreamingDataByteCount = resourceInformation->StreamingDataByteCount;
		resourceInformationClone->LoadedResource = resourceInformation->LoadedResource;
		resourceInformationClone->IsLoadedResourceDirty = resourceInformation->IsLoadedResourceDirty;

		output->mResourceInformationByPath[resourceInformationClone->MetaData->Path] = resourceInformationClone.get();
		output->mResourceInformationByUUID[resourceInformationClone->MetaData->Id] = std::move(resourceInformationClone);
	}

	return output;
}

void Package::CopyResourceLoadStatesFromClone(const Package& otherPackage)
{
	Lock lock(mMetaDataMutex);

	for (const auto& entry : otherPackage.mResourceInformationByUUID)
	{
		auto found = mResourceInformationByUUID.find(entry.first);
		if (found == mResourceInformationByUUID.end())
			continue;

		const TUnique<ResourceInformation>& otherResourceInfo = entry.second;
		B3D_ASSERT(otherResourceInfo != nullptr);
		B3D_ASSERT(otherResourceInfo->LoadState != PackageResourceLoadState::InProgress);

		const TUnique<ResourceInformation>& resourceInformation= found->second;
		B3D_ASSERT(resourceInformation!= nullptr);

		if (resourceInformation->LoadState != otherResourceInfo->LoadState)
		{
			if (resourceInformation->LoadState == PackageResourceLoadState::Unloaded)
			{
				B3D_ASSERT(otherResourceInfo->LoadedResource != nullptr);
				resourceInformation->LoadedResource = otherResourceInfo->LoadedResource;
			}
			else
			{
				resourceInformation->LoadedResource = nullptr;
			}

			resourceInformation->LoadState = otherResourceInfo->LoadState;
		}

		resourceInformation->LoadProgress.store(otherResourceInfo->LoadProgress.load());
	}
}

TShared<Package> Package::Load(const Path& path)
{
	const TShared<DataStream> stream = FileSystem::OpenFile(path);
	if (!stream)
		return nullptr;

	TShared<Package> package = Load(stream);
	if(package)
		package->mAssociatedPackageFilePath = path;

	return package;
}

TShared<Package> Package::Load(const TShared<DataStream>& stream)
{
	FileDecoder fileDecoder(stream);
	TShared<Package> package = B3DRTTICast<Package>(fileDecoder.Decode());
	if (package == nullptr)
		return nullptr;

	stream->Skip(package->mMetaDataPaddingByteCount);

	package->mSerializedMetaDataEnd = stream->Tell();
	const u32 resourceCount = (u32)package->mResourceInformationByUUID.size();

	Vector<SerializedResourceHeader> headers;
	switch(package->mVersion)
	{
	case PackageVersion::Initial:
		headers = ReadResourceHeaders<SerializedResourceHeaderV0>(*stream, resourceCount);
		break;
	case PackageVersion::StreamingDataLocation:
		headers = ReadResourceHeaders<SerializedResourceHeader>(*stream, resourceCount);
		break;
	default:
		B3D_LOG(Error, LogResources, "Cannot load package {0}. Its version ({1}) is newer than the latest supported version ({2}).", package->mName, (u32)package->mVersion, (u32)PackageVersion::Latest);
		return nullptr;
	}

	for (const auto& entry : headers)
	{
		auto found = package->mResourceInformationByUUID.find(entry.Id);
		B3D_ASSERT(found != package->mResourceInformationByUUID.end());

		ResourceInformation* resourceInformation = found->second.get();
		resourceInformation->OffsetInDataStream = entry.OffsetInDataStream;
		resourceInformation->SizeInDataStream = entry.SizeInDataStream;
		resourceInformation->StreamingDataOffset = entry.StreamingDataOffset;
		resourceInformation->StreamingDataByteCount = entry.StreamingDataByteCount;

		package->mHoldsStreamingDataBytes |= entry.StreamingDataOffset != 0;
	}

	return package;
}

Package::ResourceInformation* Package::GetResourceInformation(const UUID& id, bool warnIfMissing) const
{
	if(const auto found = mResourceInformationByUUID.find(id); found != mResourceInformationByUUID.end())
		return found->second.get();

	if(warnIfMissing)
	{
		B3D_LOG(Warning, LogResources, "Cannot find information about a packaged resource with UUID {0} in package {1} ({2}). The resource is not part of this package.", id, mName, mAssociatedPackageFilePath);
	}

	return nullptr;
}

Package::ResourceInformation* Package::GetResourceInformation(const Path& path, bool warnIfMissing) const
{
	if(const auto found = mResourceInformationByPath.find(path); found != mResourceInformationByPath.end())
		return found->second;

	if(warnIfMissing)
	{
		B3D_LOG(Warning, LogResources, "Cannot find information about a packaged resource with path '{0}' in package {1} ({2}). The resource is not part of this package.", path, mName, mAssociatedPackageFilePath);
	}

	return nullptr;
}

RTTIType* Package::GetRttiStatic()
{
	return PackageRTTI::Instance();
}

RTTIType* Package::GetRtti() const
{
	return GetRttiStatic();
}
