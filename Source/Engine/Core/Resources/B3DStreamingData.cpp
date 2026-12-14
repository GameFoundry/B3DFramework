//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Resources/B3DStreamingData.h"
#include "Resources/B3DPackage.h"
#include "Resources/B3DPackageManager.h"
#include "RTTI/B3DStreamingDataRTTI.h"

using namespace b3d;

StreamingDataPackageEntry::StreamingDataPackageEntry(const UUID& id, TShared<const StreamingMetaData> metaData, const UUID& parentDataVersion)
	: Id(id), MetaData(std::move(metaData)), ParentDataVersion(parentDataVersion)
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
			output.push_back(StreamingDataPackageEntry(subresourceId, std::move(streamingMetaData), subresourceMetaData->ParentDataVersion));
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
