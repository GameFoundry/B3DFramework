//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DCoreTestSuite.h"
#include "Platform/B3DPlatform.h"
#include "Debug/B3DDebug.h"
#include "Debug/B3DTrace.h"
#include "Profiling/B3DProfilerCPU.h"
#include "Profiling/B3DProfilerGPU.h"
#include "Debug/B3DTraceWriter.h"
#include "GpuBackend/B3DGpuQueries.h"

#include <algorithm>
#include <limits>

#include "Animation/B3DAnimationCurve.h"
#include "Particles/B3DParticleDistribution.h"
#include "Reflection/B3DRTTIObjectWrapper.h"
#include "Serialization/B3DBinarySerializer.h"
#include "FileSystem/B3DDataStream.h"
#include "B3DUnitTestSerializableObjects.h"
#include "B3DUnitTestSerializationHelper.h"
#include "Utility/B3DUtility.h"
#include "Utility/B3DPersistentCache.h"
#include "Utility/B3DScopeGuard.h"
#include "Threading/B3DBlockingCall.h"
#include "Utility/B3DUUID.h"
#include "Resources/B3DPlainText.h"
#include "FileSystem/B3DFileSystem.h"
#include "Serialization/B3DBinaryDelta.h"
#if B3D_PLATFORM_MACOS
#include "Private/MacOS/B3DMacOSPlatform.h"
#include "Input/B3DInput.h"
#include "Managers/B3DRenderWindowManager.h"
#include "B3DApplication.h"
#endif

using namespace b3d;

static float EvaluatePosition(float acceleration, float velocity, float time)
{
	return acceleration * time * time * 0.5f + velocity * time;
}

static float EvaluateVelocity(float acceleration, float time)
{
	return acceleration * time;
}

CoreTestSuite::CoreTestSuite()
	: TestSuite("CoreTestSuite")
{
#if B3D_PROFILING_ENABLED
	B3D_ADD_TEST(CoreTestSuite::TestTraceConsumers)
	B3D_ADD_TEST(CoreTestSuite::TestGpuClockCalibration)
#endif
	B3D_ADD_TEST(CoreTestSuite::TestLogFlushPolicy)
	B3D_ADD_TEST(CoreTestSuite::TestLogQueueIsolation)
	B3D_ADD_TEST(CoreTestSuite::TestLogProducers)
	B3D_ADD_TEST(CoreTestSuite::TestMemorySampling)
	B3D_ADD_TEST(CoreTestSuite::TestBlockingCallAsYieldable)
	B3D_ADD_TEST(CoreTestSuite::TestAnimCurveIntegration)
	B3D_ADD_TEST(CoreTestSuite::TestLookupTable)
	B3D_ADD_TEST(CoreTestSuite::TestBinarySerialization)
	B3D_ADD_TEST(CoreTestSuite::TestDataBlockSerialization)
	B3D_ADD_TEST(CoreTestSuite::TestDataBlockAlignment)
	B3D_ADD_TEST(CoreTestSuite::TestDataBlockOfUnknownField)
	B3D_ADD_TEST(CoreTestSuite::TestDataBlockWithoutPadding)
	B3D_ADD_TEST(CoreTestSuite::TestDataBlockEncodedCallback)
	B3D_ADD_TEST(CoreTestSuite::TestSerializedDataBlockClone)
	B3D_ADD_TEST(CoreTestSuite::TestSerializedObject)
	B3D_ADD_TEST(CoreTestSuite::TestReadOnlySerialization)
	B3D_ADD_TEST(CoreTestSuite::TestRTTIObjectWrapperComparison)
	B3D_ADD_TEST(CoreTestSuite::TestRTTIObjectWrapperFieldFilter)
	B3D_ADD_TEST(CoreTestSuite::TestBinaryDelta)
	B3D_ADD_TEST(CoreTestSuite::TestBinaryDeltaDerivedObject)
	B3D_ADD_TEST(CoreTestSuite::TestFindResourceDependencies)
	B3D_ADD_TEST(CoreTestSuite::TestPersistentCacheLockedEntry)
	B3D_ADD_TEST(CoreTestSuite::TestPersistentCacheVersion)
	B3D_ADD_TEST(CoreTestSuite::TestShaderParameterDescription)
	B3D_ADD_TEST(CoreTestSuite::TestShaderReflection)
	B3D_ADD_TEST(CoreTestSuite::TestShaderRegistryCacheVersion)
#if !B3D_PLATFORM_PS5
	B3D_ADD_TEST(CoreTestSuite::TestMaterialParameterAdapterCompilation)
	B3D_ADD_TEST(CoreTestSuite::TestMaterialParameterAdapterQueuedUpload)
	B3D_ADD_TEST(CoreTestSuite::TestMaterialLoadedBeforeShader)
	B3D_ADD_TEST(CoreTestSuite::TestShaderReflectionCompilation)
	B3D_ADD_TEST(CoreTestSuite::TestRayTracingShaderCompilation)
	B3D_ADD_TEST(CoreTestSuite::TestShaderLanguageDefines)
#endif
#if B3D_PLATFORM_MACOS
	B3D_ADD_TEST(CoreTestSuite::TestMacOSDesktopInput)
#endif

	// TODO - Add unit test for binary cloner test that restores external references
}

#if B3D_PLATFORM_MACOS
void CoreTestSuite::TestMacOSDesktopInput()
{
	Input& input = Input::Instance();
	RenderWindow& window = *GetApplication().GetPrimaryWindow();

	// Desktop input is intentionally disabled without a native window (headless runs), so there's nothing to test.
	if(window.GetPlatformWindowHandle() == 0)
		return;

	RenderWindowManager& windows = RenderWindowManager::Instance();
	windows.OnFocusGained(window);
	input.TriggerCallbacks();
	B3D_TEST_ASSERT(input.GetDeviceCount(InputDevice::Keyboard) == 1);
	B3D_TEST_ASSERT(input.GetDeviceCount(InputDevice::Mouse) == 1);

	u32 pressCount = 0;
	u32 releaseCount = 0;
	HEvent pressed = input.OnButtonDown.Connect([&pressCount](const ButtonEvent&) { pressCount++; });
	HEvent released = input.OnButtonUp.Connect([&releaseCount](const ButtonEvent&) { releaseCount++; });
	ScopeGuard disconnect([&pressed, &released, &windows, &window, &input]()
	{
		pressed.Disconnect();
		released.Disconnect();
		windows.OnFocusLost(window);
		input.TriggerCallbacks();
		windows.OnFocusGained(window);
	});

	MacOSPlatform::OnButtonChanged(ButtonCode::A, true, 1000); // Physical A key
	MacOSPlatform::OnButtonChanged(ButtonCode::A, true, 1001); // Repeat
	MacOSPlatform::OnButtonChanged(ButtonCode::LeftShift, true, 1002); // Left Shift
	MacOSPlatform::OnButtonChanged(ButtonCode::RightShift, true, 1003); // Right Shift
	MacOSPlatform::OnButtonChanged(ButtonCode::LeftShift, false, 1004);
	MacOSPlatform::OnButtonChanged(ButtonCode::ArrowUp, true, 1005); // Up arrow
	MacOSPlatform::OnButtonChanged(ButtonCode::Numpad1, true, 1006); // Keypad 1
	MacOSPlatform::OnButtonChanged(ButtonCode::Unassigned, true, 1007); // Unsupported key
	MacOSPlatform::OnButtonChanged(ButtonCode::MouseButton4, true, 1008);
	input.TriggerCallbacks();
	B3D_TEST_ASSERT(pressCount == 6);
	B3D_TEST_ASSERT(releaseCount == 1);
	B3D_TEST_ASSERT(input.IsButtonHeld(ButtonCode::A));
	B3D_TEST_ASSERT(input.IsButtonUp(ButtonCode::LeftShift));
	B3D_TEST_ASSERT(input.IsButtonHeld(ButtonCode::RightShift));
	B3D_TEST_ASSERT(input.IsButtonHeld(ButtonCode::ArrowUp));
	B3D_TEST_ASSERT(input.IsButtonHeld(ButtonCode::Numpad1));
	B3D_TEST_ASSERT(input.IsButtonHeld(ButtonCode::MouseButton4));
	input.Update();
	B3D_TEST_ASSERT(!input.IsButtonHeld(ButtonCode::LeftShift));
	B3D_TEST_ASSERT(input.IsButtonHeld(ButtonCode::RightShift));

	windows.OnFocusLost(window);
	MacOSPlatform::OnButtonChanged(ButtonCode::S, true, 1009); // Ignore while unfocused
	MacOSPlatform::OnMouseMoved(0.0f, 0.0f, 10.0f);
	input.Update();
	input.TriggerCallbacks();
	B3D_TEST_ASSERT(releaseCount == 6);
	B3D_TEST_ASSERT(pressCount == 6);
	B3D_TEST_ASSERT(!input.IsButtonHeld(ButtonCode::A));
	B3D_TEST_ASSERT(!input.IsButtonHeld(ButtonCode::RightShift));
	B3D_TEST_ASSERT(!input.IsButtonHeld(ButtonCode::MouseButton4));
	B3D_TEST_ASSERT(input.GetAxisValue((u32)InputAxis::MouseZ) == 0.0f);

	windows.OnFocusGained(window);
	MacOSPlatform::OnMouseMoved(0.0f, 0.0f, 0.75f);
	MacOSPlatform::OnMouseMoved(0.0f, 0.0f, 0.75f);
	input.Update();
	B3D_TEST_ASSERT(input.GetAxisValue((u32)InputAxis::MouseZ) == 1.0f);
	MacOSPlatform::OnMouseMoved(0.0f, 0.0f, 0.5f);
	input.Update();
	B3D_TEST_ASSERT(input.GetAxisValue((u32)InputAxis::MouseZ) == 1.0f);
}
#endif

