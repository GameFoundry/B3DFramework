---
title: Resource packages
---

Packages are container files that store one or more resources in an efficient, compressed format. They are the primary way to distribute and organize game assets.

> **Note:** Packages and @b3d::PackageManager are low-level concepts that are typically managed automatically by the engine. For most use cases, you should use the higher-level @b3d::Resources API to load resources without needing to manage packages directly. This manual is useful if you need fine-grained control over package loading or are building tools that work with the package system.

# What are packages?
A **package** is a single file (with `.b3d` extension) that can contain multiple resources along with their metadata. Packages provide several benefits:

- **Organization**: Group related resources together
- **Performance**: Resources in packages load faster than individual files
- **Compression**: Packages can compress resources to reduce disk space
- **Distribution**: Easier to distribute game assets as fewer, larger files

# Package paths
Resources in packages can be accessed using two types of paths:

## Physical paths
A physical path is the actual file system path to the package and resource:
```
D:/MyGame/Assets/Textures.b3d/BrickAlbedo
```

This consists of:
- Package path: `D:/MyGame/Assets/Textures.b3d`
- Resource path within package: `BrickAlbedo`

## Virtual paths
A virtual path is a logical path that maps to a physical location:
```
/Game/Textures/BrickAlbedo
```

Virtual paths are more flexible - you can move packages to different locations without breaking references, as long as you maintain the same virtual path mapping.

# The PackageManager
The @b3d::PackageManager module (accessible via @b3d::GetPackageManager()) handles all package operations. It manages package loading, saving, and provides the mapping between virtual and physical paths.

## Loading packages
Before you can load resources from a package, you must load the package itself using @b3d::PackageManager::LoadOrGetPackage:

~~~~~~~~~~~~~{.cpp}
// Load a package from disk
auto packageLock = GetPackageManager().LoadOrGetPackage("D:/MyGame/Assets/Textures.b3d");

if (packageLock != nullptr)
{
	// Package loaded successfully
	// The packageLock keeps the package loaded
}
~~~~~~~~~~~~~

> The returned @b3d::PackageReadLock must be kept alive as long as you're accessing the package. When it goes out of scope, the package may be unloaded if no other locks exist.

### Virtual path prefix
When loading a package, you can specify a virtual path prefix that will be used for all resources in the package:

~~~~~~~~~~~~~{.cpp}
// Load package with virtual path prefix
auto packageLock = GetPackageManager().LoadOrGetPackage(
	"D:/MyGame/Assets/Textures.b3d",
	"/Game/Textures/"  // Virtual path prefix
);

// Now resources can be loaded using virtual paths
HTexture texture = GetResources().Load<Texture>("/Game/Textures/BrickAlbedo");
~~~~~~~~~~~~~

### Loading multiple packages
You can load all packages in a folder using @b3d::PackageManager::LoadPackages:

~~~~~~~~~~~~~{.cpp}
// Load all packages in the Assets folder and its subfolders
GetPackageManager().LoadPackages(
	"D:/MyGame/Assets/",          // Folder path
	true,                          // Recursive (search subfolders)
	"/Game/",                      // Virtual path prefix
	true                           // Add subfolder names to virtual path
);

// With addSubFoldersToVirtualPath = true:
// - D:/MyGame/Assets/Textures.b3d -> /Game/Textures/
// - D:/MyGame/Assets/Audio.b3d -> /Game/Audio/
~~~~~~~~~~~~~

## Unloading packages
Packages can be unloaded using @b3d::PackageManager::UnloadPackage:

~~~~~~~~~~~~~{.cpp}
GetPackageManager().UnloadPackage("D:/MyGame/Assets/Textures.b3d");
~~~~~~~~~~~~~

> Be careful when unloading packages - any resources loaded from that package will become invalid. Make sure all resources are unloaded first, or that no code is holding references to them.

# Saving packages
The @b3d::PackageManager provides advanced control over package saving. While @b3d::Resources::SaveAsSinglePackage is convenient for single resources, @b3d::PackageManager::SavePackage allows you to create packages with multiple resources.

## Creating multi-resource packages
To create a package with multiple resources, you need to work with the @b3d::Package class directly:

~~~~~~~~~~~~~{.cpp}
// Create a new package
TShared<Package> package = B3DMakeShared<Package>();

// Add resources to the package
package->AddResource("BrickAlbedo", brickAlbedoTexture);
package->AddResource("BrickNormal", brickNormalTexture);
package->AddResource("BrickRoughness", brickRoughnessTexture);

// Save the package
PackageManagerSavePackageOptions saveOptions;
saveOptions.Overwrite = true;
saveOptions.Compress = true;
saveOptions.VirtualPathPrefix = "/Game/Textures/Brick/";

