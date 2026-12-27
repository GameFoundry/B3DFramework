//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Resources/B3DPackageManager.h"
#include "Resources/B3DStreamingDataFormat.h"
#include "Threading/B3DSignal.h"
#include "Threading/B3DSignalEvent.h"
#include "Utility/B3DModule.h"

namespace b3d
{
	enum class StreamingDataLoadFlag;
	using StreamingDataLoadFlags = Flags<StreamingDataLoadFlag>;
	struct PackageReadLock;
	struct StreamingDataPackageEntry;
}

namespace b3d
{
	/** @addtogroup Resources
	 *  @{
	 */

	/** Options that may be used to customize resource load operation. */
	struct B3D_SCRIPT_EXPORT(ExportAsStruct(true), API(EngineOnly)) ResourceLoadOptions
	{
		ResourceLoadOptions(bool asynchronousLoad = true, bool loadDependencies = true, bool keepInternalReference = true)
			: AsynchronousLoad(asynchronousLoad), LoadDependencies(loadDependencies), KeepInternalReference(keepInternalReference)
		{ }

		/**
		 * If true, Load() returns right away and the resource loads in the background. Resources whose type doesn't allow asynchronous
		 * loading load synchronously regardless.
		 */
		bool AsynchronousLoad;

		/** If true, every resource the resource depends on is loaded as well, at every level. */
		bool LoadDependencies;

		/**
		 * If true, the resource system keeps an internal reference to the resource, so it stays loaded when all handles to it are
		 * released. Each Load() with this option adds one, which Resources::ReleaseInternalReference() or Resources::UnloadAllUnused()
		 * releases. Resources loaded as dependencies never get an internal reference, regardless of this option: the resources that
		 * reference them keep them loaded.
		 */
		bool KeepInternalReference;

		B3D_EXPORT static const ResourceLoadOptions kDefault;
	};

	/** Options that control resource save operation. */
	struct ResourceSaveOptions
	{
		ResourceSaveOptions(bool overwrite = true, bool compress = true, const Path& virtualPathPrefix = Path::kBlank)
			:Overwrite(overwrite), Compress(compress), VirtualPathPrefix(virtualPathPrefix)
		{ }

		bool Overwrite = true; /**< If set, save operation will overwrite any existing resource at the provided path. */
		bool Compress = true; /**< If set, compression will be used on resource data when saving. */
		/**
		 * If non-empty, this path can be used for loading the resource. (e.g. "/Game/Textures/" prefix path will allow loading of a
		 * resource named "BrickAlbedo" via "/Game/Textures/BrickAlbedo" path). 
		 */
		Path VirtualPathPrefix;
	};

	/**
	 * Manager for dealing with all engine resources. It allows you to save new resources and load existing ones.
	 *
	 * @note	Main thread only.
	 */
	class B3D_SCRIPT_EXPORT(DocumentationGroup(Resources), API(EngineOnly)) Resources : public Module<Resources>
	{
		/** Information about a loaded resource. */
		struct LoadedResourceInformation
		{
			TWeakResourceHandle<Resource> ResourceHandle;
			u32 InternalReferenceCount = 0;
			bool DependenciesLoaded = false;
			/** False until NotifyLoadCompleteAndGetEventHandle(), which a dependencies load holds back until all of its resources are loaded. */
			bool LoadReported = true;
			u64 SizeInDataStream = 0; /**< See InProgressLoadInformation::SizeInDataStream. 0 if the resource wasn't loaded from a package. */
		};

		/** Kinds of in-progress loads. A resource has at most one of each kind in progress, shared by every Load() that needs it. */
		enum class InProgressLoadType
		{
			Resource, /**< Deserializes the resource and loads its bulk data from its StreamingData. Waits for no other load. */
			Dependencies /**< Waits for the resource loads of the resource and of every resource it depends on, at every level. */
		};

		/** Information about an in-progress load. */
		struct InProgressLoadInformation
		{
			InProgressLoadInformation(InProgressLoadType type, const UUID& resourceId, HResource resourceHandle)
				: Type(type), ResourceId(resourceId), ResourceHandle(std::move(resourceHandle)), ReportLoaded(false), Finished(false)
			{ }

			InProgressLoadType Type;
			UUID ResourceId;
			HResource ResourceHandle;