void CoreTestSuite::TestPersistentCacheLockedEntry()
{
	const Path cacheFolder = FileSystem::GetTemporaryFolderPath() + (UUIDGenerator::GenerateRandom().ToString() + "/");
	ScopeGuard removeCache([&cacheFolder]() { FileSystem::Remove(cacheFolder, true); });
	const Path entryPath("entry");
	const TShared<PersistentCache> cache = PersistentCache::Create();
	cache->Initialize(cacheFolder);
	const TShared<PersistentCacheMetaData> value = B3DMakeShared<PersistentCacheMetaData>();
	value->Priority = PersistentCachePriority::Critical;
	B3D_TEST_ASSERT(cache->SetEntry(entryPath, value));

	const Path packagePath = cacheFolder + "PersistentCache/entry";
	const TShared<Package> originalPackage = Package::Load(packagePath);
	B3D_TEST_ASSERT(originalPackage != nullptr);
	const TShared<PersistentCacheMetaData> originalMetaData = B3DRTTICast<PersistentCacheMetaData>(originalPackage->GetResourceMetaData(entryPath)->AdditionalMetaData);
	originalMetaData->LastUsedTimestamp = 0;

	TShared<DataStream> lockedStream = FileSystem::OpenFile(packagePath, FileAccessFlag::Read | FileAccessFlag::Write);
	B3D_TEST_ASSERT(lockedStream != nullptr);
	B3D_TEST_ASSERT(originalPackage->SaveMetaData(lockedStream));

	const TShared<PersistentCache> reopenedCache = PersistentCache::Create();
	{
		LoggingScope logScope(*this);
		logScope.IgnoreError("Failed to acquire shared lock on file");
		logScope.IgnoreError("Failed to open file");
		logScope.ExpectWarning("Failed to open file");
		logScope.ExpectError("Skipping unavailable cache package");
		logScope.ExpectError("Deferring metadata update for unavailable cache package");
		logScope.ExpectError("Failed retrieving cache entry");

		reopenedCache->Initialize(cacheFolder);
		B3D_TEST_ASSERT(reopenedCache->TryGetEntry(entryPath) == nullptr);
		B3D_TEST_ASSERT(cache->TryGetEntry(entryPath) == nullptr);
		cache->Update();
	}

	B3D_TEST_ASSERT(lockedStream->Close());
	lockedStream = nullptr;
	cache->Update();
	const TShared<Package> updatedPackage = Package::Load(packagePath);
	B3D_TEST_ASSERT(updatedPackage != nullptr);
	const TShared<PersistentCacheMetaData> updatedMetaData = B3DRTTICast<PersistentCacheMetaData>(updatedPackage->GetResourceMetaData(entryPath)->AdditionalMetaData);
	B3D_TEST_ASSERT(updatedMetaData->LastUsedTimestamp != 0);

	reopenedCache->Initialize(cacheFolder);
	const TShared<PersistentCacheMetaData> restoredValue = reopenedCache->TryGetEntry<PersistentCacheMetaData>(entryPath);
	B3D_TEST_ASSERT(restoredValue != nullptr);
	B3D_TEST_ASSERT(restoredValue->Priority == PersistentCachePriority::Critical);
}

void CoreTestSuite::TestPersistentCacheVersion()
{
	const Path cacheFolder = FileSystem::GetTemporaryFolderPath() + (UUIDGenerator::GenerateRandom().ToString() + "/");
	ScopeGuard removeCache([&cacheFolder]() { FileSystem::Remove(cacheFolder, true); });
	const Path entryPath("entry");
	const Path packagePath = cacheFolder + "PersistentCache/entry";
	const TShared<PersistentCache> cache = PersistentCache::Create();
	cache->Initialize(cacheFolder);
	B3D_TEST_ASSERT(cache->SetEntry(entryPath, B3DMakeShared<PersistentCacheMetaData>()));

	const TShared<Package> package = Package::Load(packagePath);
	B3D_TEST_ASSERT(package != nullptr);
	if(package == nullptr)
		return;

	const TShared<PersistentCacheMetaData> metaData = B3DRTTICast<PersistentCacheMetaData>(package->GetResourceMetaData(entryPath)->AdditionalMetaData);
	B3D_TEST_ASSERT(metaData != nullptr);
	if(metaData == nullptr)
		return;

	B3D_TEST_ASSERT(metaData->CacheVersion == PersistentCache::kVersion);
	metaData->CacheVersion = PersistentCache::kVersion - 1;
	const TShared<DataStream> stream = FileSystem::OpenFile(packagePath, FileAccessFlag::Read | FileAccessFlag::Write);
	B3D_TEST_ASSERT(package->SaveMetaData(stream));
	B3D_TEST_ASSERT(stream->Close());

	cache->Initialize(cacheFolder);
	B3D_TEST_ASSERT(!FileSystem::Exists(packagePath));
	B3D_TEST_ASSERT(cache->TryGetEntry(entryPath) == nullptr);
	B3D_TEST_ASSERT(cache->SetEntry(entryPath, B3DMakeShared<PersistentCacheMetaData>()));
	B3D_TEST_ASSERT(cache->TryGetEntry(entryPath) != nullptr);
}