auto writeLock = GetPackageManager().SavePackage(
	package,
	"D:/MyGame/Assets/BrickTextures.b3d",
	saveOptions
);
~~~~~~~~~~~~~

All three textures can now be loaded using their virtual paths:
- `/Game/Textures/Brick/BrickAlbedo`
- `/Game/Textures/Brick/BrickNormal`
- `/Game/Textures/Brick/BrickRoughness`

## Save options
@b3d::PackageManagerSavePackageOptions provides control over the save operation:

~~~~~~~~~~~~~{.cpp}
PackageManagerSavePackageOptions saveOptions;
saveOptions.Overwrite = true;                    // Overwrite existing package
saveOptions.Compress = true;                      // Use compression
saveOptions.CopyLoadStatesOnOverwrite = false;   // Preserve load states when overwriting
saveOptions.VirtualPathPrefix = "/Game/Assets/"; // Virtual path for resources
saveOptions.MetaDataPaddingByteCount = 1024;     // Reserve space for metadata updates
~~~~~~~~~~~~~

The **MetaDataPaddingByteCount** is useful for packages you expect to update frequently - it reserves extra space so you can update package metadata without rewriting the entire package.

# Package locking
Package operations use a locking mechanism to ensure thread safety. There are two types of locks:

## Read locks
A **read lock** (@b3d::PackageReadLock) allows reading from a package while preventing writes. Multiple read locks can exist simultaneously:

~~~~~~~~~~~~~{.cpp}
AcquirePackageReadLockOptions options;
options.LoadIfMissing = true;              // Load package if not loaded
options.BlockUntilAcquired = true;         // Wait if write lock exists
options.VirtualPathPrefix = "/Game/";      // Virtual path prefix

TUnique<PackageReadLock> readLock;
AcquirePackageLockResult result = GetPackageManager().AcquireReadLock(
	"D:/MyGame/Assets/Textures.b3d",
	options,
	readLock
);

if (result == AcquirePackageLockResult::Acquired)
{
	// Can now read from the package
	const TShared<Package>& package = readLock->GetPackage();
}
~~~~~~~~~~~~~

To lock the package that holds a resource, provide the UUID of the resource instead of a path. The package must already be loaded:

~~~~~~~~~~~~~{.cpp}
AcquirePackageLockResult result = GetPackageManager().AcquireReadLock(
	brickAlbedoTexture.GetId(),
	AcquirePackageReadLockOptions(),
	readLock
);
~~~~~~~~~~~~~

## Write locks
A **write lock** (@b3d::PackageWriteLock) allows modifying a package. Only one write lock can exist, and no read locks can exist while it's held:

~~~~~~~~~~~~~{.cpp}
AcquirePackageWriteLockOptions options;
options.AllowCreateNew = false;      // Fail if package doesn't exist
options.BlockUntilAcquired = true;   // Wait for existing locks

TUnique<PackageWriteLock> writeLock;
AcquirePackageLockResult result = GetPackageManager().AcquireWriteLock(
	"D:/MyGame/Assets/Textures.b3d",
	options,
	writeLock
);

if (result == AcquirePackageLockResult::Acquired)
{
	// Can now modify the package
	const TShared<Package>& package = writeLock->GetPackage();
}
~~~~~~~~~~~~~

# Updating packages
Packages can be updated in place without creating a new file:

## Updating package metadata
If you need to update package metadata (like resource information) without changing the actual resource data, use @b3d::PackageManager::SavePackageMetaData:

~~~~~~~~~~~~~{.cpp}
TUnique<PackageWriteLock> writeLock;
GetPackageManager().AcquireWriteLock("D:/MyGame/Assets/Textures.b3d", options, writeLock);

// Modify package metadata...

// Save just the metadata (fast operation)
if (!GetPackageManager().SavePackageMetaData(*writeLock))
{
	// Failed - metadata doesn't fit in reserved space
	// Need to perform full save instead
}
~~~~~~~~~~~~~

This is much faster than saving the entire package, but only works if the metadata fits in the space reserved by **MetaDataPaddingByteCount**.

## Changing package paths
You can change where a package is stored or how it's accessed:

~~~~~~~~~~~~~{.cpp}
// Move package to new physical location
GetPackageManager().ChangePhysicalPackagePath(*writeLock, "D:/NewLocation/Textures.b3d");

// Change virtual path prefix
GetPackageManager().ChangeVirtualPackagePath(*writeLock, "/NewGame/Textures/");
~~~~~~~~~~~~~

# Path resolution
The PackageManager provides utilities for resolving between physical and virtual paths:

~~~~~~~~~~~~~{.cpp}
// Resolve virtual path to physical package path
TOptional<ResourcePackagePath> packagePath =
	GetPackageManager().TryResolveVirtualResourcePath("/Game/Textures/BrickAlbedo");