			TUnique<PackageReadLock> PackageReadLock; /**< Resource loads only. Lock on the package that holds the resource. */
			Vector<SubresourceReadLock> SubresourceReadLocks; /**< Resource loads only. Locks on the packages that hold the resource's StreamingData. */
			u64 SizeInDataStream = 0; /**< Resource loads only. Size of the resource and its StreamingData in their package files, in bytes. */
			Vector<HResource> DependencyResourceHandles; /**< Dependencies loads only. Each resource it depends on, at any level, added when the walk reaches it. */

			u32 RemainingWaitCount = 0; /**< Dependencies loads only. Resource loads it waits for, plus 1 for its own walk. */
			u32 InternalReferenceCount = 0; /**< Internal references to add to the resource when this load finishes. */
			u8 ReportLoaded : 1; /**< Resource loads only. A Load() without dependencies needs the resource, so this reports it loaded once deserialized. */
			u8 Finished : 1; /**< Dependencies loads only. Set once TryFinalizeDependenciesLoad() starts finishing this load. */
			SignalEvent LoadingEvent; /**< Signaled once the load is finished. */
		};

		/** Flags for StartResourceLoad() and StartDependenciesLoad(). */
		enum class LoadStartFlag
		{
			None = 0,
			/** Deserializes on a worker thread, if the resource's type allows asynchronous loading. A dependencies load also finds the dependencies on a worker thread. */
			Asynchronous = 1 << 0,
			/** Reports the resource loaded when its resource load finishes, or right away if it already has. Resource loads only. */
			ReportLoaded = 1 << 1,
			/** Adds an internal reference to the resource when the load finishes, or right away if it already has. */
			KeepInternalReference = 1 << 2
		};

		using LoadStartFlags = Flags<LoadStartFlag>;

	public:
		B3D_EXPORT Resources();
		B3D_EXPORT ~Resources();

		/**
		 * Loads a resource at the specified path. Resources are searched in all currently loaded packages within the PackageManager,
		 * as well as any in-memory resources registered with the Resources manager.
		 *
		 * @param resourcePath			Path to the resource. This may be a virtual or physical path. e.g.:
		 *									Virtual path: '/game/textures/path/to/resource'
		 *									Physical path: 'D:/path/to/package.b3d/path/to/resource'
		 * @param loadOptions			Options to control the loading process.
		 * @return						Handle to the resource. Note if performing async loading this method will return immediately, but
		 *								the resource may not yet be loaded. Returns null if resource cannot be loaded, and logs why it failed.
		 */
		B3D_SCRIPT_EXPORT(InteropOnly(true))
		B3D_EXPORT HResource Load(const Path& resourcePath, const ResourceLoadOptions& loadOptions);

		/**
		 * Loads a resource with the specified ID. Resources are searched in all currently loaded packages within the PackageManager,
		 * as well as any in-memory resources registered with the Resources manager.
		 *
		 * @param resourceId			ID of the resource.
		 * @param loadOptions			Options to control the loading process.
		 * @return						Handle to the resource. Note if performing async loading this method will return immediately, but
		 *								the resource may not yet be loaded. Returns null if resource cannot be loaded, and logs why it failed.
		 */
		B3D_SCRIPT_EXPORT(InteropOnly(true))
		B3D_EXPORT HResource Load(const UUID& resourceId, const ResourceLoadOptions& loadOptions);

		/** @copydoc Load(const Path&, const ResourceLoadOptions&) */
		template <class T>
		TResourceHandle<T> Load(const Path& resourcePath, const ResourceLoadOptions& loadOptions)
		{
			return B3DStaticResourceCast<T>(Load(resourcePath, loadOptions));
		}

		/** @copydoc Load(const UUID&, const ResourceLoadOptions&) */
		template <class T>
		TResourceHandle<T> Load(const UUID& resourceId, const ResourceLoadOptions& loadOptions)
		{
			return B3DStaticResourceCast<T>(Load(resourceId, loadOptions));
		}

		/**
		 * Checks if the resource at the provided path exists. 
		 *
		 * @param resourcePath			Path to the resource. This may be a virtual or physical path. e.g.:
		 *									Virtual path: '/game/textures/path/to/resource'
		 *									Physical path: 'D:/path/to/package.b3d/path/to/resource'
		 * @return						True if the resource can be located, false otherwise.
		 */
		B3D_SCRIPT_EXPORT()
		B3D_EXPORT bool Exists(const Path& resourcePath) const;

