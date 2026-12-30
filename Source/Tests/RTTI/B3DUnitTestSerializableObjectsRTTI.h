//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once
#include "RTTI/B3DStringRTTI.h"
#include "FileSystem/B3DDataStream.h"
#include "Reflection/B3DRTTIType.h"
#include "RTTI/B3DStdRTTI.h"

namespace b3d
{
	class UnitTestSerializationObjectARTTI : public TRTTIType<UnitTestSerializationObjectA, IReflectable, UnitTestSerializationObjectARTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(IntA, 0)
			B3D_RTTI_MEMBER(StrA, 1)
			B3D_RTTI_MEMBER(StrB, 2)

			B3D_RTTI_MEMBER(ObjA, 3)
			B3D_RTTI_MEMBER(ObjB, 4)

			B3D_RTTI_MEMBER(ObjPtrA, 5)
			B3D_RTTI_MEMBER(ObjPtrB, 6)
			B3D_RTTI_MEMBER(ObjPtrC, 7)
			B3D_RTTI_MEMBER(ObjPtrD, 8)
			B3D_RTTI_MEMBER(ObjPtrE, 9)

			B3D_RTTI_MEMBER_CONTAINER(ArrStrA, 10)
			B3D_RTTI_MEMBER_CONTAINER(ArrStrB, 11)
			B3D_RTTI_MEMBER_CONTAINER(ArrStrC, 12)

			B3D_RTTI_MEMBER_CONTAINER(ArrObjA, 13)
			B3D_RTTI_MEMBER_CONTAINER(ArrObjB, 14)

			B3D_RTTI_MEMBER_CONTAINER(ArrObjPtrA, 15)
			B3D_RTTI_MEMBER_CONTAINER(ArrObjPtrB, 16)

			B3D_RTTI_MEMBER_CONTAINER(PlainMapA, 17)
			B3D_RTTI_MEMBER_CONTAINER(PlainMapB, 18)
			B3D_RTTI_MEMBER_CONTAINER(PlainMapC, 19)
			B3D_RTTI_MEMBER_CONTAINER(PlainMapD, 20)
			B3D_RTTI_MEMBER_CONTAINER(PlainMapE, 21)

			B3D_RTTI_MEMBER_CONTAINER(ObjectMapA, 22)
			B3D_RTTI_MEMBER_CONTAINER(ObjectMapB, 23)
			B3D_RTTI_MEMBER_CONTAINER(ObjectMapC, 24)