if (packagePath)
{
	B3D_LOG(Info, LogGeneric, "Package: {0}", packagePath->PhysicalPackagePath);
	B3D_LOG(Info, LogGeneric, "Resource: {0}", packagePath->ResourcePathWithinPackage);
}

// Resolve physical path to package components
packagePath = GetPackageManager().TryResolvePhysicalResourcePath(
	"D:/MyGame/Assets/Textures.b3d/BrickAlbedo"
);

// Find package containing a specific resource
TOptional<Path> packagePath2 = GetPackageManager().TryGetPackagePathForResource(resourceId);
~~~~~~~~~~~~~

# Resource metadata
Each resource in a package has associated metadata that can be retrieved without loading the resource. The package manager keeps the metadata of the resources in registered packages, so @b3d::PackageManager::GetResourceMetaData reads no package and takes no package lock:

~~~~~~~~~~~~~{.cpp}
// Get resource metadata
UUID resourceId = texture.GetId();
TShared<const PackageResourceMetaData> metadata =
	GetPackageManager().GetResourceMetaData(resourceId);

if (metadata)
{
	// Access metadata information
	// (Specific metadata fields depend on resource type)
}
~~~~~~~~~~~~~

# Subresources
A resource can be added to a package as a subresource of another resource, its parent. The parent is identified by its UUID and can be stored in a different package. A subresource also belongs to one data version of its parent: the @b3d::PackageResourceMetaData::DataVersion of the parent's entry, which changes whenever the package is given a new or changed object for the parent. The subresource's metadata stores both, as @b3d::PackageResourceMetaData::ParentId and @b3d::PackageResourceMetaData::ParentDataVersion, which are empty for other resources.

~~~~~~~~~~~~~{.cpp}
// Add a resource as a subresource of the texture, which brickAlbedoPackage holds
UUID textureDataVersion = brickAlbedoPackage->GetResourceMetaData(brickAlbedoTexture.GetId())->DataVersion;
package->AddResource("BrickAlbedo/Mip0", mipData, brickAlbedoTexture.GetId(), textureDataVersion);
~~~~~~~~~~~~~

Subresources are not dependencies of their parent, and being a subresource doesn't make loading the parent load it, unless it is one of the parent's @b3d::StreamingData (see below). Otherwise they are loaded by their own UUID or path, like any other resource. Removing the parent from a package doesn't remove its subresources either.

@b3d::PackageManager::CreateSubresourceIdList returns the subresources of a parent across all registered packages:

~~~~~~~~~~~~~{.cpp}
Vector<UUID> subresourceIds = GetPackageManager().CreateSubresourceIdList(brickAlbedoTexture.GetId());
for (const UUID& subresourceId : subresourceIds)
{
	TOptional<Path> packagePath = GetPackageManager().TryGetPackagePathForResource(subresourceId);
	if (packagePath)
		B3D_LOG(Info, LogGeneric, "Subresource {0} is in package {1}", subresourceId, *packagePath);
}
~~~~~~~~~~~~~

A package can be saved, moved or unloaded between those two calls. To read the subresources, use @b3d::PackageManager::AcquireSubresourceReadLocks instead. It finds them and locks their packages for reading in one step, and returns only those that belong to the data version of the parent's entry:

~~~~~~~~~~~~~{.cpp}
TUnique<PackageReadLock> parentReadLock = GetPackageManager().LoadOrGetPackage("D:/MyGame/Assets/BrickAlbedo.b3d");
if (parentReadLock != nullptr)
{
	for (const SubresourceReadLock& subresourceReadLock : GetPackageManager().AcquireSubresourceReadLocks(*parentReadLock, brickAlbedoTexture.GetId()))
	{
		// The package can't change until its lock goes out of scope
		const TShared<Package>& package = subresourceReadLock.PackageReadLock->GetPackage();
		B3D_LOG(Info, LogGeneric, "Subresource {0} is in package {1}", subresourceReadLock.MetaData->Path, package->GetPackageName());
	}
}
~~~~~~~~~~~~~

# Streaming data
A resource can store its bulk data, such as the pixels of a texture or the vertices and indices of a mesh, outside of itself, in @b3d::StreamingData resources. Such a resource implements @b3d::IStreamable, as @b3d::Texture and @b3d::Mesh do. A package marks its entry with @b3d::PackageResourceFlag::HasStreamingData and saves it without its bulk data. Its @b3d::StreamingData are stored as its subresources, in the same package or in others, each belonging to the data version of the resource it was created from. The package entry of each holds its @b3d::StreamingMetaData, which describes the part of the data it holds and the @b3d::StreamingDataFormat its bytes are in.