void CoreTestSuite::TestAnimCurveIntegration()
{
	static constexpr float EPSILON = 0.0001f;

	// Construct some curves
	TAnimationCurve<float> curveConstant(
		{
			TKeyframe<float>{ 1.0f, 0.0f, 0.0f, 0.0f },
		});

	TAnimationCurve<float> curveLinear(
		{ TKeyframe<float>{ 0.0f, 0.0f, 1.0f, 0.0f },
		  TKeyframe<float>{ 1.0f, 1.0f, 0.0f, 1.0f } });

	TAnimationCurve<float> curveAcceleration(
		{ TKeyframe<float>{ -9.81f, 0.0f, 0.0f, 0.0f },
		  TKeyframe<float>{ -9.81f, 0.0f, 0.0f, 10.0f } });

	{
		TCurveIntegrationCache<float> cache;
		B3D_TEST_ASSERT(Math::ApproxEquals(curveConstant.EvaluateIntegrated(0.0f, cache), 0.0f, EPSILON));
		B3D_TEST_ASSERT(Math::ApproxEquals(curveConstant.EvaluateIntegrated(0.5f, cache), 0.5f, EPSILON));
		B3D_TEST_ASSERT(Math::ApproxEquals(curveConstant.EvaluateIntegrated(1.0f, cache), 1.0f, EPSILON));
	}

	{
		TCurveIntegrationCache<float> cache;
		B3D_TEST_ASSERT(Math::ApproxEquals(curveLinear.EvaluateIntegrated(0.0f, cache), 0.0f, EPSILON));
		B3D_TEST_ASSERT(Math::ApproxEquals(curveLinear.EvaluateIntegrated(0.5f, cache), 0.125f, EPSILON));
		B3D_TEST_ASSERT(Math::ApproxEquals(curveLinear.EvaluateIntegrated(1.0f, cache), 0.5f, EPSILON));
	}

	{
		TCurveIntegrationCache<float> cache;

		float times[] = { 0.0f, 0.5f, 1.0f };
		for(auto time : times)
		{
			B3D_TEST_ASSERT(Math::ApproxEquals(curveConstant.EvaluateIntegratedDouble(time, cache), EvaluatePosition(1.0f, 0.0f, time), EPSILON));
		}
	}

	{
		TCurveIntegrationCache<float> cache;

		float times[] = { 0.0f, 0.5f, 1.0f, 2.0f, 3.0f, 5.0f, 10.0f };
		for(auto time : times)
		{
			B3D_TEST_ASSERT(Math::ApproxEquals(curveAcceleration.EvaluateIntegrated(time, cache), EvaluateVelocity(-9.81f, time), EPSILON));
		}

		std::pair<float, float> range = curveAcceleration.CalculateRangeIntegrated(cache);
		B3D_TEST_ASSERT(Math::ApproxEquals(range.first, -98.1f, EPSILON));
		B3D_TEST_ASSERT(Math::ApproxEquals(range.second, 0.0f, EPSILON));
	}

	{
		TCurveIntegrationCache<float> cache;

		float times[] = { 0.0f, 0.5f, 1.0f, 2.0f, 3.0f, 5.0f, 10.0f };
		for(auto time : times)
		{
			B3D_TEST_ASSERT(Math::ApproxEquals(curveAcceleration.EvaluateIntegratedDouble(time, cache), EvaluatePosition(-9.81f, 0.0f, time), EPSILON));
		}

		std::pair<float, float> range = curveAcceleration.CalculateRangeIntegratedDouble(cache);
		B3D_TEST_ASSERT(Math::ApproxEquals(range.first, -490.5f, EPSILON));
		B3D_TEST_ASSERT(Math::ApproxEquals(range.second, 0.0f, EPSILON));
	}
}

void CoreTestSuite::TestLookupTable()
{
	static constexpr float EPSILON = 0.001f;

	TAnimationCurve<Vector3> curve({
		TKeyframe<Vector3>{ Vector3(0.0f, 0.0f, 0.0f), Vector3::kZero, Vector3::kOne, 0.0f },
		TKeyframe<Vector3>{ Vector3(5.0f, 3.0f, 10.0f), Vector3::kOne, Vector3::kZero, 10.0f },
	});

	Vector3Distribution dist = curve;
	auto lookupTable = dist.ToLookupTable(128);

	for(u32 i = 0; i < 10; i++)
	{
		const float* left;
		const float* right;
		float lerp;

		float t = (i / 9.0f) * 1.0f;
		lookupTable.Evaluate(t, left, right, lerp);

		Vector3* leftVec = (Vector3*)left;
		Vector3* rightVec = (Vector3*)right;

		Vector3 valueLookup = Vector3::Lerp(lerp, *leftVec, *rightVec);
		Vector3 valueCurve = curve.Evaluate(t);

		for(u32 j = 0; j < 3; j++)
			B3D_TEST_ASSERT(Math::ApproxEquals(valueLookup[j], valueCurve[j], EPSILON));
	}
}

void CoreTestSuite::TestBinarySerialization()
{
	const TShared<UnitTestSerializationObjectA> object = UnitTestSerializationObjectA::CreateVariantB();

	TShared<MemoryDataStream> stream = B3DMakeShared<MemoryDataStream>();
	BinarySerializer serializer;
	serializer.Encode(object.get(), stream, BinarySerializerFlag::None);

	stream->Seek(0);

	const TShared<UnitTestSerializationObjectA> deserializedObject = B3DRTTICast<UnitTestSerializationObjectA>(serializer.Decode(stream, (u32)stream->Size()));
	UnitTestSerializationHelpers::TestAssertObjectsMatch(*this, object, deserializedObject, false);
}

void CoreTestSuite::TestDataBlockSerialization()
{
	// Round-trip an object carrying a data block through a MemoryDataStream. This exercises the serializer's in-memory
	// data-block decode path and verifies the stream handed to the RTTI setter reports the correct Size() (the fix for
	// the MemoryDataStream capacity-constructor leaving Size() == 0).
	const TShared<UnitTestSerializationObjectB> object = B3DMakeShared<UnitTestSerializationObjectB>();
	object->IntA = 42;
	object->StrA = "data-block";
	object->DataBlock = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };

	TShared<MemoryDataStream> stream = B3DMakeShared<MemoryDataStream>();
	BinarySerializer serializer;
	serializer.Encode(object.get(), stream, BinarySerializerFlag::None);

	stream->Seek(0);

	const TShared<UnitTestSerializationObjectB> deserializedObject = B3DRTTICast<UnitTestSerializationObjectB>(serializer.Decode(stream, (u32)stream->Size()));

	B3D_TEST_ASSERT(deserializedObject != nullptr);
	B3D_TEST_ASSERT(deserializedObject->IntA == object->IntA);
	B3D_TEST_ASSERT(deserializedObject->StrA == object->StrA);
	B3D_TEST_ASSERT(deserializedObject->DataBlock == object->DataBlock);
	B3D_TEST_ASSERT(deserializedObject->DataBlockStreamSize == (u32)object->DataBlock.size());
}

/**
 * Decodes the object that starts at @p startOffset in @p bytes and ends where they end. If @p filePath isn't empty, the bytes are written to
 * that file and decoded from it, otherwise they are decoded from memory.
 */
static TShared<IReflectable> DecodeFromBytes(const Vector<u8>& bytes, size_t startOffset, BinarySerializerFlags flags, const TShared<RTTISchema>& schema, const Path& filePath)
{
	TShared<DataStream> stream;
	if(filePath.IsEmpty())
	{
		stream = B3DMakeShared<MemoryDataStream>(bytes.size());
		memcpy(std::static_pointer_cast<MemoryDataStream>(stream)->Data(), bytes.data(), bytes.size());
	}
	else
	{
		const TShared<DataStream> outputStream = FileSystem::CreateAndOpenFile(filePath);
		outputStream->Write(bytes.data(), bytes.size());
		outputStream->Close();

		stream = FileSystem::OpenFile(filePath);
	}

	stream->Seek(startOffset);

	BinarySerializer serializer;
	return serializer.Decode(stream, (u32)(bytes.size() - startOffset), flags, nullptr, schema);
}