		/**
		 * Checks if the resource with the provided ID exists. 
		 *
		 * @param resourceId			ID of the resource.
		 * @return						True if the resource can be located, false otherwise.
		 */
		B3D_SCRIPT_EXPORT()
		B3D_EXPORT bool Exists(const UUID& resourceId) const;

		/**
		 * Releases an internal reference to the resource held by the resources system. This allows the resource to be
		 * unloaded when it goes out of scope, if the resource was loaded with @p KeepInternalReference option.
		 *
		 * Alternatively you can also skip manually calling ReleaseInternalReference() and call UnloadAllUnused() which will unload all
		 * resources that do not have any external references, but you lose the fine grained control of what will be
		 * unloaded.
		 */
		B3D_SCRIPT_EXPORT()
		void ReleaseInternalReference(const HResource& resource) { ReleaseInternalReference((ResourceHandle&)resource); }

		/** @copydoc ReleaseInternalReference(const HResource&) */
		B3D_EXPORT void ReleaseInternalReference(ResourceHandle& resource);

		/**
		 * Finds all resources that aren't being referenced outside of the resources system and unloads them.
		 *
		 * @note	Main thread only. See reason why in Resource::Destroy().
		 *
		 * @see		ReleaseInternalReference(const HResource&)
		 */
		B3D_SCRIPT_EXPORT()
		B3D_EXPORT void UnloadAllUnused();

		/**
		 * Forces unload of all resources, whether they are being used or not.
		 *
		 * @note	Main thread only. See reason why in Resource::Destroy().
		 */
		B3D_SCRIPT_EXPORT()
		B3D_EXPORT void UnloadAll();

		/**
		 * Saves a resource into its own package. The package will be created in @p folder, with @p name as the package name. There will
		 * be a single resource in the package, also named @p name. A resource that implements IStreamable also gets its StreamingData
		 * stored in the package, as its subresources, keeping the IDs of its StreamingData in registered packages (see
		 * IStreamable::CreateStreamingData()). Can be called on any thread.
		 *
		 * @param	resource		Resource to save.
		 * @param	folder			Absolute path to a folder in which to create the package.
		 * @param	name			Name of the package to create, as well as the name of the resource within the package.
		 * @param	saveOptions		Options to control the save operation.
		 * @return					True if the package was saved, false if it wasn't. The failure is logged.
		 */
		//B3D_SCRIPT_EXPORT()
		B3D_EXPORT bool SaveAsSinglePackage(const HResource& resource, const Path& folder, const String& name, const ResourceSaveOptions& saveOptions = ResourceSaveOptions());

		/**
		 * Checks is the resource with the specified UUID loaded.
		 *
		 * @param[in]	uuid			UUID of the resource to check.
		 * @param[in]	checkInProgress	Should this method also check resources that are in progress of being
		 *								asynchronously loaded.
		 * @return						True if loaded or loading in progress, false otherwise.
		 */
		B3D_SCRIPT_EXPORT()
		B3D_EXPORT bool IsLoaded(const UUID& uuid, bool checkInProgress = true);

		/**
		 * Returns the loading progress of a resource that's being loaded, and of the dependencies being loaded with it. This is the share of
		 * their bytes that belongs to resources that finished loading, so it doesn't change while a single resource loads.
		 *
		 * @param	resource	Resource whose load progress to check.
		 * @return				Load progress in range [0, 1].
		 */
		B3D_SCRIPT_EXPORT()
		B3D_EXPORT float GetLoadProgress(const HResource& resource);

		/**
		 * Called when the resource has been successfully loaded.
		 *
		 * @note
		 * It is undefined from which thread this will get called from. Most definitely not the main thread if resource was
		 * being loaded asynchronously.
		 */
		B3D_SCRIPT_EXPORT()
		Event<void(B3D_NO_RREF const HResource&)> OnResourceLoaded;

		/**
		 * Called when the resource has been destroyed. Provides UUID of the destroyed resource.
		 *
		 * @note	It is undefined from which thread this will get called from.
		 */
		B3D_SCRIPT_EXPORT()
		Event<void(const UUID&)> OnResourceDestroyed;

		/**
		 * Called when the internal resource the handle is pointing to has changed.
		 *
		 * @note	Always called on the main thread, see StrongResourceHandle::ReplaceResource().
		 */
		B3D_SCRIPT_EXPORT()
		Event<void(B3D_NO_RREF const HResource&)> OnResourceModified;

