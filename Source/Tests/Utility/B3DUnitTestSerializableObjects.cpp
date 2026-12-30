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

	RTTIType* UnitTestSerializationObjectC::GetRttiStatic()
	{
		return UnitTestSerializationObjectCRTTI::Instance();
	}

	RTTIType* UnitTestSerializationObjectC::GetRtti() const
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
	UnitTestStreamingData::UnitTestStreamingData(TShared<UnitTestStreamingMetaData> metaData, TShared<MemoryDataStream> data)
		: StreamingData(std::move(metaData), std::move(data))
	{ }

	TShared<UnitTestStreamingData> UnitTestStreamingData::CreateShared(TShared<UnitTestStreamingMetaData> metaData, TShared<MemoryDataStream> data)
	{
		TShared<UnitTestStreamingData> streamingData = B3DMakeSharedFromExisting<UnitTestStreamingData>(new(B3DAllocate<UnitTestStreamingData>())
			UnitTestStreamingData(std::move(metaData), std::move(data)));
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

	Vector<TShared<StreamingData>> UnitTestStreamableResource::CreateStreamingData(const Vector<StreamingDataPackageEntry>& previousStreamingData)
	{
		Vector<TShared<StreamingData>> output;
		for(u32 partIndex = 0; partIndex < (u32)Parts.size(); ++partIndex)
		{
			UUID id = UUIDGenerator::GenerateRandom();
			for(const StreamingDataPackageEntry& previous : previousStreamingData)
			{
				const UnitTestStreamingMetaData* const previousMetaData = previous.MetaData != nullptr ? previous.MetaData->As<UnitTestStreamingMetaData>() : nullptr;
				if(previousMetaData != nullptr && previousMetaData->Format.IsGeneric() && previousMetaData->PartIndex == partIndex)
					id = previous.Id;
			}

			const TShared<MemoryDataStream>& part = Parts[partIndex];
			const TShared<MemoryDataStream> partCopy = B3DMakeShared<MemoryDataStream>(part->Size());
			memcpy(partCopy->Data(), part->Data(), part->Size());

			const TShared<UnitTestStreamingData> streamingData = UnitTestStreamingData::CreateShared(B3DMakeShared<UnitTestStreamingMetaData>(partIndex), partCopy);
			streamingData->SetId(id);
			streamingData->SetName(StringUtility::Format("Part{0}", partIndex));

			output.push_back(streamingData);
		}

		return output;
	}

	TAsyncOp<Result> UnitTestStreamableResource::LoadStreamingData(TArrayView<const StreamingDataSource> sources, StreamingDataLoadFlags flags)
	{
		LoadStreamingDataCallCount++;
		LoadFlags = flags;

		if(!sources.IsEmpty() && Parts.size() < PartCount)
			Parts.resize(PartCount);

		bool areAllSourcesRead = true;
		const Vector<TShared<MemoryDataStream>> sourceBytes = StreamingData::TryReadSourceBytes(sources);
		for(u64 sourceIndex = 0; sourceIndex < sources.Size(); ++sourceIndex)
		{
			const TShared<const StreamingMetaData>& metaData = sources[sourceIndex].PackageEntry.MetaData;
			const UnitTestStreamingMetaData* const testMetaData = metaData != nullptr ? metaData->As<UnitTestStreamingMetaData>() : nullptr;
			if(!B3D_ENSURE(testMetaData != nullptr && testMetaData->PartIndex < (u32)Parts.size()))
				continue;

			if(sourceBytes[sourceIndex] == nullptr)
			{
				areAllSourcesRead = false;
				continue;
			}

			Parts[testMetaData->PartIndex] = sourceBytes[sourceIndex];
			AssignedStreamingDataCount++;
		}

		if(sOnLoadStreamingData)
			return sOnLoadStreamingData(GetId());

		TAsyncOp<Result> loadOperation;
		loadOperation.CompleteOperation(areAllSourcesRead ? Result::Success() : Result::Fail("Not all parts could be read."));
		return loadOperation;
	}

	Function<void(const UUID&)> UnitTestStreamingData::sOnDeserialize;
	Function<void(const UUID&)> UnitTestStreamableResource::sOnDeserialize;
	Function<TAsyncOp<Result>(const UUID&)> UnitTestStreamableResource::sOnLoadStreamingData;

	RTTIType* UnitTestStreamableResource::GetRttiStatic()
	{
		return UnitTestStreamableResourceRTTI::Instance();
	}

	RTTIType* UnitTestStreamableResource::GetRtti() const
	{
		return GetRttiStatic();
	}
} // namespace b3d