/** Creates @p byteCount bytes that don't repeat nearby, so a search for them in encoded data finds the right place. */
static Vector<u8> CreateDataBlock(u32 byteCount)
{
	Vector<u8> dataBlock(byteCount);
	for(u32 byteIndex = 0; byteIndex < byteCount; ++byteIndex)
		dataBlock[byteIndex] = (u8)(1 + byteIndex * 7);

	return dataBlock;
}

void CoreTestSuite::TestDataBlockAlignment()
{
	const Path filePath = FileSystem::GetTemporaryFolderPath() + ("b3d-data-block-alignment-" + UUIDGenerator::GenerateRandom().ToString());
	ScopeGuard removeFile([&filePath]() { FileSystem::Remove(filePath, false); });

	const TShared<UnitTestSerializationObjectB> object = B3DMakeShared<UnitTestSerializationObjectB>();
	object->DataBlock = CreateDataBlock(100);

	const TShared<RTTISchema>& schema = object->GetRtti()->GetSchema();

	// Encodes the object after other bytes of the stream, and returns all bytes of the stream
	const auto fnEncode = [&](size_t startOffset, BinarySerializerFlags flags, bool useFile)
	{
		const TShared<DataStream> stream = useFile ? FileSystem::CreateAndOpenFile(filePath) : B3DMakeShared<MemoryDataStream>();

		const Vector<u8> precedingBytes(startOffset, 0xFF);
		stream->Write(precedingBytes.data(), precedingBytes.size());

		BinarySerializer serializer;
		B3D_TEST_ASSERT(serializer.Encode(object.get(), stream, flags))

		TShared<DataStream> inputStream = stream;
		if(useFile)
		{
			stream->Close();
			inputStream = FileSystem::OpenFile(filePath);
		}

		Vector<u8> bytes(inputStream->Size());
		inputStream->Seek(0);
		inputStream->Read(bytes.data(), bytes.size());
		return bytes;
	};

	const auto fnTestDecode = [&](const Vector<u8>& bytes, size_t startOffset, BinarySerializerFlags flags, bool useFile)
	{
		const TShared<UnitTestSerializationObjectB> decodedObject = B3DRTTICast<UnitTestSerializationObjectB>(DecodeFromBytes(bytes, startOffset, flags, schema, useFile ? filePath : Path::kBlank));
		B3D_TEST_ASSERT(decodedObject != nullptr && *decodedObject == *object)
	};

	for(const u32 alignment : { 1, 512, 4096 })
	{
		object->DataBlockAlignment = alignment;

		// The longer string doesn't fit the encoder's buffer, so it's written to the stream before the data block is encoded
		for(const u32 stringLength : { 4, 5000 })
		{
			object->StrA = String(stringLength, 's');

			for(const BinarySerializerFlag flag : { BinarySerializerFlag::None, BinarySerializerFlag::NoMeta })
			{
				for(const size_t startOffset : { 0, 1, 3000, 4096 })
				{
					for(const bool useFile : { false, true })
					{
						const Vector<u8> bytes = fnEncode(startOffset, flag, useFile);

						const auto dataBlock = std::search(bytes.begin(), bytes.end(), object->DataBlock.begin(), object->DataBlock.end());
						B3D_TEST_ASSERT(dataBlock != bytes.end())
						B3D_TEST_ASSERT((dataBlock - bytes.begin()) % alignment == 0)

						fnTestDecode(bytes, startOffset, flag, useFile);

						Vector<u8> movedBytes(3, 0xFF);
						movedBytes.insert(movedBytes.end(), bytes.begin() + startOffset, bytes.end());
						fnTestDecode(movedBytes, 3, flag, useFile);
					}
				}
			}
		}
	}
}

void CoreTestSuite::TestDataBlockOfUnknownField()
{
	const TShared<UnitTestSerializationObjectA> object = UnitTestSerializationObjectA::CreateVariantB();
	object->ObjA.DataBlock = CreateDataBlock(100);
	object->ObjA.DataBlockAlignment = 512;

	const TShared<MemoryDataStream> stream = B3DMakeShared<MemoryDataStream>();
	BinarySerializer serializer;
	B3D_TEST_ASSERT(serializer.Encode(object.get(), stream, BinarySerializerFlag::None))

	Vector<u8> bytes(stream->Data(), stream->Data() + stream->Size());
	const auto fnTestDecode = [&]()
	{
		const TShared<UnitTestSerializationObjectA> decodedObject = B3DRTTICast<UnitTestSerializationObjectA>(DecodeFromBytes(bytes, 0, BinarySerializerFlag::None, nullptr, Path::kBlank));
		B3D_TEST_ASSERT(decodedObject != nullptr)
		if(decodedObject != nullptr)
			UnitTestSerializationHelpers::TestAssertObjectsMatch(*this, object, decodedObject, false);
	};

	fnTestDecode();

	// Meta-data of the data block field, with the field's ID in the last two bytes, followed by the size of the data block
	const Vector<u8> encodedField = { 0x08, 0x01, 0x02, 0x00, 100, 0, 0, 0 };
	const auto field = std::search(bytes.begin(), bytes.end(), encodedField.begin(), encodedField.end());
	B3D_TEST_ASSERT(field != bytes.end())
	if(field == bytes.end())
		return;

	field[2] = 0xAA;
	object->ObjA.DataBlock.clear();
	fnTestDecode();
}

void CoreTestSuite::TestDataBlockWithoutPadding()
{
	// Object created below, encoded before data blocks were stored with padding
	const Vector<u8> bytes =
	{
		0x05, 0x00, 0x00, 0x00, 0xE0, 0x04, 0x00, 0x00, 0x20, 0x00, 0x01, 0x00, 0x0E, 0x00, 0x00, 0x00, 0x64, 0x61, 0x74, 0x61, 0x2D, 0x62, 0x6C, 0x6F,
		0x63, 0x6B, 0x00, 0x04, 0x00, 0x00, 0x2A, 0x00, 0x00, 0x00, 0x08, 0x00, 0x02, 0x00, 0x0A, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06,
		0x07, 0x08, 0x09, 0x0A,
	};

	const Path filePath = FileSystem::GetTemporaryFolderPath() + ("b3d-data-block-without-padding-" + UUIDGenerator::GenerateRandom().ToString());
	ScopeGuard removeFile([&filePath]() { FileSystem::Remove(filePath, false); });

	UnitTestSerializationObjectB object;
	object.IntA = 42;
	object.StrA = "data-block";
	object.DataBlock = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };

	for(const Path& path : { Path::kBlank, filePath })
	{
		const TShared<UnitTestSerializationObjectB> decodedObject = B3DRTTICast<UnitTestSerializationObjectB>(DecodeFromBytes(bytes, 0, BinarySerializerFlag::None, nullptr, path));
		B3D_TEST_ASSERT(decodedObject != nullptr && *decodedObject == object)
	}
}

