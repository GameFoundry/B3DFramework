//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Testing/B3DTestSuite.h"
#include "FileSystem/B3DPath.h"

namespace b3d
{
	class ImporterTestSuite : public TestSuite
	{
	public:
		ImporterTestSuite();

	protected:
		void StartUp() override;

	private:
		void TestPngImport_Default();
		void TestPngImport_WithMips();
		void TestPngImport_BC3();
		void TestGpuCompress_Psnr();
		void TestGpuCompress_BC6H_Psnr();
		void TestGpuCompress_Perf();
		void TestGpuMipmaps_BoxFilter();

		void TestOggImport_Default();
		void TestOggImport_KeepCompressed();
		void TestFlacImport_Default();
		void TestAudioClipSerialization();
		/** Verifies saving over a package a loaded clip streams from replaces the package, and that failures reach the caller. */
		void TestAudioClipOverwriteWhileStreaming();
		/** Checks that a clip loaded from a package can be saved again in any read mode, by reading its data from the package file, and that it fails gracefully once the file no longer contains the data. */
		void TestAudioClipResaveFromPackage();

		/** Checks that a clip deserialized from one package can be saved into a new package and leaves the source package file free. */
		void TestAudioClipCopyToNewPackage();

		/**
		 * Checks that a loaded clip stays usable, and keeps track of its data, as its package file gets written to, moved, replaced and removed. The
		 * package also holds StreamingData.
		 */
		void TestAudioClipFollowsPackageFile();
		/** Verifies a failed package save leaves the package able to read from its existing file. */
		void TestPackageFailedSaveKeepsState();
		void TestPackageSaveReportsCopiedResources();
		void TestPackageMoveReservesDestination();
		void TestPackageWriteLockWithResourceDestroy();
		/** Verifies two writers waiting for a package that a reader holds both get its write lock, one after the other. */
		void TestPackageWriteLockWithWaitingWriters();
		/** Verifies a write lock that doesn't wait gives up while a reader holds the package, and leaves it free for later writers. */
		void TestPackageNonBlockingWriteLockGivesUp();
		/** Verifies a thread waiting for a package that gets unloaded finds it gone instead of waiting forever, also if the package was the last to reference another resource. */
		void TestPackageUnloadWakesWaitingLocks();
		/** Verifies PackageManager::AcquireWriteLocks() that doesn't wait takes none of the locks while one package is held or missing. */
		void TestPackageNonBlockingWriteLocksTakeNone();
		/** Verifies packages saved with PackageManager::SavePackages() replace the old ones together, once nothing holds any of them. */
		void TestSavePackagesAsOneChange();
		/** Verifies PackageManager::SavePackages() holds no package while it waits for one, so a load holding that one can take the others. */
		void TestSavePackagesHoldsNoLockWhileWaiting();
		/** Verifies PackageManager::SavePackages() leaves every package as it was, and registers no new one, when one can't be put in place. */
		void TestSavePackagesRollsBack();
		/** Verifies resources that are not compressible stay uncompressed in a compressed package, and that others are compressed. */
		void TestPackagePerResourceCompression();
		/** Verifies updating only the package meta-data leaves a package that loads, with its resources stored as they were. */
		void TestPackageMetaDataOnlySave();
		/** Verifies a package without resources can be saved and loaded. */
		void TestPackageWithoutResources();
		/** Verifies a package returns its resources when looked up by path. */
		void TestPackageGetResourceByPath();
		/** Verifies changing a resource in a package doesn't repeat its dependencies. */
		void TestPackageSetResourceDependencies();
		/** Verifies resources can be removed from a package by their id, including folders with their contents. */
		void TestPackageRemoveResourceById();
		/** Verifies resources can be moved within a package by path and by id, and that a move fails when nothing is at the path. */
		void TestPackageSetResourcePath();
		/** Verifies threads locking the same missing package don't wait forever for each other. */
		void TestPackageConcurrentLockOfMissingPackage();
		/**
		 * Verifies PackageManager::AcquireReadLock() finds the package to lock by the ID of a resource in it, and that a load by ID that starts while
		 * that package is being moved loads the resource from the new location.
		 */
		void TestPackageManagerReadLockByResourceId();
		/** Verifies a resource added as a subresource keeps its parent when changed, saved and loaded again, and that packages saved before subresources existed read with no parent. */
		void TestPackageSubresourceParent();
		/** Verifies folders with a parent, and resources naming themselves as parent, are rejected. */
		void TestPackageSubresourceInvalidParent();
		/**
		 * Verifies the package manager finds a parent's subresources across registered packages and returns their entries, and follows packages
		 * being saved, having their meta-data saved and being unloaded.
		 */
		void TestPackageManagerSubresourceLookup();
		/**
		 * Verifies PackageManager::AcquireSubresourceReadLocks() finds the subresources of a resource's data version in its own package and in others,
		 * and locks the package of each until that one's lock is released.
		 */
		void TestPackageManagerSubresourceReadLocks();
		/**
		 * Verifies PackageManager::AcquireSubresourceReadLocks() waits for a package being saved, moved or unloaded, and returns the subresources
		 * as they are afterwards.
		 */
		void TestPackageManagerSubresourceReadLocksDuringWrite();
		/** Verifies PackageManager::AcquireSubresourceReadLocks() doesn't wait for a writer that waits for the resource's package. */
		void TestPackageManagerSubresourceReadLocksWithWaitingWriter();
		/** Verifies a package tracked by the package manager rejects changes other than to user meta-data, while its clones and untracked packages accept them. */
		void TestPackageTrackedRejectsChanges();
		/** Verifies the package manager refuses to save a package it tracks, and saves a clone of it. */
		void TestPackageManagerSaveRejectsTrackedPackage();
		/**
		 * Verifies a streamable resource saved with Resources::SaveAsSinglePackage() stores its StreamingData as subresources, that a load gives
		 * it their bytes in one call without loading them, and that a StreamingData loaded by its own ID raises the same events as other resources.
		 */
		void TestStreamingDataSaveAndLoad();
		/**
		 * Verifies StreamingData load from a package saved before data blocks were stored with padding, and that its resource, saved before
		 * PackageResourceFlag::HasStreamingData, loads without them.
		 */
		void TestStreamingDataWithoutPadding();
		/** Verifies a load finds and assigns StreamingData stored in packages other than the resource's. */
		void TestStreamingDataInOtherPackages();
		/** Verifies a load that starts while the package of the resource's StreamingData is being moved loads them from the new location. */
		void TestStreamingDataLoadDuringPackageMove();
		/**
		 * Verifies re-saving a loaded streamable resource keeps the IDs of its StreamingData, and that IStreamable::CreateStreamingData() keeps
		 * the IDs of the parts its previous StreamingData held and gives the others new ones.
		 */
		void TestStreamingDataKeepsIds();
		/** Verifies a resource with StreamingData in two packages gets all of them, and without one of the packages, the others without an error. */
		void TestStreamingDataPartlyPresent();
		/** Verifies a streamable resource saved without StreamingData, or whose StreamingData package isn't registered, loads without them and with an error. */
		void TestStreamingDataNone();
		/** Verifies a resource saved again without its StreamingData loads without those of its previous data version, with an error that counts them. */
		void TestStreamingDataObsolete();
		/**
		 * Verifies a load uses each part of a resource in the most preferred supported format, or else in the generic one. The formats can be in
		 * several packages. Parts only stored in unsupported formats are missing, with an error, and data of other data versions is ignored.
		 */
		void TestStreamingDataFormats();
		/** Verifies two streamable resources in one package each get their own StreamingData. */
		void TestStreamingDataTwoResources();
		/**
		 * Verifies a load finishes only once the operation of IStreamable::LoadStreamingData() completes, keeping the packages locked until then,
		 * and fails if the operation fails or the bytes can't be read. A failed load can be repeated.
		 */
		void TestStreamingDataLoadOperation();
		/** Verifies loads during saves of a resource and its StreamingData, in one package and in two, all finish and get data of one version. */
		void TestStreamingDataLoadDuringSaves();
		/** Verifies StreamingData::TryReadSourceBytes() reads ranges of any size from several files, skips those it can't read, and keeps no file open. */
		void TestStreamingDataReadSourceBytes();
		/** Verifies StreamingData::AddToPackages() refuses an empty list and a resource without an entry, and skips StreamingData without meta-data. */
		void TestStreamingDataAddToPackagesRejects();
		/** Verifies StreamingData::CreatePackageEntryList() returns the StreamingData of a resource, with their meta-data, and no other subresource. */
		void TestStreamingDataPackageEntryList();
		/** Verifies the package sets PackageResourceFlag::HasStreamingData for streamable resources and no others, and stores it in its file. */
		void TestPackageHasStreamingDataFlag();
		/** Checks that uploads share inputs, readbacks require exclusive access and cached writes retain only the supplied data. */
		void TestGpuResourceDataAccess();
		/** Verifies a texture saved with Resources::SaveAsSinglePackage() stores its pixels in StreamingData, with the mip tail together, and loads them back. */
		void TestTextureStreamingDataSaveAndLoad();
		/** Verifies a CPU-cached cube map creates StreamingData from its CPU copy, laid out level after level, for every face. */
		void TestTextureStreamingDataCubemapCpuCached();
		/**
		 * Verifies loading StreamingData into a texture of another format converts the pixels, and into one of the same format keeps them as they
		 * are. StreamingData of the wrong size is skipped, and one that can't be read fails the load.
		 */
		void TestTextureStreamingDataConvertsFormat();
		/** Verifies re-saving a loaded texture keeps the IDs of its StreamingData. */
		void TestTextureStreamingDataKeepsIds();
		/**
		 * Verifies a texture passes StreamingData that isn't in the generic format to the async uploader, also with async uploads turned off, and
		 * fails to load it if it can't use the uploader.
		 */
		void TestTextureStreamingDataFormats();
		/** Verifies resources with small data blocks load correctly from a package that also holds StreamingData, next to a texture that uses those. */
		void TestLoadFromPackageWithStreamingData();
		/** Verifies a texture serialized other than as a streamable package entry keeps its pixels in itself. */
		void TestTexturePixelFallback();
		/** Verifies a texture whose package entry has no PackageResourceFlag::HasStreamingData, saved with its pixels inside, loads with them. */
		void TestTextureWithPixelsInside();
		/**
		 * Verifies meshes saved with Resources::SaveAsSinglePackage() store their bulk data in one StreamingData, described by its meta-data, and
		 * load with the same data and bounds. Covers both index types, one and several vertex streams, static and dynamic meshes, and one with
		 * a CPU copy and morph shapes. Saving a loaded mesh again keeps the ID of its StreamingData.
		 */
		void TestMeshStreamingDataSaveAndLoad();
		/**
		 * Verifies StreamingData that don't match the mesh, or hold a level of detail it doesn't have, are skipped with an error, and that ones
		 * that can't be read fail the load.
		 */
		void TestMeshStreamingDataMismatch();
		/** Verifies a mesh serialized without SerializationFlag::StreamingData holds its bulk data, and with it, only its bounds. */
		void TestMeshDataFallback();
		/**
		 * Verifies a mesh is saved with the vertices that were last written to it, and their bounds, whether that was on the main or the render
		 * thread, and before or after a sync of the two. Covers meshes with and without a CPU copy.
		 */
		void TestMeshSaveAfterWrite();
		/**
		 * Verifies the package saved by Resources::SaveAsSinglePackage() keeps no objects, and that loading the saved resource while it is loaded
		 * returns the same object.
		 */
		void TestSaveAsSinglePackageKeepsNoObjects();
		/** Verifies a package entry gets a data version when its resource is added, a new one when its object changes, and keeps it through saves. */
		void TestPackageDataVersion();
		/** Verifies StreamingData::AddToPackages() stores a texture's StreamingData under their names in a folder of another package, from which the texture loads its pixels. */
		void TestStreamingDataAddToOtherPackage();
		/**
		 * Verifies a package saved before it stored a version loads as the initial version, keeps it after a failed save or a meta-data save, and gets the
		 * latest version when saved. A package with a newer version doesn't load.
		 */
		void TestPackageVersion();
		/**
		 * Verifies a package reports where its file stores the bytes of its StreamingData, aligned, after a save, after its file moves and after it loads again,
		 * and reports nothing for other resources and for StreamingData changed or added since the last save.
		 */
		void TestStreamingDataLocation();
		/** Verifies StreamingData copied by 100 saves that move them stay aligned at their locations, with a gap in front smaller than their alignment. */
		void TestStreamingDataLocationAfterRepeatedSaves();
		/** Verifies the mip tail and mip level range helpers of PixelUtility. */
		void TestPixelUtilityMipTail();
		/** Verifies a load with dependencies completes when a dependency doesn't exist. */
		void TestResourceLoadMissingDependency();
		/** Verifies concurrent or overlapping loads do not deserialize a resource or dependency twice, or load its streaming data twice, and sync loads wait for in-progress async loads. */
		void TestResourceLoadNoDoubleDeserialization();
		/** Verifies a load with dependencies loads every level, marks the resource loaded only once all of them are, and gives the dependencies no internal references. */
		void TestResourceLoadAllLevels();
		/** Verifies loads of resources that reference each other complete, each only once the other is loaded, deserializing each once. */
		void TestResourceLoadCircularDependency();
		/**
		 * Verifies the progress of a load with dependencies is the share of the bytes that are loaded, including those of StreamingData, and
		 * reaches one. Also verifies that it counts a dependency whose load waits for a package that is locked for writing, that reading it
		 * doesn't wait for such a package, and that it is one for a resource that wasn't loaded from a package.
		 */
		void TestResourceLoadProgress();
		/** Verifies the resource sizes of PackageManager match those of the packages, after they are saved, loaded, saved with other data, and unloaded. */
		void TestPackageManagerResourceSize();
		/** Verifies reloading a resource while an expired weak handle still exists does not corrupt handle refcounts or mHandles entries. */
		void TestResourceHandleWeakRefAfterStrongUnload();
		/** Verifies concurrent Destroy and Load for the same resource UUID are serialized without races or returning a destroyed object. */
		void TestResourceConcurrentDestroyAndLoad();
		/**
		 * Verifies StrongResourceHandle::ReplaceResource() gives all handles the new object and raises the modified event once, and does nothing
		 * for an object the handles already have or a resource that isn't loaded.
		 */
		void TestResourceHandleReplaceResource();
		/**
		 * Verifies a resource keeps its script object when it's replaced, unless the new resource has another type. Either way the replaced resource
		 * loses the script object right away, so a thread that still uses that resource can release it.
		 */
		void TestReplacedResourceScriptObject();
		/** Verifies other threads can call TResourceHandle::GetShared() while the main thread replaces the resource. */
		void TestResourceHandleGetSharedDuringReplace();

		/** Checks if a file can be opened for writing, which requires nothing else to have it open. */
		bool CanOpenForWriting(const Path& path);

		Path mImagePath;
		Path mOggPath; /**< Two and a half minutes of audio. Slow to use in tests that save or read the clip many times, mFlacPath suits those better. */
		Path mFlacPath; /**< Less than a second of audio. */
	};
} // namespace b3d