	public: // ***** INTERNAL ******
		/** @name Internal
		 *  @{
		 */

		/**
		 * Creates a new resource handle from a resource pointer.
		 *
		 * @note	Internal method used primarily be resource factory methods.
		 */
		B3D_EXPORT HResource CreateResourceHandle(const TShared<Resource>& resource);

		/**
		 * Creates a new resource handle from a resource pointer, with a user defined UUID.
		 *
		 * @note	Internal method used primarily be resource factory methods.
		 */
		B3D_EXPORT HResource CreateResourceHandle(const TShared<Resource>& resource, const UUID& resourceId);

		/** Returns an existing handle for the specified UUID if one exists, or creates a new one. */
		B3D_EXPORT HResource GetOrCreateResourceHandle(const UUID& resourceId);

		/** Triggered when the last resource handle for a particular resource goes out of scope. */
		B3D_EXPORT void DestroyHandleData(ResourceHandleData& handleData);

		/**
		 * Sets the formats, other than the generic one, in which loads can use StreamingData. Most preferred first. A load uses the generic
		 * format for the parts of a resource that have no data in any of them. Not thread safe: call it while no resource is loading.
		 */
		B3D_EXPORT void SetSupportedStreamingDataFormats(Vector<StreamingDataFormat> formats);

		/** Returns the formats set with SetSupportedStreamingDataFormats(). */
		const Vector<StreamingDataFormat>& GetSupportedStreamingDataFormats() const { return mSupportedStreamingDataFormats; }

		/** @} */
	private:
		friend class ResourceHandle;
		friend struct ResourceHandleData;

		/**
		 * Returns the size of a resource and the StreamingData that a load of it uses in their package files, in bytes. 0 if no registered package
		 * holds the resource. Takes no package lock.
		 */
		u64 CalculateLoadSizeInDataStream(const UUID& resourceId) const;

		/**
		 * Picks the StreamingData that a load uses.
		 *
		 * @param	entries	StreamingData of one resource and data version. Those with the same name hold the same part.
		 * @return			For each part, the StreamingData in the most preferred supported format. Parts only in unsupported formats are left out.
		 */
		Vector<StreamingDataPackageEntry> SelectStreamingDataToLoad(Vector<StreamingDataPackageEntry> entries) const;

		/**
		 * Loads the resource from the package locked by @p packageReadLock: starts its resource load (see StartResourceLoad()), or with
		 * dependencies its dependencies load (see StartDependenciesLoad()), and waits for it if the load is synchronous.
		 *
		 * This is an internal method to be shared by public Load() overloads.
		 */
		HResource LoadFromPackage(TUnique<PackageReadLock> packageReadLock, const UUID& resourceId, const ResourceLoadOptions& loadOptions);

		/**
		 * Starts the resource load of @p resourceId from the package locked by @p packageReadLock: deserializes the resource and loads its
		 * bulk data (see TryLoadStreamingData()). If the resource load is in progress, joins it instead, and if the resource is loaded, starts
		 * nothing. Unlike Load(), never loads the resource's dependencies, and returns the resource load to wait for instead of a handle.
		 *
		 * If @p waitingLoad isn't null and the resource load is in progress, @p waitingLoad waits for it. Returns the resource load, or null
		 * if the resource is loaded or the package doesn't contain it.
		 */
		TShared<InProgressLoadInformation> StartResourceLoad(TUnique<PackageReadLock> packageReadLock, const UUID& resourceId,
			LoadStartFlags flags, const TShared<InProgressLoadInformation>& waitingLoad);

		/**
		 * Starts the dependencies load of @p resourceId from the package locked by @p packageReadLock: starts the resource loads of the
		 * resource and of every resource it depends on, at every level, and reports all of them loaded once all of them are loaded. If the
		 * resource has a dependencies load in progress, joins it instead, and if it's loaded with its dependencies, starts nothing.
		 * LoadStartFlag::ReportLoaded isn't accepted: a dependencies load always reports its resources loaded.
		 *
		 * Returns the dependencies load, or null if the resource is already loaded with its dependencies or the package doesn't contain it.
		 */
		TShared<InProgressLoadInformation> StartDependenciesLoad(TUnique<PackageReadLock> packageReadLock, const UUID& resourceId,
			LoadStartFlags flags);

