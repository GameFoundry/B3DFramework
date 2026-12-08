//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DUnitTestSerializableObjects.h"
#include "RTTI/B3DUnitTestSerializableObjectsRTTI.h"
#include "Resources/B3DResources.h"
#include "Utility/B3DUUID.h"

namespace b3d
{
	RTTIType* UnitTestSerializationObjectB::GetRttiStatic()
	{
		return UnitTestSerializationObjectBRTTI::Instance();
	}

	RTTIType* UnitTestSerializationObjectB::GetRtti() const
	{
		return GetRttiStatic();
	}

	RTTIType* UnitTestSerializationObjectA::GetRttiStatic()
	{
		return UnitTestSerializationObjectARTTI::Instance();
	}

	RTTIType* UnitTestSerializationObjectA::GetRtti() const
	{
		return GetRttiStatic();
	}

	RTTIType* UnitTestInterfaceObjectA::GetRttiStatic()
	{
		return UnitTestInterfaceObjectARTTI::Instance();
	}

	RTTIType* UnitTestInterfaceObjectA::GetRtti() const
	{
		return GetRttiStatic();
	}

	RTTIType* UnitTestInterfaceObjectB::GetRttiStatic()
	{
		return UnitTestInterfaceObjectBRTTI::Instance();
	}

	RTTIType* UnitTestInterfaceObjectB::GetRtti() const
	{
		return GetRttiStatic();
	}

	RTTIType* UnitTestPackageUserMetaData::GetRttiStatic()
	{
		return UnitTestPackageUserMetaDataRTTI::Instance();
	}

	RTTIType* UnitTestPackageUserMetaData::GetRtti() const
	{
		return GetRttiStatic();
	}

	TShared<UnitTestSerializationObjectA> UnitTestSerializationObjectA::CreateVariantA()
	{
		return B3DMakeShared<UnitTestSerializationObjectA>();
	}

	TShared<UnitTestSerializationObjectA> UnitTestSerializationObjectA::CreateVariantB()
	{
		TShared<UnitTestSerializationObjectA> object = B3DMakeShared<UnitTestSerializationObjectA>();

		object->IntA = 995;
		object->StrA = "potato";
		object->ArrStrB = { "orange", "carrot" };
		object->ArrStrC[2] = "banana";
		object->ObjB.IntA = 9940;
		object->ObjPtrB->StrA = "kiwi";
		object->ObjPtrC = nullptr;
		object->ObjPtrD = B3DMakeShared<UnitTestSerializationObjectB>();
		object->ObjPtrE = object->ObjPtrA;
		object->ArrObjB[1].StrA = "strawberry";
		object->ArrObjPtrB[0]->IntA = 99100;
		object->PlainMapB =  { { 25, "newValue25" }, { 210, "newValue210" }, { 215, "newValue215" } };
		object->PlainMapC[5] = "newValue5";
		object->PlainMapD[225] = "newValue225";
		object->PlainMapE.erase(object->PlainMapE.find(10));
		object->ObjectMapB["a"].IntA = 9940;
		object->ObjectMapB["c"] = UnitTestSerializationObjectB();
		object->ObjectMapC["b"].StrA = "strawberry";
		object->ObjectMapC.erase("a");
		object->ObjectPointerMap["b"] = nullptr;
		object->ObjectPointerMap["f"] = object->ObjectPointerMap["a"];
		object->ObjectPointerMap.erase("c");
		object->ObjectPointerMap["d"]->IntA = 9940;

		return object;
	}
	TShared<UnitTestStreamingData> UnitTestStreamingData::CreateShared(TShared<MemoryDataStream> data)
	{
		TShared<UnitTestStreamingData> streamingData = B3DMakeSharedFromExisting<UnitTestStreamingData>(new(B3DAllocate<UnitTestStreamingData>()) UnitTestStreamingData(std::move(data)));
		streamingData->SetShared(streamingData);
		streamingData->Initialize();

		return streamingData;
	}

	RTTIType* UnitTestStreamingData::GetRttiStatic()
	{
		return UnitTestStreamingDataRTTI::Instance();
	}

	RTTIType* UnitTestStreamingData::GetRtti() const
	{
		return GetRttiStatic();
	}

	RTTIType* UnitTestStreamingMetaData::GetRttiStatic()
	{
		return UnitTestStreamingMetaDataRTTI::Instance();
	}