@b3d::StreamingData::CreatePackageEntryList returns the package entry of each @b3d::StreamingData of a resource in registered packages, without reading or locking those packages: its ID, its name, its meta-data, and the data version of the resource it belongs to.

To store a streamable resource in a package yourself:
 - add the resource to its package;
 - call @b3d::IStreamable::CreateStreamingData, which creates the @b3d::StreamingData from the resource's current data. Pass the resource's current @b3d::StreamingData, so the new ones that replace them keep their IDs;
 - add them with @b3d::StreamingData::AddToPackages, as subresources of the resource that belong to the data version of the resource's entry, to the package of your choice. The package must be registered with the package manager whenever the resource is loaded;
 - remove old @b3d::StreamingData that weren't replaced, if there are any.

~~~~~~~~~~~~~{.cpp}
package->AddResource("Brick", resource);

IStreamable* streamable = resource->AsInterface<IStreamable>();
Vector<StreamingDataPackageEntry> previousStreamingData = StreamingData::CreatePackageEntryList(resource.GetId());
Vector<TShared<StreamingData>> streamingData = streamable->CreateStreamingData(previousStreamingData);

StreamingData::AddToPackages(*package, resource.GetId(), streamingData, *package, Path("Brick.StreamingData"));
~~~~~~~~~~~~~

@b3d::Resources::SaveAsSinglePackage does all of this for you, storing the @b3d::StreamingData in the same package.

When @b3d::Resources loads a resource whose package entry has the flag, it also finds the resource's @b3d::StreamingData of the entry's data version in registered packages, whether or not dependencies are loaded. If a part of the resource is stored in several formats, under the same name, it uses the one the device prefers of those it supports (see @b3d::Resources::SetSupportedStreamingDataFormats), or else the generic one. It doesn't load them as resources. Instead it calls @b3d::IStreamable::LoadStreamingData with a @b3d::StreamingDataSource for each it uses, which holds its meta-data and where its package file stores its bytes, and the resource reads those bytes from the file. The load finishes once the operation that method returns completes, and the packages stay locked for reading until then. If the operation fails, for example because the bytes can't be read, the load fails too, and the resource's handle remains without a resource.

A resource whose entry doesn't have the flag holds its bulk data itself. @b3d::IStreamable::LoadStreamingData is then called without any sources.

To implement the method in your own resource, read the bytes with @b3d::StreamingData::TryReadSourceBytes, which blocks until all of them are read:

~~~~~~~~~~~~~{.cpp}
TAsyncOp<Result> MyResource::LoadStreamingData(TArrayView<const StreamingDataSource> sources, StreamingDataLoadFlags flags)
{
	bool areAllSourcesRead = true;

	Vector<TShared<MemoryDataStream>> sourceBytes = StreamingData::TryReadSourceBytes(sources);
	for (u64 sourceIndex = 0; sourceIndex < sources.Size(); ++sourceIndex)
	{
		if (sourceBytes[sourceIndex] == nullptr)
		{
			areAllSourcesRead = false;
			continue;
		}

		// The meta-data describes which part of the resource the bytes are
		const MyStreamingMetaData* metaData = sources[sourceIndex].PackageEntry.MetaData->As<MyStreamingMetaData>();
		AssignPart(metaData->PartIndex, sourceBytes[sourceIndex]);
	}

	TAsyncOp<Result> loadOperation;
	loadOperation.CompleteOperation(areAllSourcesRead ? Result::Success() : Result::Fail("Not all parts could be read."));
	return loadOperation;
}
~~~~~~~~~~~~~

A package stores the bytes of each @b3d::StreamingData uncompressed and aligned in its file, as returned by @b3d::StreamingData::GetAlignment. @b3d::Package::TryGetStreamingDataLocation returns the file, offset and size of those bytes, which is how loads find them. The location is valid while you hold a read lock on the package, and there is none for a @b3d::StreamingData changed or added since the package was last saved:

~~~~~~~~~~~~~{.cpp}
TUnique<PackageReadLock> readLock;
if (GetPackageManager().AcquireReadLock(packagePath, AcquirePackageReadLockOptions(), readLock) == AcquirePackageLockResult::Acquired)
{
	TOptional<StreamingDataLocation> location = readLock->GetPackage()->TryGetStreamingDataLocation(streamingDataId);
	if (location)
		B3D_LOG(Info, LogGeneric, "{0} bytes at offset {1} of {2}", location->ByteCount, location->Offset, location->FilePath);
}
~~~~~~~~~~~~~

Packages serialize a resource whose entry has @b3d::PackageResourceFlag::HasStreamingData with @b3d::SerializationFlag::StreamingData set on the @b3d::RTTIOperationContext, which tells it to leave its bulk data out. Other code that serializes a streamable resource and stores its @b3d::StreamingData itself sets the same flag. Serialized without the flag, the resource holds its bulk data itself.