			B3D_RTTI_MEMBER_CONTAINER(ObjectPointerMap, 25)

		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "UnitTestSerializationObjectA";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_UnitTestSerializationObjectA;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<UnitTestSerializationObjectA>();
		}
	};

	class UnitTestSerializationObjectBRTTI : public TRTTIType<UnitTestSerializationObjectB, IReflectable, UnitTestSerializationObjectBRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(IntA, 0)
			B3D_RTTI_MEMBER(StrA, 1)
			B3D_RTTI_MEMBER_INFO(ReadOnlyValue, 3, RTTIFieldInfo(RTTIFieldFlag::ReadOnly))
		B3D_RTTI_END_MEMBERS

		RTTIDataBlock GetDataBlock(UnitTestSerializationObjectB* obj)
		{
			const u32 byteCount = (u32)obj->DataBlock.size();
			return RTTIDataBlock(B3DMakeShared<MemoryDataStream>(obj->DataBlock.data(), byteCount), byteCount, obj->DataBlockAlignment);
		}

		void SetDataBlock(UnitTestSerializationObjectB* obj, const RTTIDataBlock& dataBlock)
		{
			// Record the stream's reported size so tests can verify the serializer's in-memory data-block path hands the
			// consumer a correctly-sized stream (regression guard for the MemoryDataStream capacity-ctor Size() fix).
			obj->DataBlockStreamSize = (u32)dataBlock.Stream->Size();

			obj->DataBlock.resize(dataBlock.ByteCount);
			if(dataBlock.ByteCount > 0)
				dataBlock.Stream->Read(obj->DataBlock.data(), dataBlock.ByteCount);
		}

		void OnDataBlockEncoded(UnitTestSerializationObjectB* obj, const RTTIEncodedField& encodedField, RTTIOperationContext& context)
		{
			obj->EncodedDataBlocks.push_back(encodedField);
		}

	public:
		UnitTestSerializationObjectBRTTI()
		{
			AddDataBlockField("dataBlock", 2, &UnitTestSerializationObjectBRTTI::GetDataBlock, &UnitTestSerializationObjectBRTTI::SetDataBlock, &UnitTestSerializationObjectBRTTI::OnDataBlockEncoded);
		}

		const String& GetRttiName() override
		{
			static String name = "UnitTestSerializationObjectB";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_UnitTestSerializationObjectB;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<UnitTestSerializationObjectB>();
		}
	};

	class UnitTestSerializationObjectCRTTI : public TRTTIType<UnitTestSerializationObjectC, UnitTestSerializationObjectB, UnitTestSerializationObjectCRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(Resource, 0)
			B3D_RTTI_MEMBER(Object, 1)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "UnitTestSerializationObjectC";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_UnitTestSerializationObjectC;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<UnitTestSerializationObjectC>();
		}
	};

	class UnitTestInterfaceObjectARTTI : public TRTTIType<UnitTestInterfaceObjectA, IReflectable, UnitTestInterfaceObjectARTTI, IUnitTestInterfaceA>
	{
	public:
		const String& GetRttiName() override
		{
			static String name = "UnitTestInterfaceObjectA";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_UnitTestInterfaceObjectA;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<UnitTestInterfaceObjectA>();
		}
	};

	class UnitTestInterfaceObjectBRTTI : public TRTTIType<UnitTestInterfaceObjectB, UnitTestInterfaceObjectA, UnitTestInterfaceObjectBRTTI, IUnitTestInterfaceB>
	{
	public:
		const String& GetRttiName() override
		{
			static String name = "UnitTestInterfaceObjectB";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_UnitTestInterfaceObjectB;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<UnitTestInterfaceObjectB>();
		}
	};

	class UnitTestPackageUserMetaDataRTTI : public TRTTIType<UnitTestPackageUserMetaData, PackageResourceUserMetaData, UnitTestPackageUserMetaDataRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(Value, 0)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "UnitTestPackageUserMetaData";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_UnitTestPackageUserMetaData;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<UnitTestPackageUserMetaData>();
		}
	};

	class UnitTestStreamingDataRTTI : public TRTTIType<UnitTestStreamingData, StreamingData, UnitTestStreamingDataRTTI>
	{
	public:
		void OnOperationEnded(UnitTestStreamingData& object, RTTIOperationTypeFlags operationType, RTTIOperationContext& context) override
		{
			if(operationType.IsSet(RTTIOperationType::WriteBit) && UnitTestStreamingData::sOnDeserialize)
				UnitTestStreamingData::sOnDeserialize(object.GetId());
		}

		const String& GetRttiName() override
		{
			static String name = "UnitTestStreamingData";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_UnitTestStreamingData;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return UnitTestStreamingData::CreateShared(nullptr, nullptr);
		}
	};

	class UnitTestStreamingMetaDataRTTI : public TRTTIType<UnitTestStreamingMetaData, StreamingMetaData, UnitTestStreamingMetaDataRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(PartIndex, 1)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "UnitTestStreamingMetaData";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_UnitTestStreamingMetaData;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<UnitTestStreamingMetaData>();
		}
	};

	class UnitTestStreamableResourceRTTI : public TRTTIType<UnitTestStreamableResource, Resource, UnitTestStreamableResourceRTTI, IStreamable>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(PartCount, 0)
			B3D_RTTI_MEMBER(Dependency, 1)
		B3D_RTTI_END_MEMBERS

	public:
		void OnOperationEnded(UnitTestStreamableResource& object, RTTIOperationTypeFlags operationType, RTTIOperationContext& context) override
		{
			if(operationType.IsSet(RTTIOperationType::WriteBit) && UnitTestStreamableResource::sOnDeserialize)
				UnitTestStreamableResource::sOnDeserialize(object.GetId());
		}

		const String& GetRttiName() override
		{
			static String name = "UnitTestStreamableResource";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_UnitTestStreamableResource;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return UnitTestStreamableResource::CreateShared({});
		}
	};
}