	RTTIType* UnitTestStreamingMetaData::GetRtti() const
	{
		return GetRttiStatic();
	}

	UnitTestStreamableResource::UnitTestStreamableResource(Vector<TShared<MemoryDataStream>> parts)
		: Resource(false), Parts(std::move(parts)), PartCount((u32)Parts.size())
	{ }

	HResource UnitTestStreamableResource::Create(Vector<TShared<MemoryDataStream>> parts)
	{
		return GetResources().CreateResourceHandle(CreateShared(std::move(parts)));
	}

	TShared<UnitTestStreamableResource> UnitTestStreamableResource::CreateShared(Vector<TShared<MemoryDataStream>> parts)
	{
		TShared<UnitTestStreamableResource> resource = B3DMakeSharedFromExisting<UnitTestStreamableResource>(new(B3DAllocate<UnitTestStreamableResource>()) UnitTestStreamableResource(std::move(parts)));
		resource->SetShared(resource);
		resource->Initialize();

		return resource;
	}

	CreatedStreamingData UnitTestStreamableResource::CreateStreamingData(const TShared<const StreamingMetaData>& previousMetaData)
	{
		const UnitTestStreamingMetaData* const previousTestMetaData = previousMetaData != nullptr ? previousMetaData->As<UnitTestStreamingMetaData>() : nullptr;

		const TShared<UnitTestStreamingMetaData> metaData = B3DMakeShared<UnitTestStreamingMetaData>();
		Vector<TShared<StreamingData>> entries;

		for(u32 partIndex = 0; partIndex < (u32)Parts.size(); ++partIndex)
		{
			UUID id = UUIDGenerator::GenerateRandom();
			if(previousTestMetaData != nullptr)
			{
				for(u32 previousIndex = 0; previousIndex < (u32)previousTestMetaData->PartIndices.size(); ++previousIndex)
				{
					if(previousTestMetaData->PartIndices[previousIndex] == partIndex)
						id = previousTestMetaData->StreamingDataIds[previousIndex];
				}
			}

			const TShared<MemoryDataStream>& part = Parts[partIndex];
			const TShared<MemoryDataStream> partCopy = B3DMakeShared<MemoryDataStream>(part->Size());
			memcpy(partCopy->Data(), part->Data(), part->Size());

			const TShared<UnitTestStreamingData> streamingData = UnitTestStreamingData::CreateShared(partCopy);
			streamingData->SetId(id);
			streamingData->SetName(StringUtility::Format("Part{0}", partIndex));

			metaData->StreamingDataIds.push_back(id);
			metaData->PartIndices.push_back(partIndex);
			entries.push_back(streamingData);
		}

		return CreatedStreamingData(metaData, std::move(entries));
	}

	void UnitTestStreamableResource::AssignStreamingData(const StreamingMetaData& metaData, const StreamingData& data)
	{
		const UnitTestStreamingMetaData* const testMetaData = metaData.As<UnitTestStreamingMetaData>();
		if(!B3D_ENSURE(testMetaData != nullptr))
			return;

		for(u32 index = 0; index < (u32)testMetaData->StreamingDataIds.size(); ++index)
		{
			if(testMetaData->StreamingDataIds[index] != data.GetId())
				continue;

			const u32 partIndex = testMetaData->PartIndices[index];
			if(Parts.size() < PartCount)
				Parts.resize(PartCount);

			if(!B3D_ENSURE(partIndex < (u32)Parts.size()))
				return;

			const TShared<MemoryDataStream>& bytes = data.GetData();
			const TShared<MemoryDataStream> part = B3DMakeShared<MemoryDataStream>(bytes->Size());
			memcpy(part->Data(), bytes->Data(), bytes->Size());

			Parts[partIndex] = part;
			AssignedStreamingDataCount++;
			return;
		}

		B3D_ENSURE_LOG(false, "Streaming data {0} isn't listed by the meta-data.", data.GetId());
	}

	Function<void(const UUID&)> UnitTestStreamingData::sOnDeserialize;
	Function<void(const UUID&)> UnitTestStreamableResource::sOnDeserialize;

	RTTIType* UnitTestStreamableResource::GetRttiStatic()
	{
		return UnitTestStreamableResourceRTTI::Instance();
	}

	RTTIType* UnitTestStreamableResource::GetRtti() const
	{
		return GetRttiStatic();
	}
} // namespace b3d