		/**
		 * Notifies the handle of the loaded resource that its load is complete, unless that was already done, so ResourceHandle::IsLoaded()
		 * and ResourceHandle::BlockUntilLoaded() see it. Returns the handle for the caller to raise OnResourceLoaded with once it releases
		 * mLoadedResourceMutex, or null if this call didn't notify it. Caller must hold mLoadedResourceMutex.
		 */
		HResource NotifyLoadCompleteAndGetEventHandle(LoadedResourceInformation& loadedResourceInformation);

		/**
		 * Blocks until no destroy of @p resourceId is pending or in progress (see Destroy()). @p lock holds mLoadedResourceMutex, and is
		 * released while waiting.
		 */
		void WaitForDestroy(Lock& lock, const UUID& resourceId);

		/**
		 * Loads the bulk data of @p resource if it implements IStreamable, and blocks until it is loaded (see IStreamable::LoadStreamingData()).
		 * The packages that hold the bulk data stay locked for reading until @p resourceLoad finishes.
		 *
		 * @param	resourceLoad	Resource load that deserialized the resource, and that holds the lock on its package.
		 * @param	resource		Deserialized resource.
		 * @param	metaData		Package entry of the resource.
		 * @param	flags			Options to pass to the resource.
		 * @return					False if the resource can't be used because its bulk data failed to load, which is logged. A resource whose
		 *							StreamingData are missing can be used, and only logs an error.
		 */
		bool TryLoadStreamingData(InProgressLoadInformation& resourceLoad, Resource& resource, const PackageResourceMetaData& metaData,
			StreamingDataLoadFlags flags);

		/**
		 * Finishes @p resourceLoad. From then on the resource counts as loaded, or its load as failed, and nothing waits for the load anymore.
		 * Must be called once for each resource load.
		 *
		 * @param	resourceLoad	Resource load to finish.
		 * @param	resource		Loaded resource, or null if the load failed.
		 */
		void FinalizeResourceLoad(const TShared<InProgressLoadInformation>& resourceLoad, TShared<Resource> resource);

		/**
		 * Finishes @p dependenciesLoad once it has started every resource load and all of them have finished: records that the resource is
		 * loaded with its dependencies, notifies the handles of the resource and of every resource in its set, raises their
		 * OnResourceLoaded, and signals its LoadingEvent.
		 */
		void TryFinalizeDependenciesLoad(const TShared<InProgressLoadInformation>& dependenciesLoad);

		/**	Destroys a resource, freeing its memory. */
		void Destroy(ResourceHandleData& handleData);

		/**
		 * Returns the resource if it is loaded by the resource system, including one whose handle isn't notified yet because the rest of its
		 * dependencies load is still loading, and null otherwise. Doesn't return a handle because this is used while holding a write lock on a
		 * package, and releasing the last handle destroys the resource, which needs a read lock on that same package.
		 */
		TShared<Resource> FindLoadedResource(const UUID& resourceId) const;

		/** Forwards the change to all resources in the package that are loaded by the resource system, see Resource::OnPackageFileWillChange(). */
		void NotifyPackageFileWillChange(const Package& package, const Path& filePath);

		/** Forwards the change to all resources in the package that are loaded by the resource system, see Resource::OnPackageFileDidChange(). */
		void NotifyPackageFileDidChange(const PackageFileChange& change);

	private:
		HEvent mPackageFileWillChangeConnection;
		HEvent mPackageFileDidChangeConnection;

		mutable Mutex mLoadedResourceMutex;
		Mutex mResourceHandleMutex;
		Signal mDestroyCompletedCondition;

		UnorderedMap<UUID, ResourceHandleData*> mHandles;
		UnorderedMap<UUID, TUnique<LoadedResourceInformation>> mLoadedResourceInformation;
		UnorderedMap<UUID, TShared<InProgressLoadInformation>> mInProgressResourceLoads; /**< Resource loads, by resource ID. */
		UnorderedMap<UUID, TShared<InProgressLoadInformation>> mInProgressDependencyLoads; /**< Dependencies loads, by resource ID. */
		UnorderedMap<UUID, TInlineArray<TShared<InProgressLoadInformation>, 4>> mDependantResourceLoads; /**< Dependencies loads waiting for each resource load. */
		UnorderedSet<UUID> mInProgressDestroys;

		Vector<StreamingDataFormat> mSupportedStreamingDataFormats; /**< Most preferred first, without the generic format. */
	};

	/** Provides easier access to Resources manager. */
	B3D_EXPORT Resources& GetResources();

	/** @} */
} // namespace b3d