void CoreTestSuite::TestDataBlockEncodedCallback()
{
	// The child object is stored inline in its parent, after the preceding bytes, so the reported location must count from the start of the stream
	const TShared<UnitTestSerializationObjectA> object = B3DMakeShared<UnitTestSerializationObjectA>();
	UnitTestSerializationObjectB& childObject = object->ObjA;
	childObject.DataBlock = CreateDataBlock(100);
	childObject.DataBlockAlignment = 512;

	// The longer string doesn't fit the encoder's buffer, so it's written to the stream before the data block is encoded
	for(const u32 stringLength : { 4, 5000 })
	{
		childObject.StrA = String(stringLength, 's');

		for(const BinarySerializerFlag flag : { BinarySerializerFlag::None, BinarySerializerFlag::NoMeta })
		{
			for(const size_t startOffset : { 0, 3 })
			{
				childObject.EncodedDataBlocks.clear();

				const TShared<MemoryDataStream> stream = B3DMakeShared<MemoryDataStream>();
				const Vector<u8> precedingBytes(startOffset, 0xFF);
				stream->Write(precedingBytes.data(), precedingBytes.size());

				BinarySerializer serializer;
				B3D_TEST_ASSERT(serializer.Encode(object.get(), stream, flag))

				B3D_TEST_ASSERT(childObject.EncodedDataBlocks.size() == 1)
				if(childObject.EncodedDataBlocks.size() != 1)
					return;

				const RTTIEncodedField& encodedDataBlock = childObject.EncodedDataBlocks[0];
				const u64 dataBlockEnd = encodedDataBlock.BitOffset + encodedDataBlock.BitCount;
				B3D_TEST_ASSERT(encodedDataBlock.BitOffset % (512 * 8) == 0 && dataBlockEnd <= (u64)stream->Size() * 8)
				B3D_TEST_ASSERT(encodedDataBlock.BitCount == childObject.DataBlock.size() * 8)
				B3D_TEST_ASSERT(memcmp(stream->Data() + encodedDataBlock.BitOffset / 8, childObject.DataBlock.data(), childObject.DataBlock.size()) == 0)
			}
		}
	}

	childObject.EncodedDataBlocks.clear();
	B3D_TEST_ASSERT(SerializedObject::Create(*object) != nullptr)
	B3D_TEST_ASSERT(childObject.EncodedDataBlocks.empty())
}

void CoreTestSuite::TestSerializedDataBlockClone()
{
	static constexpr u32 kOffset = 4;
	static constexpr u32 kSize = 8;

	const TShared<MemoryDataStream> sourceStream = B3DMakeShared<MemoryDataStream>(kOffset + kSize);
	for(u32 byteIndex = 0; byteIndex < kOffset + kSize; byteIndex++)
		sourceStream->Data()[byteIndex] = (u8)(byteIndex + 1);

	const TShared<SerializedDataBlock> source = B3DMakeShared<SerializedDataBlock>();
	source->Stream = sourceStream;
	source->Offset = kOffset;
	source->Size = kSize;

	const TShared<SerializedDataBlock> clone = std::static_pointer_cast<SerializedDataBlock>(source->Clone(true));
	const TShared<MemoryDataStream> cloneStream = std::static_pointer_cast<MemoryDataStream>(clone->Stream);
	B3D_TEST_ASSERT(clone->Offset == 0);
	B3D_TEST_ASSERT(cloneStream->Size() == kSize);
	B3D_TEST_ASSERT(memcmp(cloneStream->Data(), sourceStream->Data() + kOffset, kSize) == 0);

	// Hashing and comparing read through non-owning clones of the stream, which only see the size it reports
	const TShared<SerializedDataBlock> secondClone = std::static_pointer_cast<SerializedDataBlock>(clone->Clone(true));
	B3D_TEST_ASSERT(clone->Equals(secondClone));
	B3D_TEST_ASSERT(clone->CalculateHash() == secondClone->CalculateHash());

	std::static_pointer_cast<MemoryDataStream>(secondClone->Stream)->Data()[0] ^= 0xFF;
	B3D_TEST_ASSERT(!clone->Equals(secondClone));
}

void CoreTestSuite::TestSerializedObject()
{
	const TShared<UnitTestSerializationObjectA> object = UnitTestSerializationObjectA::CreateVariantB();

	const TShared<SerializedObject> serializedObject = SerializedObject::Create(*object);
	RTTIOperationEngineContext rttiOperationContext;
	const TShared<UnitTestSerializationObjectA> deserializedObject = B3DRTTICast<UnitTestSerializationObjectA>(serializedObject->Decode(rttiOperationContext));

	UnitTestSerializationHelpers::TestAssertObjectsMatch(*this, object, deserializedObject, false);
}

void CoreTestSuite::TestReadOnlySerialization()
{
	static constexpr u32 kReadOnlyFieldId = 3;
	static constexpr u32 kReadOnlyDefaultValue = 100;
	static constexpr u32 kReadOnlyStoredValue = 200;

	const TShared<UnitTestSerializationObjectB> object = B3DMakeShared<UnitTestSerializationObjectB>();
	object->ReadOnlyValue = kReadOnlyStoredValue;

	const TShared<SerializedObject> serializedObject = SerializedObject::Create(*object);
	B3D_TEST_ASSERT(serializedObject->SubObjects.size() == 1)
	B3D_TEST_ASSERT(serializedObject->SubObjects[0].FieldEntries.find(kReadOnlyFieldId) == serializedObject->SubObjects[0].FieldEntries.end())

	const TShared<RTTISchema>& schema = object->GetRtti()->GetSchema();
	const auto readOnlySchema = std::find_if(schema->FieldSchemas.begin(), schema->FieldSchemas.end(), [](const RTTIFieldSchema& fieldSchema)
	{
		return fieldSchema.Id == kReadOnlyFieldId;
	});
	B3D_TEST_ASSERT(readOnlySchema == schema->FieldSchemas.end())

	TShared<MemoryDataStream> binaryStream = B3DMakeShared<MemoryDataStream>();
	BinarySerializer serializer;
	serializer.Encode(object.get(), binaryStream, BinarySerializerFlag::None);

	binaryStream->Seek(0);
	const TShared<UnitTestSerializationObjectB> binaryObject = B3DRTTICast<UnitTestSerializationObjectB>(serializer.Decode(binaryStream, (u32)binaryStream->Size()));
	B3D_TEST_ASSERT(binaryObject->ReadOnlyValue == kReadOnlyDefaultValue)

	TShared<MemoryDataStream> noMetaStream = B3DMakeShared<MemoryDataStream>();
	serializer.Encode(object.get(), noMetaStream, BinarySerializerFlag::NoMeta);

	noMetaStream->Seek(0);
	const TShared<UnitTestSerializationObjectB> noMetaObject = B3DRTTICast<UnitTestSerializationObjectB>(serializer.Decode(noMetaStream, (u32)noMetaStream->Size(), BinarySerializerFlag::NoMeta, nullptr, schema));
	B3D_TEST_ASSERT(noMetaObject->ReadOnlyValue == kReadOnlyDefaultValue)

	TShared<SerializedPlainData> legacyReadOnlyData = B3DMakeShared<SerializedPlainData>();
	legacyReadOnlyData->Value = static_cast<u8*>(B3DAllocate(sizeof(kReadOnlyStoredValue)));
	legacyReadOnlyData->Size = sizeof(kReadOnlyStoredValue);
	legacyReadOnlyData->OwnsMemory = true;
	memcpy(legacyReadOnlyData->Value, &kReadOnlyStoredValue, sizeof(kReadOnlyStoredValue));

	SerializedField legacyReadOnlyField;
	legacyReadOnlyField.FieldId = kReadOnlyFieldId;
	legacyReadOnlyField.Value = legacyReadOnlyData;
	serializedObject->SubObjects[0].FieldEntries[kReadOnlyFieldId] = std::move(legacyReadOnlyField);

	RTTIOperationEngineContext deserializeContext;
	const TShared<UnitTestSerializationObjectB> legacyObject = B3DRTTICast<UnitTestSerializationObjectB>(serializedObject->Decode(deserializeContext));
	B3D_TEST_ASSERT(legacyObject->ReadOnlyValue == kReadOnlyStoredValue)

	const TShared<UnitTestSerializationObjectB> originalObject = B3DMakeShared<UnitTestSerializationObjectB>();
	const TShared<UnitTestSerializationObjectB> modifiedObject = B3DMakeShared<UnitTestSerializationObjectB>();
	modifiedObject->ReadOnlyValue = kReadOnlyStoredValue;

	RTTIOperationEngineContext deltaContext;
	IDeltaHandler& deltaHandler = originalObject->GetRtti()->GetDeltaHandler();
	const TShared<SerializedObject> delta = deltaHandler.GenerateDelta(originalObject, modifiedObject, deltaContext);
	B3D_TEST_ASSERT(delta == nullptr)
}

