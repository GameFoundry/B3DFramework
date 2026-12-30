//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once
#include "B3DPrerequisites.h"
#include "Reflection/B3DRTTIDataBlockField.h"
#include "Resources/B3DPackage.h"
#include "Resources/B3DIStreamable.h"
#include "Resources/B3DStreamingData.h"


namespace b3d
{
	struct UnitTestSerializationObjectB : IReflectable
	{
		u32 IntA = 100;
		String StrA = "100";
		u32 ReadOnlyValue = 100;

		/** Optional raw data, serialized as a data block. Empty by default so existing round-trip tests are unaffected. */
		Vector<u8> DataBlock;

		/** Alignment to serialize the data block with. Not serialized. */
		u32 DataBlockAlignment = 1;

		/**
		 * Captures the Size() reported by the data-block stream passed to the RTTI setter during the last deserialization.
		 * Not serialized; used by tests to verify the serializer hands the consumer a correctly-sized data-block stream.
		 */
		u32 DataBlockStreamSize = 0;

		/** Location of the data block, reported to its encoded callback each time the object is encoded. Not serialized. */
		Vector<RTTIEncodedField> EncodedDataBlocks;

		bool operator==(const UnitTestSerializationObjectB& other) const
		{
			return IntA == other.IntA && StrA == other.StrA && DataBlock == other.DataBlock;
		}

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class SerializationTestObjectBRTTI;
		static RTTIType* GetRttiStatic();
		RTTIType* GetRtti() const override;
	};

	/** Adds a resource and an object reference to its base type, so tests can reference it through a pointer to the base. */
	struct UnitTestSerializationObjectC : UnitTestSerializationObjectB
	{
		HResource Resource;
		TShared<UnitTestSerializationObjectB> Object;

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class UnitTestSerializationObjectCRTTI;
		static RTTIType* GetRttiStatic();
		RTTIType* GetRtti() const override;
	};

	struct UnitTestSerializationObjectA : IReflectable
	{
		UnitTestSerializationObjectA()
		{
			ArrStrA = { "10", "11", "12" };
			ArrStrB = { "13", "14", "15" };
			ArrStrC = { "16", "17", "18" };

			ArrObjA = { UnitTestSerializationObjectB(), UnitTestSerializationObjectB(), UnitTestSerializationObjectB() };
			ArrObjB = { UnitTestSerializationObjectB(), UnitTestSerializationObjectB(), UnitTestSerializationObjectB() };

			ArrObjPtrA = { B3DMakeShared<UnitTestSerializationObjectB>(), B3DMakeShared<UnitTestSerializationObjectB>(), B3DMakeShared<UnitTestSerializationObjectB>() };
			ArrObjPtrB = { B3DMakeShared<UnitTestSerializationObjectB>(), B3DMakeShared<UnitTestSerializationObjectB>(), B3DMakeShared<UnitTestSerializationObjectB>() };
		}

		static TShared<UnitTestSerializationObjectA> CreateVariantA();
		static TShared<UnitTestSerializationObjectA> CreateVariantB();

		u32 IntA = 5;
		String StrA = "5";
		String StrB = "7";

		UnitTestSerializationObjectB ObjA;
		UnitTestSerializationObjectB ObjB;

		TShared<UnitTestSerializationObjectB> ObjPtrA = B3DMakeShared<UnitTestSerializationObjectB>();
		TShared<UnitTestSerializationObjectB> ObjPtrB = B3DMakeShared<UnitTestSerializationObjectB>();
		TShared<UnitTestSerializationObjectB> ObjPtrC = B3DMakeShared<UnitTestSerializationObjectB>();
		TShared<UnitTestSerializationObjectB> ObjPtrD = nullptr;
		TShared<UnitTestSerializationObjectB> ObjPtrE = nullptr;

		Vector<String> ArrStrA;
		Vector<String> ArrStrB;
		Vector<String> ArrStrC;

		Vector<UnitTestSerializationObjectB> ArrObjA;
		Vector<UnitTestSerializationObjectB> ArrObjB;

		Vector<TShared<UnitTestSerializationObjectB>> ArrObjPtrA;
		Vector<TShared<UnitTestSerializationObjectB>> ArrObjPtrB;

		UnorderedMap<u32, String> PlainMapA = { { 5, "value5" }, { 10, "value10" }, { 15, "value15" } };
		UnorderedMap<u32, String> PlainMapB = { { 5, "value5" }, { 10, "value10" }, { 15, "value15" } };
		UnorderedMap<u32, String> PlainMapC = { { 5, "value5" }, { 10, "value10" }, { 15, "value15" } };
		UnorderedMap<u32, String> PlainMapD = { { 5, "value5" }, { 10, "value10" }, { 15, "value15" } };
		UnorderedMap<u32, String> PlainMapE = { { 5, "value5" }, { 10, "value10" }, { 15, "value15" } };

		UnorderedMap<String, UnitTestSerializationObjectB> ObjectMapA = { { "a", UnitTestSerializationObjectB() }, { "b", UnitTestSerializationObjectB() } };
		UnorderedMap<String, UnitTestSerializationObjectB> ObjectMapB = { { "a", UnitTestSerializationObjectB() }, { "b", UnitTestSerializationObjectB() } };
		UnorderedMap<String, UnitTestSerializationObjectB> ObjectMapC = { { "a", UnitTestSerializationObjectB() }, { "b", UnitTestSerializationObjectB() } };

