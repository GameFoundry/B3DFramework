//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Reflection/B3DRTTIType.h"
#include "Resources/B3DStreamingData.h"
#include "FileSystem/B3DDataStream.h"
#include "RTTI/B3DUUIDRTTI.h"
#include "RTTI/B3DResourceMetaDataRTTI.h"
#include "RTTI/B3DStdRTTI.h"
#include "RTTI/B3DStringIDRTTI.h"
#include "Utility/B3DUtility.h"

namespace b3d
{
	/** @cond RTTI */
	/** @addtogroup RTTI-Impl-Engine
	 *  @{
	 */

	class B3D_EXPORT StreamingDataRTTI : public TRTTIType<StreamingData, Resource, StreamingDataRTTI>
	{
	private:
		RTTIDataBlock GetData(StreamingData* object)
		{
			if(object->mData == nullptr)
				return RTTIDataBlock();

			// A stream of its own over the same bytes, so that concurrent serializations don't share a read position
			const u32 byteCount = (u32)object->mData->Size();
			return RTTIDataBlock(B3DMakeShared<MemoryDataStream>(object->mData->Data(), byteCount, false), byteCount, StreamingData::GetAlignment(byteCount));
		}

		void SetData(StreamingData* object, const RTTIDataBlock& dataBlock)
		{
			// Always copied into memory, so the object never holds the package file open. The deserializer still reads from the stream
			// afterwards, so its position is restored.
			const size_t originalPosition = dataBlock.Stream->Tell();

			const TShared<MemoryDataStream> data = B3DMakeShared<MemoryDataStream>(dataBlock.ByteCount);
			const size_t readByteCount = dataBlock.Stream->Read(data->Data(), dataBlock.ByteCount);
			B3D_ENSURE_LOG(readByteCount == dataBlock.ByteCount, "Failed to read the data of streaming data '{0}'. Read {1} of {2} bytes.", object->GetName(), readByteCount, dataBlock.ByteCount);

			dataBlock.Stream->Seek(originalPosition);
			object->mData = data;
		}

		void OnDataEncoded(StreamingData* object, const RTTIEncodedField& encodedField, RTTIOperationContext& context)
		{
			// Package::Save() stores where the bytes are in the package file
			if(auto* const engineContext = context.As<RTTIOperationEngineContext>())
				engineContext->EncodedStreamingData = encodedField;
		}

	public:
		StreamingDataRTTI()
		{
			AddDataBlockField("mData", 0, &StreamingDataRTTI::GetData, &StreamingDataRTTI::SetData, &StreamingDataRTTI::OnDataEncoded);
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

	class B3D_EXPORT StreamingMetaDataRTTI : public TRTTIType<StreamingMetaData, ResourceMetaData, StreamingMetaDataRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER_NAMED(FormatName, Format.Name, 0)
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