void CoreTestSuite::TestRTTIObjectWrapperComparison()
{
	static constexpr u32 kComparedFieldId = 0;

	const TShared<UnitTestSerializationObjectB> object = B3DMakeShared<UnitTestSerializationObjectB>();
	const TShared<SerializedObject> serializedObject = SerializedObject::Create(*object);
	const TShared<ISerialized>& serializedField = serializedObject->SubObjects[0].FieldEntries.at(kComparedFieldId).Value;

	FrameAllocator& allocator = GetFrameAllocator();
	FrameAllocatorScope allocatorScope(&allocator);

	const RTTIObjectWrapper::Value<false> serializedValue(0, serializedField, &allocator);
	bool compared = false;
	bool liveToSerializedModified = true;
	bool serializedToLiveModified = true;

	RTTIObjectWrapper::Object<true> wrappedObject(object.get(), object->GetRtti(), &allocator);
	RTTIObjectWrapper::IterateFieldValues(wrappedObject, RTTIOperationType::DeltaGenerate,
		[&](const RTTIFieldSchema&, const RTTIObjectWrapper::Value<true>& value)
		{
			const RTTIObjectWrapper::Value<true> liveValue = value.GetTupleElement(0);
			liveToSerializedModified = liveValue.ComparePlain(serializedValue);
			serializedToLiveModified = serializedValue.ComparePlain(liveValue);
			compared = true;
		},
		[](const RTTIFieldSchema& fieldSchema)
		{
			return fieldSchema.Id == kComparedFieldId;
		});

	B3D_TEST_ASSERT(compared)
	B3D_TEST_ASSERT(!liveToSerializedModified)
	B3D_TEST_ASSERT(!serializedToLiveModified)
}

void CoreTestSuite::TestRTTIObjectWrapperFieldFilter()
{
	static constexpr u32 kFilteredFieldId = 1;
	static constexpr u32 kFieldAfterFilterId = 3;

	const TShared<UnitTestSerializationObjectB> object = B3DMakeShared<UnitTestSerializationObjectB>();
	FrameAllocator& allocator = GetFrameAllocator();
	FrameAllocatorScope allocatorScope(&allocator);

	bool visitedFilteredField = false;
	bool visitedFieldAfterFilter = false;

	RTTIObjectWrapper::Object<true> wrappedObject(object.get(), object->GetRtti(), &allocator);
	RTTIObjectWrapper::IterateFieldValues(wrappedObject, RTTIOperationType::GatherReferences,
		[&](const RTTIFieldSchema& fieldSchema, const RTTIObjectWrapper::Value<true>&)
		{
			visitedFilteredField |= fieldSchema.Id == kFilteredFieldId;
			visitedFieldAfterFilter |= fieldSchema.Id == kFieldAfterFilterId;
		},
		[](const RTTIFieldSchema& fieldSchema)
		{
			return fieldSchema.Id != kFilteredFieldId;
		});

	B3D_TEST_ASSERT(!visitedFilteredField)
	B3D_TEST_ASSERT(visitedFieldAfterFilter)
}

void CoreTestSuite::TestBinaryDelta()
{
	const TShared<UnitTestSerializationObjectA> objectA = UnitTestSerializationObjectA::CreateVariantA();
	const TShared<UnitTestSerializationObjectA> objectB = UnitTestSerializationObjectA::CreateVariantB();

	const TShared<SerializedObject> serializedObjectA = SerializedObject::Create(*objectA.get());
	const TShared<SerializedObject> serializedObjectB = SerializedObject::Create(*objectB.get());

	IDeltaHandler& deltaHandler = objectA->GetRtti()->GetDeltaHandler();
	RTTIOperationEngineContext generateDeltaRTTIOperationContext;
	TShared<SerializedObject> delta = deltaHandler.GenerateDelta(serializedObjectA, serializedObjectB, generateDeltaRTTIOperationContext);

	RTTIOperationEngineContext applyDeltaRTTIOperationContext;
	deltaHandler.ApplyDelta(objectA, delta, applyDeltaRTTIOperationContext);

	UnitTestSerializationHelpers::TestAssertObjectsMatch(*this, objectA, objectB, true);
}

void CoreTestSuite::TestBinaryDeltaDerivedObject()
{
	const HPlainText resource = PlainText::Create(L"text");

	const TShared<UnitTestSerializationObjectC> derivedObject = B3DMakeShared<UnitTestSerializationObjectC>();
	derivedObject->IntA = 7;
	derivedObject->Resource = resource;

	const TShared<UnitTestSerializationObjectA> original = B3DMakeShared<UnitTestSerializationObjectA>();
	const TShared<UnitTestSerializationObjectA> modified = B3DMakeShared<UnitTestSerializationObjectA>();
	original->ObjPtrD = nullptr;
	modified->ObjPtrD = derivedObject;

	IDeltaHandler& deltaHandler = original->GetRtti()->GetDeltaHandler();
	RTTIOperationEngineContext generateDeltaContext;
	const TShared<SerializedObject> delta = deltaHandler.GenerateDelta(original, modified, generateDeltaContext);
	B3D_TEST_ASSERT(delta != nullptr)
	if(delta == nullptr)
		return;

	// Only the pointer differs. Unchanged map entries must be recognized as such.
	const bool hasSingleField = delta->SubObjects.size() == 1 && delta->SubObjects[0].FieldEntries.size() == 1;
	B3D_TEST_ASSERT(hasSingleField)
	if(!hasSingleField)
		return;

	const TShared<SerializedObject> objectDelta = B3DRTTICast<SerializedObject>(delta->SubObjects[0].FieldEntries.begin()->second.Value);
	B3D_TEST_ASSERT(objectDelta != nullptr)
	if(objectDelta == nullptr)
		return;

	B3D_TEST_ASSERT(objectDelta->GetRootTypeId() == TID_UnitTestSerializationObjectC)

	const TShared<UnitTestSerializationObjectC> decodedObject = B3DRTTICast<UnitTestSerializationObjectC>(objectDelta->Decode(generateDeltaContext));
	B3D_TEST_ASSERT(decodedObject != nullptr)
	if(decodedObject == nullptr)
		return;

	B3D_TEST_ASSERT(decodedObject->IntA == 7)
	B3D_TEST_ASSERT(decodedObject->Resource.GetId() == resource.GetId())
}