		UnorderedMap<String, TShared<UnitTestSerializationObjectB>> ObjectPointerMap = { { "a", B3DMakeShared<UnitTestSerializationObjectB>() },
																					  { "b", B3DMakeShared<UnitTestSerializationObjectB>() },
																					  { "c", B3DMakeShared<UnitTestSerializationObjectB>() },
																					  { "d", B3DMakeShared<UnitTestSerializationObjectB>() },
																					  { "e", nullptr } };

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class UnitTestSerializationObjectARTTI;
		static RTTIType* GetRttiStatic();
		RTTIType* GetRtti() const override;
	};

	/** Interface registered with RTTI by UnitTestInterfaceObjectA. */
	class IUnitTestInterfaceA
	{
	public:
		static constexpr u32 kRttiInterfaceId = TID_IUnitTestInterfaceA;

		virtual ~IUnitTestInterfaceA() = default;

		/** Returns a value unique to this interface. */
		virtual u32 GetInterfaceAValue() const = 0;
	};

	/** Interface registered with RTTI by UnitTestInterfaceObjectB. */
	class IUnitTestInterfaceB
	{
	public:
		static constexpr u32 kRttiInterfaceId = TID_IUnitTestInterfaceB;

		virtual ~IUnitTestInterfaceB() = default;

		/** Returns a value unique to this interface. */
		virtual u32 GetInterfaceBValue() const = 0;
	};

	/** Reflectable object implementing IUnitTestInterfaceA as a second base class, so the interface's address differs from the object's. */
	struct UnitTestInterfaceObjectA : IReflectable, IUnitTestInterfaceA
	{
		u32 GetInterfaceAValue() const override { return 11; }

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class UnitTestInterfaceObjectARTTI;
		static RTTIType* GetRttiStatic();
		RTTIType* GetRtti() const override;
	};

	/** Reflectable object implementing IUnitTestInterfaceB, and IUnitTestInterfaceA through its base class. */
	struct UnitTestInterfaceObjectB : UnitTestInterfaceObjectA, IUnitTestInterfaceB
	{
		u32 GetInterfaceBValue() const override { return 22; }

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class UnitTestInterfaceObjectBRTTI;
		static RTTIType* GetRttiStatic();
		RTTIType* GetRtti() const override;
	};

	/** Package resource user meta-data holding a value of any size, so tests can change and grow a package's meta-data. */
	struct UnitTestPackageUserMetaData : PackageResourceUserMetaData
	{
		UnitTestPackageUserMetaData() = default;
		UnitTestPackageUserMetaData(String value)
			: Value(std::move(value))
		{ }

		String Value;

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class UnitTestPackageUserMetaDataRTTI;
		static RTTIType* GetRttiStatic();
		RTTIType* GetRtti() const override;
	};

	class UnitTestStreamingMetaData;

	/** StreamingData of UnitTestStreamableResource: one of its parts. */
	class UnitTestStreamingData : public StreamingData
	{
	public:
		/** Creates the object, holding @p data, which @p metaData describes. */
		static TShared<UnitTestStreamingData> CreateShared(TShared<UnitTestStreamingMetaData> metaData, TShared<MemoryDataStream> data);

		/** Optional test hook invoked when an instance is deserialized, with its resource ID. */
		static Function<void(const UUID&)> sOnDeserialize;

	private:
		UnitTestStreamingData(TShared<UnitTestStreamingMetaData> metaData, TShared<MemoryDataStream> data);

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class UnitTestStreamingDataRTTI;
		static RTTIType* GetRttiStatic();
		RTTIType* GetRtti() const override;
	};

	/** Describes one UnitTestStreamingData: which part of its UnitTestStreamableResource it holds. */
	class UnitTestStreamingMetaData : public StreamingMetaData
	{
	public:
		UnitTestStreamingMetaData() = default;
		explicit UnitTestStreamingMetaData(u32 partIndex)
			: PartIndex(partIndex)
		{ }

		u32 PartIndex = 0; /**< Index of the part held. */

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class UnitTestStreamingMetaDataRTTI;
		static RTTIType* GetRttiStatic();
		RTTIType* GetRtti() const override;
	};

	/** Resource whose bulk data is a list of byte parts, each stored in a UnitTestStreamingData. Only the part count is serialized. */
	class UnitTestStreamableResource : public Resource, public IStreamable
	{
	public:
		/** Creates the resource and a handle to it. */
		static HResource Create(Vector<TShared<MemoryDataStream>> parts);

		/** Creates the resource. */
		static TShared<UnitTestStreamableResource> CreateShared(Vector<TShared<MemoryDataStream>> parts);

		Vector<TShared<StreamingData>> CreateStreamingData(const Vector<StreamingDataPackageEntry>& previousStreamingData) override;
		TAsyncOp<Result> LoadStreamingData(TArrayView<const StreamingDataSource> sources, StreamingDataLoadFlags flags) override;

		Vector<TShared<MemoryDataStream>> Parts; /**< Not serialized. Null for parts not assigned since deserialization. */
		u32 PartCount = 0;
		u32 AssignedStreamingDataCount = 0; /**< Number of StreamingData whose bytes LoadStreamingData() read. */
		u32 LoadStreamingDataCallCount = 0;
		StreamingDataLoadFlags LoadFlags; /**< Flags of the last LoadStreamingData() call. */
		HResource Dependency; /**< Optional dependency used by loading tests. */

		/** Optional test hook invoked when an instance is deserialized, with its resource ID. */
		static Function<void(const UUID&)> sOnDeserialize;

		/** Optional test hook invoked by LoadStreamingData() after it read its sources, with the resource ID. Provides the operation it returns. */
		static Function<TAsyncOp<Result>(const UUID&)> sOnLoadStreamingData;

	private:
		explicit UnitTestStreamableResource(Vector<TShared<MemoryDataStream>> parts);

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class UnitTestStreamableResourceRTTI;
		static RTTIType* GetRttiStatic();
		RTTIType* GetRtti() const override;
	};
} // namespace b3d
