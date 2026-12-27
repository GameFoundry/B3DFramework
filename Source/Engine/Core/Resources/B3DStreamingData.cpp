//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Resources/B3DStreamingData.h"
#include "FileSystem/B3DDataStream.h"
#include "FileSystem/B3DFileSystem.h"
#include "Resources/B3DPackage.h"
#include "Resources/B3DPackageManager.h"
#include "RTTI/B3DStreamingDataRTTI.h"

using namespace b3d;

StreamingDataPackageEntry::StreamingDataPackageEntry(const UUID& id, String name, TShared<const StreamingMetaData> metaData, const UUID& parentDataVersion)
	: Id(id), Name(std::move(name)), MetaData(std::move(metaData)), ParentDataVersion(parentDataVersion)
{ }

StreamingDataSource::StreamingDataSource(StreamingDataPackageEntry packageEntry, StreamingDataLocation location)
	: PackageEntry(std::move(packageEntry)), Location(std::move(location))
{ }

StreamingData::StreamingData()
	: Resource(false)
{ }

StreamingData::StreamingData(TShared<StreamingMetaData> metaData, TShared<MemoryDataStream> data)
	: Resource(false), mData(std::move(data))
{
	if(metaData != nullptr)
		mMetaData = std::move(metaData);
}

TShared<StreamingMetaData> StreamingData::GetStreamingMetaData() const
{
	return B3DRTTICast<StreamingMetaData>(GetMetaData());
}

u32 StreamingData::GetAlignment(u32 byteCount)
{
	static constexpr u32 kLargeDataByteCount = 256 * 1024;

	if(byteCount >= kLargeDataByteCount)
		return 4096;
	else
		return 512;
}

void StreamingData::AddToPackages(const Package& resourcePackage, const UUID& resourceId, const Vector<TShared<StreamingData>>& streamingData,
	Package& streamingDataPackage, const Path& folder)
{
	if(streamingData.empty())
	{
		B3D_LOG(Error, LogResources, "Cannot add the streaming data of resource {0} to package '{1}'. None are given.", resourceId,
			streamingDataPackage.GetPackageName());
		return;
	}

	const TShared<const PackageResourceMetaData> resourceMetaData = resourcePackage.Contains(resourceId) ? resourcePackage.GetResourceMetaData(resourceId) : nullptr;
	if(resourceMetaData == nullptr)
	{
		B3D_LOG(Error, LogResources, "Cannot add the streaming data of resource {0} to package '{1}'. Package '{2}' has no entry for the resource.",
			resourceId, streamingDataPackage.GetPackageName(), resourcePackage.GetPackageName());
		return;
	}

	for(const TShared<StreamingData>& entry : streamingData)
	{
		if(entry->GetStreamingMetaData() == nullptr)
		{
			B3D_LOG(Error, LogResources, "Cannot add streaming data {0} of resource {1} to package '{2}'. It has no streaming meta-data.", entry->GetId(),
				resourceId, streamingDataPackage.GetPackageName());
			continue;
		}

		const String& name = entry->GetName();
		const Path entryPath = Path::Combine(folder, Path(name.empty() ? entry->GetId().ToString() : name));

		streamingDataPackage.AddResource(entryPath, entry, resourceId, resourceMetaData->DataVersion);
	}
}

Vector<StreamingDataPackageEntry> StreamingData::CreatePackageEntryList(const UUID& resourceId)
{
	PackageManager& packageManager = GetPackageManager();

	Vector<StreamingDataPackageEntry> output;
	for(const UUID& subresourceId : packageManager.CreateSubresourceIdList(resourceId))
	{
		// A package unregistered since the list was created has no entry
		const TShared<const PackageResourceMetaData> subresourceMetaData = packageManager.GetResourceMetaData(subresourceId);
		if(subresourceMetaData == nullptr)
			continue;

		TShared<const StreamingMetaData> streamingMetaData = B3DRTTICast<StreamingMetaData>(subresourceMetaData->ResourceMetaData);
		if(streamingMetaData != nullptr)
			output.push_back(StreamingDataPackageEntry(subresourceId, subresourceMetaData->GetResourceName(), std::move(streamingMetaData), subresourceMetaData->ParentDataVersion));
	}

	return output;
}

Vector<TShared<MemoryDataStream>> StreamingData::TryReadSourceBytes(TArrayView<const StreamingDataSource> sources)
{
	// Start all reads before waiting for any. Sources in the same file share its stream, and destroying the streams closes the files.
	UnorderedMap<Path, TShared<DataStream>> streamsByPath;
	Vector<TAsyncOp<TShared<MemoryDataStream>>> readOperations;
	for(const StreamingDataSource& source : sources)
	{
		const StreamingDataLocation& location = source.Location;

		const auto [found, isFirstInFile] = streamsByPath.try_emplace(location.FilePath);
		if(isFirstInFile)
			found->second = FileSystem::OpenFile(location.FilePath, FileAccessFlag::Read | FileAccessFlag::Async | FileAccessFlag::Unbuffered);

		TAsyncOp<TShared<MemoryDataStream>> readOperation;
		if(const TShared<DataStream>& stream = found->second)
			readOperation = stream->ReadAsync(location.Offset, location.ByteCount);
		else
			readOperation.CompleteOperation(nullptr);

		readOperations.push_back(std::move(readOperation));
	}

	Vector<TShared<MemoryDataStream>> output;
	for(u64 sourceIndex = 0; sourceIndex < sources.Size(); ++sourceIndex)
	{
		const TAsyncOp<TShared<MemoryDataStream>>& readOperation = readOperations[sourceIndex];
		readOperation.BlockUntilComplete(false);

		const StreamingDataLocation& location = sources[sourceIndex].Location;
		TShared<MemoryDataStream> bytes = readOperation.GetReturnValue();
		if(bytes == nullptr || bytes->Size() != location.ByteCount)
		{
			B3D_LOG(Error, LogResources, "Cannot read streaming data {0}. Read {1} of its {2} bytes, at offset {3} of file '{4}'.",
				sources[sourceIndex].PackageEntry.Id, bytes != nullptr ? bytes->Size() : 0, location.ByteCount, location.Offset, location.FilePath);
			bytes = nullptr;
		}

		output.push_back(std::move(bytes));
	}

	return output;
}

RTTIType* StreamingData::GetRttiStatic()
{
	return StreamingDataRTTI::Instance();
}

RTTIType* StreamingData::GetRtti() const
{
	return StreamingData::GetRttiStatic();
}

RTTIType* StreamingMetaData::GetRttiStatic()
{
	return StreamingMetaDataRTTI::Instance();
}

RTTIType* StreamingMetaData::GetRtti() const
{
	return StreamingMetaData::GetRttiStatic();
}
