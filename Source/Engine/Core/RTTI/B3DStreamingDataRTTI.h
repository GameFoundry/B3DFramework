//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Reflection/B3DRTTIType.h"
#include "Resources/B3DStreamingData.h"
#include "FileSystem/B3DDataStream.h"
#include "RTTI/B3DUUIDRTTI.h"
#include "RTTI/B3DStdRTTI.h"

namespace b3d
{
	/** @cond RTTI */
	/** @addtogroup RTTI-Impl-Engine
	 *  @{
	 */

	class B3D_EXPORT StreamingDataRTTI : public TRTTIType<StreamingData, Resource, StreamingDataRTTI>
	{
	private:
		TShared<DataStream> GetData(StreamingData* object, u32& size)
		{
			if(object->mData == nullptr)
			{
				size = 0;
				return nullptr;
			}

			// A stream of its own over the same bytes, so that concurrent serializations don't share a read position
			size = (u32)object->mData->Size();
			return B3DMakeShared<MemoryDataStream>(object->mData->Data(), object->mData->Size(), false);
		}

		void SetData(StreamingData* object, const TShared<DataStream>& value, u32 size)
		{
			// Always copied into memory, so the object never holds the package file open. The deserializer still reads from the stream
			// afterwards, so its position is restored.
			const size_t originalPosition = value->Tell();

			const TShared<MemoryDataStream> data = B3DMakeShared<MemoryDataStream>(size);
			const size_t readByteCount = value->Read(data->Data(), size);
			B3D_ENSURE_LOG(readByteCount == size, "Failed to read the data of streaming data '{0}'. Read {1} of {2} bytes.", object->GetName(), readByteCount, size);

			value->Seek(originalPosition);
			object->mData = data;
		}

	public:
		StreamingDataRTTI()
		{
			AddDataBlockField("mData", 0, &StreamingDataRTTI::GetData, &StreamingDataRTTI::SetData);
		}

		const String& GetRttiName() override
		{
			static String name = "StreamingData";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_StreamingData;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			B3D_ASSERT(false && "Cannot instantiate an abstract class.");
			return nullptr;
		}
	};

	class B3D_EXPORT StreamingMetaDataRTTI : public TRTTIType<StreamingMetaData, IReflectable, StreamingMetaDataRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(StreamingDataIds, 0)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "StreamingMetaData";
			return name;
		}

		u32 GetRttiId() const override
		{
			return TID_StreamingMetaData;
		}

		TShared<IReflectable> NewRttiObject() override
		{
			B3D_ASSERT(false && "Cannot instantiate an abstract class.");
			return nullptr;
		}
	};

	/** @} */
	/** @endcond */
} // namespace b3d
