//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DUtilityPrerequisites.h"
#include "Reflection/B3DRTTIType.h"
#include "Reflection/B3DRTTIPlain.h"
#include "Serialization/B3DSerializedObject.h"
#include "FileSystem/B3DDataStream.h"

namespace b3d
{
	/** @cond RTTI */
	/** @addtogroup RTTI-Impl-Utility
	 *  @{
	 */

	class B3D_EXPORT ISerializedRTTI : public TRTTIType<ISerialized, IReflectable, ISerializedRTTI>
	{
	public:
		const String& GetRttiName() override
		{
			static String name = "ISerialized";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_ISerialized;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return nullptr;
		}
	};

	class B3D_EXPORT SerializedPlainDataRTTI : public TRTTIType<SerializedPlainData, ISerialized, SerializedPlainDataRTTI>
	{
	private:
		RTTIDataBlock GetData(SerializedPlainData* obj)
		{
			return RTTIDataBlock(B3DMakeShared<MemoryDataStream>(obj->Value, obj->Size), obj->Size);
		}

		void SetData(SerializedPlainData* obj, const RTTIDataBlock& dataBlock)
		{
			obj->Value = (u8*)B3DAllocate(dataBlock.ByteCount);
			obj->Size = dataBlock.ByteCount;
			obj->OwnsMemory = true;

			dataBlock.Stream->Read(obj->Value, dataBlock.ByteCount);
		}

	public:
		SerializedPlainDataRTTI()
		{
			AddDataBlockField("data", 0, &SerializedPlainDataRTTI::GetData, &SerializedPlainDataRTTI::SetData);
		}

		const String& GetRttiName() override
		{
			static String name = "SerializedPlainData";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_SerializedPlainData;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<SerializedPlainData>();
		}
	};

	class B3D_EXPORT SerializedDataBlockRTTI : public TRTTIType<SerializedDataBlock, ISerialized, SerializedDataBlockRTTI>
	{
	private:
		RTTIDataBlock GetData(SerializedDataBlock* obj)
		{
			obj->Stream->Seek(obj->Offset);

			return RTTIDataBlock(obj->Stream, obj->Size);
		}

		void SetData(SerializedDataBlock* obj, const RTTIDataBlock& dataBlock)
		{
			TShared<MemoryDataStream> memStream = B3DMakeShared<MemoryDataStream>(dataBlock.ByteCount);
			dataBlock.Stream->Read(memStream->Data(), dataBlock.ByteCount);

			obj->Stream = memStream;
			obj->Size = dataBlock.ByteCount;
			obj->Offset = 0;
		}

	public:
		SerializedDataBlockRTTI()
		{
			AddDataBlockField("data", 0, &SerializedDataBlockRTTI::GetData, &SerializedDataBlockRTTI::SetData);
		}

		const String& GetRttiName() override
		{
			static String name = "SerializedDataBlock";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_SerializedDataBlock;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<SerializedDataBlock>();
		}
	};

	class B3D_EXPORT SerializedSubObjectRTTI : public TRTTIType<SerializedSubObject, IReflectable, SerializedSubObjectRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(TypeId, 0)
			B3D_RTTI_MEMBER_CONTAINER(FieldEntries, 1)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "SerializedSubObject";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_SerializedSubObject;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<SerializedSubObject>();
		}
	};

	class B3D_EXPORT SerializedObjectRTTI : public TRTTIType<SerializedObject, ISerialized, SerializedObjectRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER_CONTAINER(SubObjects, 0)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "SerializedObject";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_SerializedObject;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<SerializedObject>();
		}
	};

	class B3D_EXPORT SerializedArrayRTTI : public TRTTIType<SerializedArray, ISerialized, SerializedArrayRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER_CONTAINER(Entries, 0)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "SerializedArray";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_SerializedArray;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<SerializedArray>();
		}
	};

	class B3D_EXPORT SerializedMapRTTI : public TRTTIType<SerializedMap, ISerialized, SerializedMapRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER_CONTAINER(Entries, 0)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "SerializedMap";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_SerializedMap;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<SerializedMap>();
		}
	};

	class B3D_EXPORT SerializedTupleRTTI : public TRTTIType<SerializedTuple, ISerialized, SerializedTupleRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER_CONTAINER(Values, 0)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "SerializedTuple";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_SerializedTuple;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<SerializedTuple>();
		}
	};

	class B3D_EXPORT SerializedFieldRTTI : public TRTTIType<SerializedField, IReflectable, SerializedFieldRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(FieldId, 0)
			B3D_RTTI_MEMBER(Value, 1)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "SerializedField";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_SerializedField;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			return B3DMakeShared<SerializedField>();
		}
	};

	/** @} */
	/** @endcond */
} // namespace b3d