void CoreTestSuite::TestFindResourceDependencies()
{
	const HPlainText firstResource = PlainText::Create(L"first");
	const HPlainText secondResource = PlainText::Create(L"second");

	const TShared<UnitTestSerializationObjectC> firstObject = B3DMakeShared<UnitTestSerializationObjectC>();
	const TShared<UnitTestSerializationObjectC> secondObject = B3DMakeShared<UnitTestSerializationObjectC>();
	firstObject->Resource = firstResource;
	firstObject->Object = secondObject;
	secondObject->Resource = secondResource;
	secondObject->Object = firstObject;
	ScopeGuard breakCycle([&secondObject]() { secondObject->Object = nullptr; });

	const auto fnGetReferenceCount = [](const Vector<ResourceDependency>& dependencies, const HResource& resource)
	{
		for(const ResourceDependency& dependency : dependencies)
		{
			if(dependency.Resource.GetId() == resource.GetId())
				return dependency.ReferenceCount;
		}

		return 0u;
	};

	const Vector<ResourceDependency> cycleDependencies = Utility::FindResourceDependencies(*firstObject);
	B3D_TEST_ASSERT(cycleDependencies.size() == 2)
	B3D_TEST_ASSERT(fnGetReferenceCount(cycleDependencies, firstResource) == 1)
	B3D_TEST_ASSERT(fnGetReferenceCount(cycleDependencies, secondResource) == 1)

	const Vector<ResourceDependency> directDependencies = Utility::FindResourceDependencies(*firstObject, false);
	B3D_TEST_ASSERT(directDependencies.size() == 1)
	B3D_TEST_ASSERT(fnGetReferenceCount(directDependencies, firstResource) == 1)

	// An object referenced twice isn't a cycle, so both references count
	secondObject->Object = nullptr;
	const TShared<UnitTestSerializationObjectA> root = B3DMakeShared<UnitTestSerializationObjectA>();
	root->ObjPtrA = secondObject;
	root->ObjPtrB = secondObject;

	const Vector<ResourceDependency> sharedDependencies = Utility::FindResourceDependencies(*root);
	B3D_TEST_ASSERT(sharedDependencies.size() == 1)
	B3D_TEST_ASSERT(fnGetReferenceCount(sharedDependencies, secondResource) == 2)
}

#if B3D_PROFILING_ENABLED
void CoreTestSuite::TestTraceConsumers()
{
	const auto firstStream = B3DMakeShared<MemoryDataStream>();
	const auto secondStream = B3DMakeShared<MemoryDataStream>();
	const auto first = B3DMakeShared<TraceWriter>(firstStream, 0);
	const auto second = B3DMakeShared<TraceWriter>(secondStream, 0);

	GetDebug().GetLog().Flush();
	Trace trace;
	trace.SetFrame(42);
	B3D_TEST_ASSERT(trace.GetFrame() == 42)
	trace.AddConsumer(first);
	trace.AddConsumer(first);
	trace.AddConsumer(second);
	{
		Thread producer([&trace]()
		{
			for(u32 index = 0; index < 513; index++)
			{
				LogEntry entry("quote\"line\n\\end", LogVerbosity::Warning, "Category");
				trace.Record(TraceEvent(entry.Timestamp, entry.ThreadId, index, std::move(entry)));
			}
		});
		producer.WaitUntilComplete();
	}

	trace.Flush();
	trace.RemoveConsumer(first);
	trace.RemoveConsumer(second);

	B3D_TEST_ASSERT(!trace.IsRecording())
	B3D_TEST_ASSERT(firstStream->Tell() == secondStream->Tell())
	const StringView firstText((const char*)firstStream->Data(), firstStream->Tell());
	const StringView secondText((const char*)secondStream->Data(), secondStream->Tell());
	B3D_TEST_ASSERT(firstText == secondText)
	B3D_TEST_ASSERT(std::count(firstText.begin(), firstText.end(), '\n') == 513)
	B3D_TEST_ASSERT(firstText.find("quote\\\"line\\u000a\\\\end") != StringView::npos)
	B3D_TEST_ASSERT(firstText.find("\"frame\":512,") != StringView::npos)

	// A dispatched interval keeps its frame and owns the names even after the recording thread exits.
	const auto cpuStream = B3DMakeShared<MemoryDataStream>();
	const auto cpuWriter = B3DMakeShared<TraceWriter>(cpuStream, 0);
	GetTrace().AddConsumer(cpuWriter);
	Thread worker([]()
	{
		ProfilerCPU& cpuProfiler = GetProfilerCPU();
		cpuProfiler.BeginThread("TraceWorker", 42);
		String name = "Dynamically named scope";
		cpuProfiler.BeginSample(name.c_str());
		cpuProfiler.BeginSamplePrecise("Inner");
		cpuProfiler.EndSamplePrecise("Inner");
		cpuProfiler.EndSample(name.c_str());
		cpuProfiler.EndThread();
	});
	worker.WaitUntilComplete();

	GetTrace().Flush();
	GetTrace().RemoveConsumer(cpuWriter);
	const StringView cpuText((const char*)cpuStream->Data(), cpuStream->Tell());
	B3D_TEST_ASSERT(cpuText.find("\"frame\":42,\"type\":\"cpu\",\"name\":\"TraceWorker\",\"depth\":0") != StringView::npos)
	B3D_TEST_ASSERT(cpuText.find("\"name\":\"Dynamically named scope\",\"depth\":1") != StringView::npos)
	B3D_TEST_ASSERT(cpuText.find("\"name\":\"Inner\",\"depth\":2") != StringView::npos)
}

void CoreTestSuite::TestGpuClockCalibration()
{
	const u64 anchor = (1ull << 58) + 1;
	const GpuClockCalibration clock(anchor, 1000000, 2.5);
	B3D_TEST_ASSERT(clock.ToCpuTime(anchor) == 1000000ull)
	B3D_TEST_ASSERT(clock.ToCpuTime(anchor - 4) == 999990ull)
	B3D_TEST_ASSERT(clock.ToCpuTime(anchor + 4) == 1000010ull)
	B3D_TEST_ASSERT(!clock.ToCpuTime(anchor - 500000))

	const GpuClockCalibration shortCounter(3, 1000, 10.0, 32);
	B3D_TEST_ASSERT(shortCounter.ToCpuTime(0xFFFFFFFEu) == 950ull)
	B3D_TEST_ASSERT(shortCounter.ToCpuTime(0x100000004ull) == 1010ull)
	B3D_TEST_ASSERT(!shortCounter.ToCpuTime(0x80000003u))
	B3D_TEST_ASSERT(!GpuClockCalibration(0, 0, 0.0).ToCpuTime(1))

	// Fit a 0.25% clock difference across a counter wrap. A discontinuity must leave the nominal rate intact.
	const GpuClockCalibration previous(0xFFF00000, 1000000000, 10.0, 32);
	GpuClockCalibration next(2000000 - 0x100000, 1020050000, 10.0, 32);
	B3D_TEST_ASSERT(next.UpdateRate(previous))
	B3D_TEST_ASSERT(next.ToCpuTime(previous.GpuTicks) == previous.CpuTimeNs)
	GpuClockCalibration reset(next.GpuTicks, 1040000000, 10.0, 32);
	B3D_TEST_ASSERT(!reset.UpdateRate(previous))
	B3D_TEST_ASSERT(reset.NanosecondsPerTick == 10.0)
	GpuClockCalibration early(previous.GpuTicks + 1, previous.CpuTimeNs + 10, 10.0, 32);
	B3D_TEST_ASSERT(!early.UpdateRate(previous))

	GpuClockCalibration invalid(next.GpuTicks, next.CpuTimeNs, std::numeric_limits<double>::quiet_NaN(), 32);
	B3D_TEST_ASSERT(!invalid.UpdateRate(previous))
	B3D_TEST_ASSERT(!invalid.ToCpuTime(previous.GpuTicks))

	const auto results = B3DMakeShared<GpuProfilerResults>();
	results->Samples.Add(GpuProfilerSample());
	GpuProfilerSample& sample = results->Samples.Back();
	sample.Name = "Draw";
	sample.BeginTicks = anchor - 4;
	sample.EndTicks = anchor + 4;
	sample.TimeMs = 0.25f;

	// Without calibration the recording timestamp must never be used as the GPU start time.
	const TraceEvent event(900000, 1, 1, GpuTraceSample("Commands", results));
	const auto stream = B3DMakeShared<MemoryDataStream>();
	TraceWriter writer(stream, 0);
	writer.Consume(TArrayView<const TraceEvent>(&event, 1));
	const StringView uncalibrated((const char*)stream->Data(), stream->Tell());
	B3D_TEST_ASSERT(uncalibrated.find("\"durationNs\":250000,") != StringView::npos)
	B3D_TEST_ASSERT(uncalibrated.find("\"beginNs\"") == StringView::npos)
	B3D_TEST_ASSERT(uncalibrated.find("\"endNs\"") == StringView::npos)

	sample.BeginNs = clock.ToCpuTime(sample.BeginTicks);
	sample.EndNs = clock.ToCpuTime(sample.EndTicks);
	writer.Consume(TArrayView<const TraceEvent>(&event, 1));
	const StringView calibrated((const char*)stream->Data(), stream->Tell());
	B3D_TEST_ASSERT(calibrated.find("\"beginNs\":999990,\"endNs\":1000010,\"durationNs\":20,") != StringView::npos)
}
#endif

