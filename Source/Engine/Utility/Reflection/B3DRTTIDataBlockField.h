//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DUtilityPrerequisites.h"
#include "Reflection/B3DRTTIField.h"

namespace b3d
{
	/** @addtogroup Internal-Utility
	 *  @{
	 */

	/** @addtogroup RTTI-Internal
	 *  @{
	 */

	/** Block of bytes returned by the getter and passed to the setter of a data block field. See TRTTIType::AddDataBlockField(). */
	struct RTTIDataBlock
	{
		RTTIDataBlock() = default;
		RTTIDataBlock(TShared<DataStream> stream, u32 byteCount, u32 alignment = 1)
			: Stream(std::move(stream)), ByteCount(byteCount), Alignment(alignment)
		{ }

		TShared<DataStream> Stream; /**< Stream positioned at the first byte of the block. A getter returns null if the object has no data to serialize, which fails the serialization. */
		u32 ByteCount = 0; /**< Size of the block. */

		/**
		 * When serialized to a binary stream, the block starts at a multiple of this many bytes from the start of that stream. Must be a power of two.
		 * Other kinds of serialization ignore it. Not stored with the block, so setters always receive 1.
		 */
		u32 Alignment = 1;
	};

	/**
	 * Base class containing common functionality for a data block class field.
	 *
	 * Data block fields contain blocks of memory that may, or may not be released automatically when they are no longer
	 * referenced. When such fields are being deserialized, the stream will point directly to the location we're deserializing
	 * from (e.g. a file). This allows the caller either to immediately read the data, or store the stream pointer for a streaming
	 * read later.
	 */
	struct RTTIDataBlockFieldBase : public RTTIField
	{
		/** Retrieves a data block from the specified instance. */
		virtual RTTIDataBlock GetValue(RTTIType* rtti, void* object) = 0;

		/** Sets a data block on the specified instance. */
		virtual void SetValue(RTTIType* rtti, void* object, const RTTIDataBlock& dataBlock) = 0;
	};

	/** Class containing a data block field containing a specific type. */
	template <class InterfaceType, class DataType, class ObjectType>
	struct RTTIDataBlockField : public RTTIDataBlockFieldBase
	{
		typedef RTTIDataBlock (InterfaceType::*GetterType)(ObjectType*);
		typedef void (InterfaceType::*SetterType)(ObjectType*, const RTTIDataBlock&);

		/**
		 * Initializes a field that returns a block of bytes. Can be used for serializing pretty much anything.
		 *
		 * @param[in]	name			Name of the field.
		 * @param[in]	uniqueId		Unique identifier for this field. Although name is also a unique identifier we want a
		 *								small data type that can be used for efficiently serializing data to disk and similar.
		 *								It is primarily used for compatibility between different versions of serialized data.
		 * @param[in]	getter  		The getter method for the field.
		 * @param[in]	setter  		The setter method for the field.
		 * @param[in]	info			Various optional information about the field.
		 */
		void InitSingle(String name, u16 uniqueId, GetterType getter, SetterType setter, const RTTIFieldInfo& info)
		{
			this->getter = getter;
			this->setter = setter;

			Init(std::move(name), RTTIFieldSchema(uniqueId, false, RTTIFieldType::DataBlock,  info));
		}

		void InitSchema() override
		{
			// Add the new schema type
			RTTIFieldDataTypeSchema fieldTypeSchema;
			fieldTypeSchema.FieldTypeId = 0;
			fieldTypeSchema.FieldTypeSchema = nullptr;
			fieldTypeSchema.Type = RTTIFieldDataType::DataBlock;
			fieldTypeSchema.FixedSize = 0;
			fieldTypeSchema.HasDynamicSize = false;
			fieldTypeSchema.HasPadding = true;

			Schema.FieldDataTypes.Add(fieldTypeSchema);
		}

		RTTIDataBlock GetValue(RTTIType* rtti, void* object) override
		{
			InterfaceType* rttiObject = static_cast<InterfaceType*>(rtti);
			ObjectType* castObj = static_cast<ObjectType*>(object);

			return (rttiObject->*getter)(castObj);
		}

		void SetValue(RTTIType* rtti, void* object, const RTTIDataBlock& dataBlock) override
		{
			InterfaceType* rttiObject = static_cast<InterfaceType*>(rtti);
			ObjectType* castObj = static_cast<ObjectType*>(object);

			(rttiObject->*setter)(castObj, dataBlock);
		}

	private:
		GetterType getter;
		SetterType setter;
	};

	/** @} */
	/** @} */
} // namespace b3d
