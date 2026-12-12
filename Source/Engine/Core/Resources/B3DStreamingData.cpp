//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Resources/B3DStreamingData.h"
#include "Resources/B3DIStreamable.h"
#include "Resources/B3DPackage.h"
#include "RTTI/B3DStreamingDataRTTI.h"

using namespace b3d;

StreamingData::StreamingData()
	: Resource(false)
{ }

StreamingData::StreamingData(TShared<MemoryDataStream> data)
	: Resource(false), mData(std::move(data))
{ }

u32 StreamingData::GetAlignment(u32 byteCount)
{
	static constexpr u32 kLargeDataByteCount = 256 * 1024;

	if(byteCount >= kLargeDataByteCount)
		return 4096;
	else
		return 512;
}

void StreamingData::AddToPackages(Package& resourcePackage, const UUID& resourceId, const CreatedStreamingData& streamingData,
	Package& streamingDataPackage, const Path& folder)
{
	resourcePackage.SetStreamingMetaData(resourceId, streamingData.MetaData);

	for(const TShared<StreamingData>& entry : streamingData.Entries)
	{
		const String& name = entry->GetName();
		const Path entryPath = Path::Combine(folder, Path(name.empty() ? entry->GetId().ToString() : name));

		streamingDataPackage.AddResource(entryPath, entry, resourceId);
	}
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