void CoreTestSuite::TestLogFlushPolicy()
{
	Debug debug;
	Vector<String> messages;
	HEvent connection = debug.GetLog().OnEntryCollected.Connect([&messages](const LogEntry& entry)
	{
		messages.push_back(entry.Message);
	});

	debug.Log("Startup", LogVerbosity::Log, "Test");
	B3D_TEST_ASSERT(messages.size() == 1 && messages[0] == "Startup")

	debug.SetLogRequiresExplicitFlush(true);
	debug.Log("Frame", LogVerbosity::Log, "Test");
	B3D_TEST_ASSERT(messages.size() == 1)
	debug.TriggerCallbacksInternal();
	B3D_TEST_ASSERT(messages.size() == 2 && messages[1] == "Frame")

	debug.Log("Last frame", LogVerbosity::Log, "Test");
	debug.SetLogRequiresExplicitFlush(false);
	B3D_TEST_ASSERT(messages.size() == 3 && messages[2] == "Last frame")
	debug.Log("Shutdown", LogVerbosity::Log, "Test");
	B3D_TEST_ASSERT(messages.size() == 4 && messages[3] == "Shutdown")
	connection.Disconnect();
}

void CoreTestSuite::TestLogQueueIsolation()
{
	// Debug constructs its log inside the engine. Alternate with a log constructed here on the same producer thread.
	Debug debug;
	Log& engineLog = debug.GetLog();
	Log localLog;
	engineLog.LogMessage("First", LogVerbosity::Log, "Queue");
	localLog.LogMessage("Local", LogVerbosity::Log, "Queue");
	engineLog.LogMessage("Last", LogVerbosity::Log, "Queue");

	LogEntry entry;
	B3D_TEST_ASSERT(localLog.GetUnreadEntry(entry) && entry.Message == "Local")
	B3D_TEST_ASSERT(!localLog.GetUnreadEntry(entry))
	B3D_TEST_ASSERT(engineLog.GetUnreadEntry(entry) && entry.Message == "First")
	B3D_TEST_ASSERT(engineLog.GetUnreadEntry(entry) && entry.Message == "Last")
	B3D_TEST_ASSERT(!engineLog.GetUnreadEntry(entry))
}

void CoreTestSuite::TestLogProducers()
{
	Log log;
	const auto fnProduce = [&log]()
	{
		for(u32 index = 0; index < 512; index++)
			log.LogMessage(ToString(index), LogVerbosity::Info, "Worker");
	};

	Thread first(fnProduce);
	Thread second(fnProduce);
	first.WaitUntilComplete();
	second.WaitUntilComplete();

	log.LogMessage("Remove", LogVerbosity::Warning, "Ignore");
	log.Clear("Ignore");

	LogEntry entry;
	u64 lastTimestamp = 0;
	u64 firstThread = 0;
	u32 firstIndex = 0;
	u32 secondIndex = 0;
	while(log.GetUnreadEntry(entry))
	{
		if(!firstThread)
			firstThread = entry.ThreadId;

		B3D_TEST_ASSERT(entry.Timestamp >= lastTimestamp)
		B3D_TEST_ASSERT(entry.Message == ToString(entry.ThreadId == firstThread ? firstIndex++ : secondIndex++))
		lastTimestamp = entry.Timestamp;
	}

	B3D_TEST_ASSERT(firstIndex == 512 && secondIndex == 512)
	B3D_TEST_ASSERT(log.GetEntries().size() == 1024)
	log.Clear();
	B3D_TEST_ASSERT(!log.GetLastEntry(entry))
}

void CoreTestSuite::TestBlockingCallAsYieldable()
{
	static constexpr u32 kTaskCount = 100000;

	std::atomic<u32> completedTaskCount{0};
	std::atomic<u32> blockingCallCount{0};
	std::atomic<bool> isStopRequested{false};
	std::atomic<bool> isResultValid{true};
	std::atomic<bool> isSchedulerBound{false};

	SchedulerCreateInformation createInformation;
	createInformation.InternalWorkerThreadCount = 2;
	createInformation.AffinityPolicy = B3DMakeShared<AnyOfThreadAffinityPolicy>(ThreadCoreMask::CreateAnyThreadMask());
	Scheduler scheduler(createInformation);

	scheduler.Post(SchedulerTask([&blockingCallCount, &isStopRequested, &isResultValid, &isSchedulerBound]()
	{
		do
		{
			const u32 expectedResult = blockingCallCount + 1;
			const u32 result = RunBlockingCallAsYieldable([&isSchedulerBound](u32 value)
			{
				if(Scheduler::Get() != nullptr)
					isSchedulerBound = true;

				return value + 1;
			}, blockingCallCount.load());

			if(result != expectedResult)
				isResultValid = false;

			blockingCallCount++;
		} while(!isStopRequested);
	}));

	for(u32 taskIndex = 0; taskIndex < kTaskCount; taskIndex++)
		scheduler.Post(SchedulerTask([&completedTaskCount]() { completedTaskCount++; }));

	// Fail instead of waiting forever if a task gets lost
	const auto timeout = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while(completedTaskCount < kTaskCount && std::chrono::steady_clock::now() < timeout)
		std::this_thread::yield();

	isStopRequested = true;
	while(blockingCallCount == 0)
		std::this_thread::yield();

	B3D_TEST_ASSERT(completedTaskCount == kTaskCount)
	B3D_TEST_ASSERT(isResultValid)
	B3D_TEST_ASSERT(!isSchedulerBound)
}

void CoreTestSuite::TestMemorySampling()
{
	B3D_TEST_ASSERT(Platform::GetProcessMemoryUsage().value_or(0) > 0)

#if B3D_PROFILING_ENABLED
	constexpr size_t kBytes = 4 * 1024 * 1024;
	const u64 before = MemoryCounter::GetAllocatedBytes();
	void* aligned = B3DAllocateAligned(kBytes, 256);
	void* normal = B3DAllocate(kBytes);
	void* aligned16 = B3DAllocateAligned16(kBytes);

	const MemoryTraceSample sample = MemoryTraceSample::Capture();
	B3D_TEST_ASSERT((uintptr_t)aligned % 256 == 0)
	B3D_TEST_ASSERT(sample.AllocatorBytes >= before + 2 * kBytes)
	B3D_TEST_ASSERT(sample.ResidentBytes.value_or(0) > 0)
	B3D_TEST_ASSERT(!sample.GpuMemoryBytes.has_value())

	Thread worker([aligned, normal, aligned16]()
	{
		B3DFreeAligned(aligned);
		B3DFree(normal);
		B3DFreeAligned16(aligned16);
	});
	worker.WaitUntilComplete();

	B3D_TEST_ASSERT(MemoryCounter::GetAllocatedBytes() + 2 * kBytes < sample.AllocatorBytes)
#endif
}
