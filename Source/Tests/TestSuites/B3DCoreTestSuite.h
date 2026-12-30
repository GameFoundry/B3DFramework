//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "Testing/B3DTestSuite.h"

namespace b3d
{
	class CoreTestSuite : public TestSuite
	{
	public:
		CoreTestSuite();

	private:
#if B3D_PROFILING_ENABLED
		void TestTraceConsumers();
		void TestGpuClockCalibration();
#endif
		void TestLogFlushPolicy();
		void TestLogQueueIsolation();
		void TestLogProducers();
		void TestMemorySampling();
		/** Verifies a scheduler runs every task posted to it while its tasks make blocking calls, and that none of them runs on the thread of a blocking call. */
		void TestBlockingCallAsYieldable();
		void TestAnimCurveIntegration();
		void TestLookupTable();
		void TestBinarySerialization();
		void TestDataBlockSerialization();
		/** Verifies a data block is aligned in the stream it's encoded to, and decodes correctly, also after its bytes move to another offset. */
		void TestDataBlockAlignment();
		/** Verifies the decoder skips an aligned data block whose field the type doesn't have, and decodes the fields after it. */
		void TestDataBlockOfUnknownField();
		/** Verifies data blocks encoded before they were stored with padding still decode. */
		void TestDataBlockWithoutPadding();
		/** Verifies a data block's encoded callback receives where the block was written, and is called only by the binary serializer. */
		void TestDataBlockEncodedCallback();
		void TestSerializedDataBlockClone();
		void TestSerializedObject();
		void TestReadOnlySerialization();
		void TestRTTIObjectWrapperComparison();
		void TestRTTIObjectWrapperFieldFilter();
		void TestBinaryDelta();
		/** Verifies a delta contains the derived fields of an object referenced through a pointer to its base type. */
		void TestBinaryDeltaDerivedObject();
		/** Verifies resources referenced by derived fields are found, and that the search ends when objects reference each other. */
		void TestFindResourceDependencies();
		void TestPersistentCacheLockedEntry();
		/** Verifies outdated cache packages are discarded and replaced at the same path. */
		void TestPersistentCacheVersion();
		/** Verifies merging defaults, aliases and attributes without mutating conflicting descriptions. */
		void TestShaderParameterDescription();
		/** Verifies shared shader descriptions, serialization of shader reflection, and loading of pass data saved per program type. */
		void TestShaderReflection();
		/** Verifies stable shader cache paths and cooked-store version metadata. */
		void TestShaderRegistryCacheVersion();
#if !B3D_PLATFORM_PS5
		/** Verifies adapter creation requires explicit variation compilation. */
		void TestMaterialParameterAdapterCompilation();
		/** Verifies that a parameter update isn't overwritten by an upload queued to its uniform buffer earlier. */
		void TestMaterialParameterAdapterQueuedUpload();
		/** Verifies that a material loaded before its shader applies its saved parameters once the shader loads. */
		void TestMaterialLoadedBeforeShader();
		/** Verifies BSL parameter merging and source metadata against compiled GPU programs. */
		void TestShaderReflectionCompilation();
		/** Verifies BSL ray tracing passes, inline tracing reflection and the error for passes mixing both kinds of entry points. */
		void TestRayTracingShaderCompilation();
		/**
		 * Verifies that BSL sees the define of the language it compiles for (VULKAN for vksl), and selects mixins with it, when variations
		 * are compiled with the shader and when they are compiled later.
		 */
		void TestShaderLanguageDefines();
#endif
#if B3D_PLATFORM_MACOS
		void TestMacOSDesktopInput();
#endif
	};
} // namespace b3d
