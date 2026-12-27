//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DGpuBackendTestSuite.h"
#include "Utility/B3DPushConstantShaderCompilationTest.h"
#include "Utility/B3DUnitTestGpuPipelines.h"
#include "Utility/B3DGpuBarrierTestUtility.h"
#include "CoreObject/B3DRenderThread.h"
#include "GpuBackend/B3DGpuBarriers.h"
#include "GpuBackend/Allocators/B3DGpuResource.h"
#include "GpuBackend/B3DGpuBackend.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "GpuBackend/B3DGpuBindlessHeap.h"
#include "GpuBackend/B3DGpuBindlessHeapPool.h"
#include "GpuBackend/B3DGpuCompletionTracker.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuSubmitThread.h"
#include "GpuBackend/B3DGpuTransferQueue.h"
#include "GpuBackend/B3DGpuAsyncUploader.h"
#include "GpuBackend/B3DGpuLoader.h"
#include "Image/B3DPixelUtility.h"
#include "FileSystem/B3DFileSystem.h"
#include "Utility/B3DUUID.h"
#include "GpuBackend/B3DGpuDeviceCapabilities.h"
#include "GpuBackend/B3DGpuMemoryDefragmenter.h"
#include "GpuBackend/B3DGpuSplitBarrier.h"
#include "GpuBackend/B3DGpuCommandBuffer.h"
#include "GpuBackend/B3DGpuBarrierValidator.h"
#include "GpuBackend/B3DGpuParameterSet.h"
#include "GpuBackend/B3DGpuParameterSetPool.h"
#include "GpuBackend/B3DGpuPipelineState.h"
#include "GpuBackend/B3DGpuWorkContext.h"
#include "GpuBackend/B3DGpuPipelineParameterLayout.h"
#include "GpuBackend/B3DGpuResourceTracker.h"
#include "GpuBackend/B3DGpuProgram.h"
#include "GpuBackend/B3DGpuProgramParameterDescription.h"
#include "GpuBackend/B3DGpuPushConstants.h"
#include "GpuBackend/B3DRenderTexture.h"
#include "GpuBackend/B3DGpuTransientResourceAllocator.h"
#include "Renderer/B3DRenderer.h"
#include "Material/B3DShaderCompiler.h"
#include "Material/B3DShaderReflection.h"
#include "Material/B3DShader.h"
#include "Material/B3DVariation.h"
#include "Material/B3DPass.h"
#include "Serialization/B3DBinarySerializer.h"
#include "FileSystem/B3DDataStream.h"
#include "String/B3DStringFormat.h"
#include "Utility/B3DResult.h"

#include <thread>

using namespace b3d;
using namespace b3d::render;

namespace
{
	Result ValidatePushConstantWrite(u32 maximumPushConstantSize, u32 offsetInBytes, u32 sizeInBytes, const void* data)
	{
		if(sizeInBytes == 0)
			return Result::Success();

		if(maximumPushConstantSize < kMaxPushConstantSizeInBytes)
		{
			return Result::Fail("The active GPU backend does not support the guaranteed push-constant block.",
				ResultStatus::FailedInvalidInput, StringUtility::Format("Backend limit {0} bytes; required {1} bytes.", maximumPushConstantSize, kMaxPushConstantSizeInBytes));
		}

		if((offsetInBytes & 3u) != 0 || (sizeInBytes & 3u) != 0)
			return Result::Fail("Push-constant offsets and sizes must be aligned to four bytes.", ResultStatus::FailedInvalidInput);

		if(data == nullptr)
			return Result::Fail("Push-constant data cannot be null for a non-empty update.", ResultStatus::FailedInvalidInput);

		if(offsetInBytes > kMaxPushConstantSizeInBytes || sizeInBytes > kMaxPushConstantSizeInBytes - offsetInBytes)
		{
			return Result::Fail("Push-constant update is outside the guaranteed block.", ResultStatus::FailedInvalidInput,
				StringUtility::Format("Offset {0}, size {1}, block size {2} bytes.", offsetInBytes, sizeInBytes, kMaxPushConstantSizeInBytes));
		}

		return Result::Success();
	}

	class TrackedTestBuffer : public IGpuBufferResource
	{
	public:
		TrackedTestBuffer() = default;
	};

	class TrackedTestImage : public IGpuImageResource
	{
	public:
		TrackedTestImage(u32 faceCount, u32 mipLevelCount, GpuTextureAspectFlags aspects)
			: IGpuImageResource(faceCount, mipLevelCount, aspects)
		{ }
	};

	class AttachmentTestFramebuffer : public GpuFramebuffer
	{
	public:
		AttachmentTestFramebuffer(u32 width, u32 height, u32 layerCount)
			: GpuFramebuffer(width, height, layerCount)
		{ }

		using GpuFramebuffer::AddColorAttachment;
		using GpuFramebuffer::AddDepthStencilAttachment;
	};
}

GpuBackendTestSuite::GpuBackendTestSuite()
	: TestSuite("GpuBackendTestSuite")
{
#if B3D_BUILD_TYPE_DEVELOPMENT
	B3D_ADD_TEST(GpuBackendTestSuite::TestDrawAccessValidation)
#endif
	B3D_ADD_TEST(GpuBackendTestSuite::TestQueueStageFlags)
	B3D_ADD_TEST(GpuBackendTestSuite::TestMemoryCapabilities)
	B3D_ADD_TEST(GpuBackendTestSuite::TestBufferPlacement)
	B3D_ADD_TEST(GpuBackendTestSuite::TestCpuWrittenBufferReadback)
	B3D_ADD_TEST(GpuBackendTestSuite::TestBufferMemory)
	B3D_ADD_TEST(GpuBackendTestSuite::TestCpuWrittenBufferRelocation)
	B3D_ADD_TEST(GpuBackendTestSuite::TestBackgroundBufferRelocation)
	B3D_ADD_TEST(GpuBackendTestSuite::TestBackgroundTextureRelocation)
	B3D_ADD_TEST(GpuBackendTestSuite::TestRelocationDuringSubmission)
	B3D_ADD_TEST(GpuBackendTestSuite::TestRelocationLocks)
	B3D_ADD_TEST(GpuBackendTestSuite::TestMappedScopes)
	B3D_ADD_TEST(GpuBackendTestSuite::TestResourceChangeStamps)
	B3D_ADD_TEST(GpuBackendTestSuite::TestTransferQueue)
	B3D_ADD_TEST(GpuBackendTestSuite::TestQueueRetirement)
	B3D_ADD_TEST(GpuBackendTestSuite::TestAsyncUploads)
	B3D_ADD_TEST(GpuBackendTestSuite::TestAsyncFileUploads)
	B3D_ADD_TEST(GpuBackendTestSuite::TestAsyncUploadLoaders)
	B3D_ADD_TEST(GpuBackendTestSuite::TestAsyncUploadFormats)
	B3D_ADD_TEST(GpuBackendTestSuite::TestAsyncUploadPriority)
	B3D_ADD_TEST(GpuBackendTestSuite::TestCrossQueueTransfers)
	B3D_ADD_TEST(GpuBackendTestSuite::TestTransientResourceAllocator)
	B3D_ADD_TEST(GpuBackendTestSuite::TestTransientResourceExecution)
	B3D_ADD_TEST(GpuBackendTestSuite::TestTransientResourcePlacement)
	B3D_ADD_TEST(GpuBackendTestSuite::TestFramebufferAttachmentUsage)
	B3D_ADD_TEST(GpuBackendTestSuite::TestResourceUseTracking)
	B3D_ADD_TEST(GpuBackendTestSuite::TestBarriers)
	B3D_ADD_TEST(GpuBackendTestSuite::TestSplitBarrierExecution)
	B3D_ADD_TEST(GpuBackendTestSuite::TestLongRecording)
	B3D_ADD_TEST(GpuBackendTestSuite::TestCommandBufferReuseAfterReset)
	B3D_ADD_TEST(GpuBackendTestSuite::TestBarrierAcrossPasses)
	B3D_ADD_TEST(GpuBackendTestSuite::TestTransientAliasing)
#if B3D_BUILD_TYPE_DEVELOPMENT
	B3D_ADD_TEST(GpuBackendTestSuite::TestBarrierValidation)
	B3D_ADD_TEST(GpuBackendTestSuite::TestBarrierResourceValidation)
#endif
	B3D_ADD_TEST(GpuBackendTestSuite::TestPushConstantMetadata)
	B3D_ADD_TEST(GpuBackendTestSuite::TestPushConstantWrites)
	B3D_ADD_TEST(GpuBackendTestSuite::TestPushConstantSerialization)
	B3D_ADD_TEST(GpuBackendTestSuite::TestDynamicOffsetUniformBufferLayout)
	B3D_ADD_TEST(GpuBackendTestSuite::TestPipelineParameterLayoutPrograms)
	B3D_ADD_TEST(GpuBackendTestSuite::TestResourceLocations)
	B3D_ADD_TEST(GpuBackendTestSuite::TestByteAddressBufferAccess)
	B3D_ADD_TEST(GpuBackendTestSuite::TestTransferRestingStates)
	B3D_ADD_TEST(GpuBackendTestSuite::TestCopyBufferRanges)
	// Shader compilation is performed on the host; console applications load cooked shaders.
#if !B3D_PLATFORM_PS5
	B3D_ADD_TEST(GpuBackendTestSuite::TestDynamicUniformBufferOffsets)
	B3D_ADD_TEST(GpuBackendTestSuite::TestHostPushConstantShaderCompilation)
	B3D_ADD_TEST(GpuBackendTestSuite::TestVulkanStorageBufferAccessReflection)
	B3D_ADD_TEST(GpuBackendTestSuite::TestHlslShaderModel66Compilation)
	B3D_ADD_TEST(GpuBackendTestSuite::TestRayTracingBytecodeReflection)
#endif
#if B3D_PLATFORM_MACOS
	B3D_ADD_TEST(GpuBackendTestSuite::TestMetalDynamicUniformBufferReflection)
#endif
}

void GpuBackendTestSuite::TestByteAddressBufferAccess()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);

	// Shaders are resources, which are created outside of the render thread
	const TShared<GpuComputePipelineState> pipeline = CreateTestByteAddressBufferAccessPipeline(*device);
	B3D_TEST_ASSERT(pipeline != nullptr)
	if(pipeline == nullptr)
		return;

	GetRenderThread().PostCommand([this, &device, &pipeline]()
	{
		static constexpr u32 kInputWordCount = 8;
		static constexpr u32 kOutputWordCount = 9;

		// Runs the shader over an input buffer of the given description, writing an output buffer in @p outputMemory
		const auto fnTestInput = [this, &device, &pipeline](const GpuBufferCreateInformation& inputInformation, GpuBufferMemory outputMemory)
		{
			const TShared<render::GpuBuffer> input = device->CreateGpuBuffer(inputInformation);
			const TShared<render::GpuBuffer> output = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kOutputWordCount,
				GpuBufferFlag::GpuWrite, outputMemory));
			const TShared<render::GpuBuffer> upload = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingWrite(kOutputWordCount * sizeof(u32)));
			const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(kOutputWordCount * sizeof(u32)));

			// The host writes are made visible by the submission. The output starts zeroed, for the atomics.
			{
				const render::GpuBufferMappedScope inputMapping = input->Map(GpuMapOption::Write);
				const render::GpuBufferMappedScope uploadMapping = upload->Map(GpuMapOption::Write);
				B3D_TEST_ASSERT(inputMapping.IsValid() && uploadMapping.IsValid())
				if(!inputMapping.IsValid() || !uploadMapping.IsValid())
					return;

				u32* inputWords = static_cast<u32*>(inputMapping.GetMappedMemory());
				for(u32 wordIndex = 0; wordIndex < kInputWordCount; wordIndex++)
					inputWords[wordIndex] = 100 + wordIndex;

				std::memset(uploadMapping.GetMappedMemory(), 0, kOutputWordCount * sizeof(u32));
			}

			const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
			const TShared<render::GpuParameterSet> parameterSet = context->GetParameterSetPool().Create(pipeline->GetParameterLayout()->GetSet(0), 0);

			{
				const TShared<render::GpuBuffer> typedBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateSimpleStorage(BF_32X1U, kInputWordCount));

				LoggingScope logs(*this);
				logs.ExpectError("Only structured storage, vertex and index buffers can be bound as byte address buffers.");
				parameterSet->SetStorageBuffer("Input", typedBuffer);
			}

			parameterSet->SetStorageBuffer("Input", input);
			parameterSet->SetStorageBuffer("Output", output);

			const GpuAccessState computeReadWrite(GpuStageFlag::ComputeShaderNonUniform, GpuAccessFlag::Read | GpuAccessFlag::Write);
			const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);
			const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
			const GpuAccessState hostRead(GpuStageFlag::Host, GpuAccessFlag::Read);

			const TShared<render::GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
			const TShared<render::GpuCommandBuffer> commands = pool->Create(render::GpuCommandBufferCreateInformation::Create("Byte address buffer access"));

			commands->IssueBarriers(GpuBufferBarrier(output, GpuAccessState(), transferWrite));
			commands->CopyBufferToBuffer(upload, output, 0, 0, kOutputWordCount * sizeof(u32));
			commands->IssueBarriers(GpuBufferBarrier(output, transferWrite, computeReadWrite));

			commands->SetGpuComputePipelineState(pipeline);
			commands->SetGpuParameterSet(parameterSet);
			commands->DispatchCompute(1);

			const GpuBufferBarrier copyBarriers[] = { GpuBufferBarrier(output, computeReadWrite, transferRead), GpuBufferBarrier(readback, GpuAccessState(), transferWrite) };
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(copyBarriers, 2)));
			commands->CopyBufferToBuffer(output, readback, 0, 0, kOutputWordCount * sizeof(u32));

			const GpuBufferBarrier hostReadBarriers[] = { GpuBufferBarrier(readback, transferWrite, hostRead), GpuBufferBarrier(output, transferRead, hostRead) };
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(hostReadBarriers, 2)));
			context->SubmitCommandBuffer(commands);
			device->WaitUntilIdle();

			// The shader skips the buffer size query on Metal, leaving its word zeroed
			const bool isMetal = String(GpuBackend::Instance().GetBackendName()) == "bsfMetalGpuBackend";
			const u32 expected[kOutputWordCount] = { 101, 102, 103, 104, 4, 101, 102, isMetal ? 0u : kInputWordCount * (u32)sizeof(u32), 13 };
			const auto fnCheckOutput = [this, &expected](const render::GpuBufferMappedScope& mapping, const char* bufferName)
			{
				B3D_TEST_ASSERT_MSG(mapping.IsValid(), StringUtility::Format("The {0} isn't mapped.", bufferName))
				if(!mapping.IsValid())
					return;

				const u32* actual = static_cast<const u32*>(mapping.GetMappedMemory());
				for(u32 wordIndex = 0; wordIndex < kOutputWordCount; wordIndex++)
				{
					B3D_TEST_ASSERT_MSG(actual[wordIndex] == expected[wordIndex], StringUtility::Format("{0} word {1}: {2}, expected {3}.", bufferName, wordIndex,
						actual[wordIndex], expected[wordIndex]))
				}
			};

			fnCheckOutput(readback->Map(GpuMapOption::Read), "readback");

			// The CPU reads what the shader wrote to mapped memory through the mapping
			if(outputMemory != GpuBufferMemory::Device)
				fnCheckOutput(output->Map(GpuMapOption::Read), "output");
		};

		const GpuBufferCreateInformation structuredInput = GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kInputWordCount, GpuBufferFlag::None,
			GpuBufferMemory::Mapped);
		fnTestInput(structuredInput, GpuBufferMemory::Device);
		fnTestInput(structuredInput, GpuBufferMemory::Mapped);
		fnTestInput(structuredInput, GpuBufferMemory::MappedCached);

		// Backends implement raw views of vertex and index buffers together with acceleration structures
		if(device->GetCapabilities().HasCapability(RSC_ACCELERATION_STRUCTURES))
		{
			fnTestInput(GpuBufferCreateInformation::CreateVertex(sizeof(u32), kInputWordCount, GpuBufferFlag::None, GpuBufferMemory::Mapped), GpuBufferMemory::Device);
			fnTestInput(GpuBufferCreateInformation::CreateIndex(IT_32BIT, kInputWordCount, GpuBufferFlag::None, GpuBufferMemory::Mapped), GpuBufferMemory::Device);

			// An odd number of 16-bit indices ends in half a word, which padding completes
			fnTestInput(GpuBufferCreateInformation::CreateIndex(IT_16BIT, kInputWordCount * 2 - 1, GpuBufferFlag::None, GpuBufferMemory::Mapped), GpuBufferMemory::Device);
		}
	}, "GpuBackendTestSuite::TestByteAddressBufferAccess", true);
}

void GpuBackendTestSuite::TestTransferRestingStates()
{
	const GpuAccessState bufferRest = GpuBackendUtility::GetDeviceBufferRestingState(GQT_TRANSFER);
	B3D_TEST_ASSERT(bufferRest.Stages == GpuStageFlag::None && bufferRest.Access == GpuAccessFlag::None)

	const GpuAccessState sampledRest = GpuBackendUtility::GetSampledTextureRestingState(GQT_TRANSFER);
	B3D_TEST_ASSERT(sampledRest.Layout == GpuImageLayout::ShaderReadOnly)
	B3D_TEST_ASSERT(sampledRest.Stages == GpuStageFlag::None && sampledRest.Access == GpuAccessFlag::None)

	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	if(device->GetQueueCount(GQT_TRANSFER) == 0)
		return;

	GetRenderThread().PostCommand([this, &device, bufferRest]()
	{
		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device, GQT_TRANSFER);
		const TShared<render::Texture> texture = device->CreateTexture(TextureCreateInformation::Create2D(PF_RGBA8, 64, 4));
		const ImageSubresourcePitch pitch = texture->GetStagingBufferPitchForSubresource(0, 0);
		const u32 byteCount = pitch.RowPitch * pitch.SliceHeight * sizeof(u32);

		const TShared<render::GpuBuffer> upload = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingWrite(2 * byteCount));
		const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), byteCount / sizeof(u32)));
		const TShared<render::GpuBuffer> firstReadback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(byteCount));
		const TShared<render::GpuBuffer> secondReadback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(byteCount));
		const TShared<render::GpuBuffer> textureReadback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(byteCount));
		const TShared<render::GpuBuffer> overwrittenTextureReadback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(byteCount));

		const GpuAccessState uploadRest = GpuBackendUtility::GetRestingState(*upload, GQT_TRANSFER);
		const GpuAccessState readbackRest = GpuBackendUtility::GetRestingState(*firstReadback, GQT_TRANSFER);
		B3D_TEST_ASSERT(uploadRest.Stages == GpuStageFlag::Transfer && uploadRest.Access == GpuAccessFlag::Read)
		B3D_TEST_ASSERT(readbackRest.Stages == GpuStageFlag::Host && readbackRest.Access == GpuAccessFlag::Read)

		TArray<u32> words(2 * byteCount / sizeof(u32));
		for(u32 index = 0; index < words.Size(); ++index)
			words[index] = 0x12340000 + index;

		{
			const render::GpuBufferMappedScope mapping = upload->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			memcpy(mapping.GetMappedMemory(), words.Data(), 2 * byteCount);
		}

		const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);
		const GpuAccessState textureWrite = GpuBarrierTestUtility::GetTransferWriteState();
		GpuAccessState textureAfterCopy = GpuBackendUtility::GetRestingState(*texture, GQT_TRANSFER);
		textureAfterCopy.Stages |= GpuStageFlag::Transfer;
		textureAfterCopy.Access |= GpuAccessFlag::Read;

		const TShared<GpuCommandBuffer> first = pool->Create(GpuCommandBufferCreateInformation::Create("Transfer write, read and overwrite"));
		B3D_TEST_ASSERT(first->GetQueueType() == GQT_TRANSFER)

		// Make the first write visible to the copy and wait for that read before overwriting the same range.
		first->IssueBarriers(GpuBufferBarrier(buffer, bufferRest, transferWrite));
		first->CopyBufferToBuffer(upload, buffer, 0, 0, byteCount);
		first->IssueBarriers(GpuBufferBarrier(buffer, transferWrite, transferRead));
		GpuBackendUtility::CopyToStagingBuffer(*first, buffer, 0, byteCount, firstReadback);

		first->IssueBarriers(GpuBufferBarrier(buffer, transferRead, transferWrite));
		first->CopyBufferToBuffer(upload, buffer, byteCount, 0, byteCount);
		first->IssueBarriers(GpuBufferBarrier(buffer, transferWrite, transferRead));

		first->IssueBarriers(GpuTextureBarrier(texture, GpuBarrierTestUtility::GetDiscardedRestingState(*texture, GQT_TRANSFER), textureWrite));
		first->CopyBufferToTexture(upload, texture, 0, 0, 0);
		first->IssueBarriers(GpuTextureBarrier(texture, textureWrite, textureAfterCopy));
		context->SubmitCommandBuffer(first, GpuQueueMask::kNone);

		// The second submission has no explicit queue wait or intervening host synchronization.
		const TShared<GpuCommandBuffer> second = pool->Create(GpuCommandBufferCreateInformation::Create("Read previous transfers"));
		GpuBackendUtility::CopyToStagingBuffer(*second, buffer, 0, byteCount, secondReadback);
		GpuBackendUtility::CopyToStagingBuffer(*second, texture, 0, 0, textureReadback);

		// The first read must finish before the overwrite, and the next read must see the new pixels.
		second->IssueBarriers(GpuTextureBarrier(texture, textureAfterCopy, textureWrite));
		second->CopyBufferToTexture(upload, texture, byteCount, 0, 0);
		second->IssueBarriers(GpuTextureBarrier(texture, textureWrite, textureAfterCopy));
		GpuBackendUtility::CopyToStagingBuffer(*second, texture, 0, 0, overwrittenTextureReadback);

		context->SubmitCommandBuffer(second, GpuQueueMask::kNone);

		TInlineArray<TShared<GpuCommandBufferPool>, 2> consumerPools;
		TInlineArray<TShared<render::GpuBuffer>, 2> queueReadbacks;
		for(GpuQueueType queueType : { GQT_GRAPHICS, GQT_COMPUTE })
		{
			if(device->GetQueueCount(queueType) == 0)
				continue;

			consumerPools.Add(GpuBarrierTestUtility::CreateCommandBufferPool(*device, queueType));
			const TShared<GpuCommandBuffer> commands = consumerPools.Back()->Create(GpuCommandBufferCreateInformation::Create("Cross-queue read after upload"));
			queueReadbacks.Add(device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(byteCount)));

			GpuBackendUtility::CopyToStagingBuffer(*commands, buffer, 0, byteCount, queueReadbacks.Back());
			context->SubmitCommandBuffer(commands, GpuQueueMask::kNone);
		}

		device->WaitUntilIdle();

		const auto fnCheckBytes = [this](const TShared<render::GpuBuffer>& readback, const u32* expected, u32 size)
		{
			const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
			B3D_TEST_ASSERT(mapping.IsValid() && memcmp(mapping.GetMappedMemory(), expected, size) == 0)
		};

		const u32* const secondPattern = words.Data() + byteCount / sizeof(u32);
		fnCheckBytes(firstReadback, words.Data(), byteCount);
		fnCheckBytes(secondReadback, secondPattern, byteCount);
		fnCheckBytes(textureReadback, words.Data(), 64 * sizeof(u32));
		fnCheckBytes(overwrittenTextureReadback, secondPattern, 64 * sizeof(u32));
		for(const TShared<render::GpuBuffer>& readback : queueReadbacks)
			fnCheckBytes(readback, secondPattern, byteCount);
	}, "GpuBackendTestSuite::TestTransferRestingStates", true);
}

void GpuBackendTestSuite::TestCopyBufferRanges()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	GetRenderThread().PostCommand([this, &device]()
	{
		static constexpr u32 kWordCount = 64;
		static constexpr u32 kSentinel = 0xDEADBEEF;

		const TShared<render::GpuBuffer> sentinelUpload = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingWrite(kWordCount * sizeof(u32)));
		const TShared<render::GpuBuffer> patternUpload = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingWrite(kWordCount * sizeof(u32)));
		const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(kWordCount * sizeof(u32)));

		u32 sentinelWords[kWordCount];
		u32 patternWords[kWordCount];
		for(u32 wordIndex = 0; wordIndex < kWordCount; wordIndex++)
		{
			sentinelWords[wordIndex] = kSentinel;
			patternWords[wordIndex] = 0xC0DE0000 + wordIndex;
		}

		{
			const render::GpuBufferMappedScope sentinelMapping = sentinelUpload->Map(GpuMapOption::Write);
			const render::GpuBufferMappedScope patternMapping = patternUpload->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(sentinelMapping.IsValid() && patternMapping.IsValid())
			if(!sentinelMapping.IsValid() || !patternMapping.IsValid())
				return;

			memcpy(sentinelMapping.GetMappedMemory(), sentinelWords, sizeof(sentinelWords));
			memcpy(patternMapping.GetMappedMemory(), patternWords, sizeof(patternWords));
		}

		// Unsorted, non-adjacent ranges of different sizes, with untouched gaps between them
		const GpuBufferCopyRange ranges[] =
		{
			{ 40 * sizeof(u32), 8 * sizeof(u32), 4 * sizeof(u32) },
			{ 0, 48 * sizeof(u32), 8 * sizeof(u32) },
			{ 16 * sizeof(u32), 24 * sizeof(u32), 1 * sizeof(u32) },
		};

		u32 expected[kWordCount];
		memcpy(expected, sentinelWords, sizeof(expected));
		for(const GpuBufferCopyRange& range : ranges)
			memcpy((u8*)expected + range.DestinationOffset, (const u8*)patternWords + range.SourceOffset, range.Size);

		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<render::GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
		const TShared<render::GpuCommandBuffer> commands = pool->Create(render::GpuCommandBufferCreateInformation::Create("Copy buffer ranges"));

		commands->IssueBarriers(GpuBufferBarrier(readback, GpuAccessState(), transferWrite));
		commands->CopyBufferToBuffer(sentinelUpload, readback, 0, 0, kWordCount * sizeof(u32));
		commands->IssueBarriers(GpuBufferBarrier(readback, transferWrite, transferWrite));
		commands->CopyBufferToBuffer(patternUpload, readback, TArrayView<const GpuBufferCopyRange>(ranges, std::size(ranges)));
		commands->IssueBarriers(GpuBarrierTestUtility::CreateReadbackBarrier(readback));
		context->SubmitCommandBuffer(commands);
		device->WaitUntilIdle();

		const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
		B3D_TEST_ASSERT(mapping.IsValid())
		if(!mapping.IsValid())
			return;

		const u32* actual = static_cast<const u32*>(mapping.GetMappedMemory());
		for(u32 wordIndex = 0; wordIndex < kWordCount; wordIndex++)
			B3D_TEST_ASSERT_MSG(actual[wordIndex] == expected[wordIndex], StringUtility::Format("Word {0}: {1}, expected {2}.", wordIndex, actual[wordIndex], expected[wordIndex]))
	}, "GpuBackendTestSuite::TestCopyBufferRanges", true);
}

void GpuBackendTestSuite::TestResourceLocations()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	GpuMemoryManager& memoryManager = device->GetMemoryManager();

	constexpr u32 kElementCount = 64;
	const GpuBufferCreateInformation bufferInformation = GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kElementCount);
	const GpuMemoryRequirements bufferRequirements = memoryManager.GetMemoryRequirements(bufferInformation);
	B3D_TEST_ASSERT(bufferRequirements.MemoryType.IsSupported())
	B3D_TEST_ASSERT(bufferRequirements.Size >= kElementCount * sizeof(u32))
	B3D_TEST_ASSERT(bufferRequirements.Alignment > 0)
	if(!bufferRequirements.MemoryType.IsSupported())
		return;

	IGpuAllocator& bufferAllocator = memoryManager.GetPersistentAllocator(bufferRequirements.MemoryType);

	// Pending allocation: memory is allocated from the allocator, and the buffer stays relocatable
	const TShared<render::GpuBuffer> pendingBuffer = device->CreateGpuBuffer(bufferInformation, GpuAllocation::CreatePending(bufferAllocator));
	B3D_TEST_ASSERT(pendingBuffer != nullptr && !pendingBuffer->HasFixedLocation())

	// Owned allocation: the buffer adopts memory allocated by the caller
	GpuAllocation ownedAllocation;
	B3D_TEST_ASSERT(bufferAllocator.TryAllocate(bufferRequirements.Size, (u32)bufferRequirements.Alignment, ownedAllocation))
	B3D_TEST_ASSERT(ownedAllocation.IsOwned())
	if(!ownedAllocation.IsOwned())
		return;

	const TShared<render::GpuBuffer> ownedBuffer = device->CreateGpuBuffer(bufferInformation, ownedAllocation);
	B3D_TEST_ASSERT(ownedBuffer != nullptr && ownedBuffer->HasFixedLocation())

	// Non-owning allocation: the buffer binds to memory that stays owned by the caller
	GpuAllocation sharedAllocation;
	B3D_TEST_ASSERT(bufferAllocator.TryAllocate(bufferRequirements.Size, (u32)bufferRequirements.Alignment, sharedAllocation))

	GpuAllocation nonOwningAllocation = sharedAllocation;
	nonOwningAllocation.Allocator = nullptr;
	B3D_TEST_ASSERT(nonOwningAllocation.HasMemory() && !nonOwningAllocation.IsOwned() && !nonOwningAllocation.IsPending())

	TShared<render::GpuBuffer> nonOwningBuffer = device->CreateGpuBuffer(bufferInformation, nonOwningAllocation);
	B3D_TEST_ASSERT(nonOwningBuffer != nullptr && nonOwningBuffer->HasFixedLocation())
	if(pendingBuffer == nullptr || ownedBuffer == nullptr || nonOwningBuffer == nullptr)
		return;

	// Round-trip data through the fixed location buffers, to verify the native resources are bound to usable memory
	u32 expected[kElementCount];
	for(u32 elementIndex = 0; elementIndex < kElementCount; elementIndex++)
		expected[elementIndex] = 0xC0DE0000 + elementIndex;

	const TShared<render::GpuBuffer> upload = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingWrite(sizeof(expected)));
	const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(sizeof(expected)));
	{
		const render::GpuBufferMappedScope mapping = upload->Map(GpuMapOption::Write);
		B3D_TEST_ASSERT(mapping.IsValid())
		if(!mapping.IsValid())
			return;

		memcpy(mapping.GetMappedMemory(), expected, sizeof(expected));
	}

	const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
	const TShared<render::GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
	const TShared<render::GpuCommandBuffer> commands = pool->Create(render::GpuCommandBufferCreateInformation::Create("Resource allocations"));

	// Each copy reads what the copy before it wrote. The host wrote the upload, which submission makes visible.
	const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);
	const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
	const TShared<render::GpuBuffer> copyChain[] = { upload, ownedBuffer, nonOwningBuffer, pendingBuffer, readback };
	for(u32 destinationIndex = 1; destinationIndex < 5; destinationIndex++)
	{
		TInlineArray<GpuBufferBarrier, 2> barriers;
		if(destinationIndex > 1)
			barriers.Add(GpuBufferBarrier(copyChain[destinationIndex - 1], transferWrite, transferRead));

		barriers.Add(GpuBufferBarrier(copyChain[destinationIndex], GpuAccessState(), transferWrite));
		commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(barriers.Data(), barriers.Size())));
		commands->CopyBufferToBuffer(copyChain[destinationIndex - 1], copyChain[destinationIndex], 0, 0, sizeof(expected));
	}

	commands->IssueBarriers(GpuBarrierTestUtility::CreateReadbackBarrier(readback));
	context->SubmitCommandBuffer(commands);
	device->WaitUntilIdle();
	{
		const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
		B3D_TEST_ASSERT(mapping.IsValid())
		if(mapping.IsValid())
			B3D_TEST_ASSERT(memcmp(mapping.GetMappedMemory(), expected, sizeof(expected)) == 0)
	}

	// Memory behind a non-owning allocation outlives the buffer, and is released by its owner
	nonOwningBuffer = nullptr;
	device->WaitUntilIdle();
	bufferAllocator.Free(sharedAllocation);

	// Textures follow the same rules
	TextureCreateInformation textureInformation;
	textureInformation.Name = "Resource allocation test";
	textureInformation.Width = 64;
	textureInformation.Height = 64;
	textureInformation.Format = PF_RGBA8;
	textureInformation.Usage = TextureUsageFlag::Default;

	const GpuMemoryRequirements textureRequirements = memoryManager.GetMemoryRequirements(textureInformation);
	B3D_TEST_ASSERT(textureRequirements.MemoryType.IsSupported())
	B3D_TEST_ASSERT(textureRequirements.Size >= 64 * 64 * 4)
	if(!textureRequirements.MemoryType.IsSupported())
		return;

	IGpuAllocator& textureAllocator = memoryManager.GetPersistentAllocator(textureRequirements.MemoryType);

	GpuAllocation textureAllocation;
	B3D_TEST_ASSERT(textureAllocator.TryAllocate(textureRequirements.Size, (u32)textureRequirements.Alignment, textureAllocation))

	TextureCreateInformation cpuTextureInformation = textureInformation;
	cpuTextureInformation.Usage = TextureUsageFlag::StoreOnCPUWithGPUAccess;

	const GpuMemoryRequirements cpuTextureRequirements = memoryManager.GetMemoryRequirements(cpuTextureInformation);
	IGpuAllocator& cpuTextureAllocator = memoryManager.GetPersistentAllocator(cpuTextureRequirements.MemoryType);

	GpuAllocation cpuTextureAllocation;
	B3D_TEST_ASSERT(cpuTextureAllocator.TryAllocate(cpuTextureRequirements.Size, (u32)cpuTextureRequirements.Alignment, cpuTextureAllocation))

	bool pendingTextureCreated = false;
	bool ownedTextureCreated = false;
	bool cpuTextureCreated = false;
	GetRenderThread().PostCommand([&]()
	{
		const TShared<render::Texture> pendingTexture = device->CreateTexture(textureInformation, GpuAllocation::CreatePending(textureAllocator));
		pendingTextureCreated = pendingTexture != nullptr && !pendingTexture->HasFixedLocation();

		const TShared<render::Texture> ownedTexture = device->CreateTexture(textureInformation, textureAllocation);
		ownedTextureCreated = ownedTexture != nullptr && ownedTexture->HasFixedLocation();

		// CPU accessible textures can be created at a fixed location
		const TShared<render::Texture> cpuTexture = device->CreateTexture(cpuTextureInformation, cpuTextureAllocation);
		cpuTextureCreated = cpuTexture != nullptr && cpuTexture->HasFixedLocation();
	}, "GpuBackendTestSuite::TestResourceLocations", true);

	B3D_TEST_ASSERT(pendingTextureCreated)
	B3D_TEST_ASSERT(ownedTextureCreated)
	B3D_TEST_ASSERT(cpuTextureCreated)

	// Invalid allocations are rejected
	{
		LoggingScope logs(*this);
		logs.ExpectError("Cannot create a GPU resource at an empty allocation.");
		B3D_TEST_ASSERT(device->CreateGpuBuffer(bufferInformation, GpuAllocation()) == nullptr)
	}

	{
		LoggingScope logs(*this);
		logs.ExpectError("Only a GPU resource created at a fixed memory location can be aliased.");
		B3D_TEST_ASSERT(device->CreateGpuBuffer(bufferInformation, GpuAllocation::CreatePending(bufferAllocator), GpuObjectCreateFlag::Aliased) == nullptr)
	}

	// CPU accessible and suballocated buffers can be created at a fixed location
	{
		const GpuBufferCreateInformation uniformInformation = GpuBufferCreateInformation::CreateUniform(16, GpuBufferMemory::Mapped, 4);
		const GpuMemoryRequirements uniformRequirements = memoryManager.GetMemoryRequirements(uniformInformation);
		IGpuAllocator& uniformAllocator = memoryManager.GetPersistentAllocator(uniformRequirements.MemoryType);

		GpuAllocation uniformAllocation;
		B3D_TEST_ASSERT(uniformAllocator.TryAllocate(uniformRequirements.Size, (u32)uniformRequirements.Alignment, uniformAllocation))

		const TShared<render::GpuBuffer> uniformBuffer = device->CreateGpuBuffer(uniformInformation, uniformAllocation);
		B3D_TEST_ASSERT(uniformBuffer != nullptr && uniformBuffer->HasFixedLocation())
		if(uniformBuffer != nullptr)
		{
			const render::GpuBufferMappedScope mapping = uniformBuffer->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
		}
	}
}

void GpuBackendTestSuite::TestDynamicOffsetUniformBufferLayout()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);

	GpuUniformBufferInformation staticBuffer;
	staticBuffer.Name = "StaticData";
	staticBuffer.Set = 0;
	staticBuffer.Slot = device->GetParameterSlot(ShaderRegisterClass::ConstantBuffer, 0);
	staticBuffer.Size = 4;
	staticBuffer.Stages = GpuProgramStageBit::Vertex;
	staticBuffer.IsShareable = true;

	GpuUniformBufferInformation dynamicBuffer = staticBuffer;
	dynamicBuffer.Name = "PerObject";
	dynamicBuffer.Slot = device->GetParameterSlot(ShaderRegisterClass::ConstantBuffer, 1);
	dynamicBuffer.UsesDynamicOffset = true;

	GpuProgramParameterDescription description;
	description.UniformBuffers[staticBuffer.Name] = staticBuffer;
	description.UniformBuffers[dynamicBuffer.Name] = dynamicBuffer;

	const TShared<GpuPipelineParameterSetLayout> layout = device->CreateGpuPipelineParameterSetLayout(description);
	B3D_TEST_ASSERT(layout != nullptr)
	if(layout == nullptr)
		return;

	B3D_TEST_ASSERT(layout->GetDynamicOffsetCount() == 1)
	B3D_TEST_ASSERT(layout->GetDynamicOffsetIndex("PerObject") == 0)
	B3D_TEST_ASSERT(layout->GetDynamicOffsetIndex("StaticData") == ~0u)

	const UniformInformation* dynamicInformation = layout->TryGetUniformInformation("PerObject");
	B3D_TEST_ASSERT(dynamicInformation != nullptr && dynamicInformation->DynamicOffsetIndex == 0)

	const UniformInformation* staticInformation = layout->TryGetUniformInformation("StaticData");
	B3D_TEST_ASSERT(staticInformation != nullptr && staticInformation->DynamicOffsetIndex == ~0u)

	// Stages sharing a buffer must agree on its dynamic-offset declaration
	GpuProgramParameterDescription vertex;
	vertex.UniformBuffers[dynamicBuffer.Name] = dynamicBuffer;

	GpuProgramParameterDescription fragment;
	fragment.UniformBuffers[dynamicBuffer.Name] = dynamicBuffer;
	fragment.UniformBuffers[dynamicBuffer.Name].UsesDynamicOffset = false;

	GpuProgramParameterDescription combined;
	B3D_TEST_ASSERT(combined.TryCombine(vertex, GpuProgramStageBit::Vertex).IsSuccessful())
	B3D_TEST_ASSERT(!combined.TryCombine(fragment, GpuProgramStageBit::Fragment).IsSuccessful())
}

void GpuBackendTestSuite::TestPipelineParameterLayoutPrograms()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);

	auto fnCreateUniformBuffer = [&device](const char* name, u32 set, u32 registerIndex)
	{
		GpuUniformBufferInformation buffer;
		buffer.Name = name;
		buffer.Set = set;
		buffer.Slot = device->GetParameterSlot(ShaderRegisterClass::ConstantBuffer, registerIndex);
		buffer.Size = 4;
		buffer.IsShareable = true;

		return buffer;
	};

	// A pipeline may have several programs of one type, as ray tracing pipelines do. Fragment programs stand in for them, so the
	// test doesn't depend on ray tracing support.
	const TShared<GpuProgramParameterDescription> vertex = B3DMakeShared<GpuProgramParameterDescription>();
	vertex->UniformBuffers["Scene"] = fnCreateUniformBuffer("Scene", 0, 0);

	const TShared<GpuProgramParameterDescription> firstFragment = B3DMakeShared<GpuProgramParameterDescription>();
	firstFragment->UniformBuffers["Scene"] = fnCreateUniformBuffer("Scene", 0, 0);
	firstFragment->UniformBuffers["FirstMaterial"] = fnCreateUniformBuffer("FirstMaterial", 1, 0);
	firstFragment->PushConstantBufferSize = 8;

	const TShared<GpuProgramParameterDescription> secondFragment = B3DMakeShared<GpuProgramParameterDescription>();
	secondFragment->UniformBuffers["SecondMaterial"] = fnCreateUniformBuffer("SecondMaterial", 1, 1);
	secondFragment->PushConstantBufferSize = 16;

	GpuPipelineParameterLayoutCreateInformation createInformation;
	B3D_TEST_ASSERT(createInformation.GetPushConstantStages() == GpuProgramStageBit::None)

	createInformation.Programs.push_back(GpuPipelineParameterLayoutProgram(GPT_VERTEX_PROGRAM, vertex));
	B3D_TEST_ASSERT(createInformation.GetPushConstantStages() == GpuProgramStageBit::None)

	// Programs of one type share their stage
	createInformation.Programs.push_back(GpuPipelineParameterLayoutProgram(GPT_FRAGMENT_PROGRAM, firstFragment));
	createInformation.Programs.push_back(GpuPipelineParameterLayoutProgram(GPT_FRAGMENT_PROGRAM, secondFragment));
	B3D_TEST_ASSERT(createInformation.GetPushConstantStages() == GpuProgramStageBit::Fragment)

	const TShared<GpuPipelineParameterLayout> layout = device->CreateGpuPipelineParameterLayout(createInformation);
	B3D_TEST_ASSERT(layout != nullptr)
	if(layout == nullptr)
		return;

	B3D_TEST_ASSERT(layout->GetPushConstantBufferSize() == 16)
	B3D_TEST_ASSERT(layout->GetSetCount() == 2)
	if(layout->GetSetCount() != 2)
		return;

	const UniformInformation* scene = layout->GetSet(0)->TryGetUniformInformation("Scene");
	B3D_TEST_ASSERT(scene != nullptr && scene->Usage == (GpuProgramStageBit::Vertex | GpuProgramStageBit::Fragment))

	// Every program of a type contributes its parameters
	const UniformInformation* firstMaterial = layout->GetSet(1)->TryGetUniformInformation("FirstMaterial");
	B3D_TEST_ASSERT(firstMaterial != nullptr && firstMaterial->Usage == GpuProgramStageBit::Fragment)

	const UniformInformation* secondMaterial = layout->GetSet(1)->TryGetUniformInformation("SecondMaterial");
	B3D_TEST_ASSERT(secondMaterial != nullptr && secondMaterial->Usage == GpuProgramStageBit::Fragment)
}

#if !B3D_PLATFORM_PS5
void GpuBackendTestSuite::TestDynamicUniformBufferOffsets()
{
	GpuBackend& backend = GpuBackend::Instance();
	const String backendName = backend.GetBackendName();
	if(backend.GetDeviceCount() == 0 || (backendName != "bsfD3D12GpuBackend" && backendName != "bsfVulkanGpuBackend"))
		return;

	GpuDevice* const device = backend.GetDevice(0).get();
	const String language = backendName == "bsfD3D12GpuBackend" ? "hlsl" : "vksl";

	const TShared<IShaderCompiler> compiler = ShaderCompilers::Instance().GetCompiler("bsl");
	B3D_TEST_ASSERT(compiler != nullptr)
	if(compiler == nullptr)
		return;

	const String source = R"(
shader DynamicUniformBufferOffsets
{
	code
	{
		cbuffer StaticParameters : register(c0, space0) { uint StaticValue; };
		[dynamicOffset] cbuffer DynamicParameters : register(c3, space0) { uint DynamicValue; };
		[dynamicOffset] cbuffer OtherParameters : register(c1, space1) { uint OtherValue; };
		[pushConstant] cbuffer Constants { uint OutputIndex; };
		RWStructuredBuffer<uint> Output;
		[numthreads(1, 1, 1)]
		void csmain() { Output[OutputIndex] = StaticValue + 100 * DynamicValue + 10000 * OtherValue; }
	};
};
)";
	TShared<b3d::Shader> shader;
	const ShaderCompilerResult result = compiler->Compile("DynamicUniformBufferOffsets", source, {}, { language }, true, shader);
	B3D_TEST_ASSERT_MSG(result.ErrorMessage.empty(), result.ErrorMessage)
	B3D_TEST_ASSERT(shader != nullptr && shader->GetVariations().size() == 1)
	if(!result.ErrorMessage.empty() || shader == nullptr || shader->GetVariations().size() != 1)
		return;

	const TShared<b3d::Variation>& variation = shader->GetVariations().front();
	B3D_TEST_ASSERT(variation->GetPassCount() == 1)
	if(variation->GetPassCount() != 1)
		return;

	GpuComputePipelineStateCreateInformation pipelineInformation;
	pipelineInformation.Program = device->CreateGpuProgram(variation->GetPass(0)->GetGpuProgramCreateInformation(GPT_COMPUTE_PROGRAM));
	const TShared<GpuComputePipelineState> pipeline = device->CreateGpuComputePipelineState(pipelineInformation);
	const TShared<GpuComputePipelineState> alternatePipeline = device->CreateGpuComputePipelineState(pipelineInformation);
	B3D_TEST_ASSERT(pipeline != nullptr && alternatePipeline != nullptr)
	if(pipeline == nullptr || alternatePipeline == nullptr)
		return;

	const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
	const TShared<render::GpuBuffer> values = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateUniform(16, GpuBufferMemory::Mapped, 4));
	const u32 stride = values->GetSuballocationSize();
	{
		const render::GpuBufferMappedScope mapping = values->Map(GpuMapOption::Write);
		B3D_TEST_ASSERT(mapping.IsValid())
		if(!mapping.IsValid())
			return;

		for(u32 valueIndex = 0; valueIndex < 4; valueIndex++)
			*reinterpret_cast<u32*>(static_cast<u8*>(mapping.GetMappedMemory()) + valueIndex * stride) = 1 + 10 * valueIndex;
	}

	const u32 expected[] = { 12111, 13111, 213111, 210111, 212131, 212111 };
	const TShared<render::GpuBuffer> output = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), 6, GpuBufferFlag::GpuWrite));
	const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(sizeof(expected)));
	const TShared<GpuPipelineParameterSetLayout> firstLayout = pipeline->GetParameterLayout()->GetSet(0);
	const TShared<GpuPipelineParameterSetLayout> secondLayout = pipeline->GetParameterLayout()->GetSet(1);
	const TShared<render::GpuParameterSet> firstSet = context->GetParameterSetPool().Create(firstLayout, 0);
	const TShared<render::GpuParameterSet> secondSet = context->GetParameterSetPool().Create(secondLayout, 1);
	firstSet->SetUniformBuffer("DynamicParameters", values, 0, 2 * stride);
	firstSet->SetStorageBuffer("Output", output);
	secondSet->SetUniformBuffer("OtherParameters", values);
	const TShared<render::GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);

	// The dispatches write different elements of the output, so they need no barriers between them. The host wrote the values, which
	// submission makes visible.
	const GpuAccessState computeWrite(GpuStageFlag::ComputeShaderNonUniform, GpuAccessFlag::Write);
	const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);
	const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
	const GpuAccessState hostRead(GpuStageFlag::Host, GpuAccessFlag::Read);

	// Reusing parameter sets with a fresh command buffer restores their initial offsets.
	for(u32 iteration = 0; iteration < 2; iteration++)
	{
		firstSet->SetUniformBuffer("StaticParameters", values, 0, stride);
		const TShared<render::GpuCommandBuffer> commands = pool->Create(render::GpuCommandBufferCreateInformation::Create("Dynamic uniform offsets"));
		commands->IssueBarriers(GpuBufferBarrier(output, iteration == 0 ? GpuAccessState() : transferRead, computeWrite));
		commands->SetGpuComputePipelineState(pipeline);
		commands->SetGpuParameterSet(firstSet);
		commands->SetGpuParameterSet(secondSet);
		for(u32 outputIndex = 0; outputIndex < 6; outputIndex++)
		{
			if(outputIndex == 1)
				commands->SetDynamicBufferOffset(0, firstLayout->GetDynamicOffsetIndex("DynamicParameters"), 3 * stride);
			else if(outputIndex == 2)
				commands->SetDynamicBufferOffset(1, secondLayout->GetDynamicOffsetIndex("OtherParameters"), 2 * stride);
			else if(outputIndex == 3)
			{
				commands->SetGpuComputePipelineState(alternatePipeline);
				commands->SetDynamicBufferOffset(0, firstLayout->GetDynamicOffsetIndex("DynamicParameters"), 0);
			}
			else if(outputIndex >= 4)
			{
				firstSet->SetUniformBuffer("StaticParameters", values, 0, outputIndex == 4 ? 3 * stride : stride);
				commands->SetGpuParameterSet(firstSet);
			}

			commands->SetPushConstants(0, sizeof(outputIndex), &outputIndex);
			commands->DispatchCompute(1);
		}

		const GpuBufferBarrier copyBarriers[] = { GpuBufferBarrier(output, computeWrite, transferRead),
			GpuBufferBarrier(readback, iteration == 0 ? GpuAccessState() : hostRead, transferWrite) };
		commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(copyBarriers, 2)));
		commands->CopyBufferToBuffer(output, readback, 0, 0, sizeof(expected));
		commands->IssueBarriers(GpuBufferBarrier(readback, transferWrite, hostRead));
		context->SubmitCommandBuffer(commands);
		device->WaitUntilIdle();

		const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
		B3D_TEST_ASSERT(mapping.IsValid())
		if(!mapping.IsValid())
			return;

		const u32* actual = static_cast<const u32*>(mapping.GetMappedMemory());
		for(u32 outputIndex = 0; outputIndex < 6; outputIndex++)
			B3D_TEST_ASSERT(actual[outputIndex] == expected[outputIndex])
	}
}
#endif

#if B3D_PLATFORM_MACOS
void GpuBackendTestSuite::TestMetalDynamicUniformBufferReflection()
{
	const TShared<IShaderCompiler> compiler = ShaderCompilers::Instance().GetCompiler("bsl");
	B3D_TEST_ASSERT_MSG(compiler != nullptr, "Metal reflection tests require the BSL compiler.")
	if(compiler == nullptr)
		return;

	const String shaderName = "MetalDynamicUniformBufferReflection";
	const String source = R"(
shader MetalDynamicUniformBufferReflection
{
	code
	{
		[dynamicOffset]
		cbuffer PerObject
		{
			float4x4 gTransform;
		};

		[dynamicOffset]
		cbuffer Tint
		{
			float4 gColor;
		};

		SamplerState gSampler;
		Texture2D gTexture;

		struct VStoFS
		{
			float4 position : SV_Position;
			float2 uv : TEXCOORD0;
		};

		VStoFS vsmain(float3 position : POSITION, float2 uv : TEXCOORD0)
		{
			VStoFS output;
			output.position = mul(gTransform, float4(position, 1.0f));
			output.uv = uv;
			return output;
		}

		float4 fsmain(VStoFS input) : SV_Target0
		{
			return gTexture.Sample(gSampler, input.uv) * gColor;
		}
	};
};
)";

	TShared<Shader> shader;
	const ShaderCompilerResult compileResult = compiler->Compile(shaderName, source, {}, { "msl" }, true, shader);
	B3D_TEST_ASSERT_MSG(compileResult.ErrorMessage.empty(), compileResult.ErrorMessage)
	B3D_TEST_ASSERT(shader != nullptr && shader->GetVariations().size() == 1)
	if(!compileResult.ErrorMessage.empty() || shader == nullptr || shader->GetVariations().size() != 1)
		return;

	const TShared<Variation>& variation = shader->GetVariations().front();
	B3D_TEST_ASSERT(variation != nullptr && variation->GetPassCount() == 1 && variation->GetPass(0) != nullptr)
	if(variation == nullptr || variation->GetPassCount() != 1 || variation->GetPass(0) == nullptr)
		return;

	const GpuProgramType stages[] = { GPT_VERTEX_PROGRAM, GPT_FRAGMENT_PROGRAM };
	for(GpuProgramType stage : stages)
	{
		const GpuProgramCreateInformation& program = variation->GetPass(0)->GetGpuProgramCreateInformation(stage);
		B3D_TEST_ASSERT(program.Bytecode != nullptr)
		if(program.Bytecode == nullptr)
			continue;

		B3D_TEST_ASSERT_MSG(program.Bytecode->Instructions.Data != nullptr, program.Bytecode->Messages)
		B3D_TEST_ASSERT(program.Bytecode->ParameterDescription != nullptr && program.Bytecode->ResourceTableLayout != nullptr)
		if(program.Bytecode->Instructions.Data == nullptr || program.Bytecode->ParameterDescription == nullptr || program.Bytecode->ResourceTableLayout == nullptr)
			continue;

		// Each stage reflects only the resources it reads, but argument-table indices follow the declared (set, slot)
		// order shared by every stage: PerObject is declared first and takes index 8 in the vertex stage, so Tint keeps
		// index 9 in the fragment stage even though PerObject is absent there
		const GpuProgramParameterDescription& parameterDescription = *program.Bytecode->ParameterDescription;
		const GpuResourceTableLayout& tableLayout = *program.Bytecode->ResourceTableLayout;
		const char* expectedBuffer = stage == GPT_VERTEX_PROGRAM ? "PerObject" : "Tint";
		const char* expectedMember = stage == GPT_VERTEX_PROGRAM ? "gTransform" : "gColor";
		const u32 expectedIndex = stage == GPT_VERTEX_PROGRAM ? 8 : 9;
		B3D_TEST_ASSERT(parameterDescription.UniformBuffers.size() == 1)
		B3D_TEST_ASSERT_MSG(parameterDescription.UniformBuffers.find(expectedBuffer) != parameterDescription.UniformBuffers.end(), expectedBuffer)
		B3D_TEST_ASSERT_MSG(parameterDescription.UniformBufferMembers.find(expectedMember) != parameterDescription.UniformBufferMembers.end(), expectedMember)
		B3D_TEST_ASSERT(!tableLayout.IsEmpty())
		if(tableLayout.IsEmpty())
			continue;

		// The uniform buffer is flagged and listed directly in the root table at its argument-table index rather than
		// as an argument-buffer member of the set's table
		for(const auto& [name, uniformBuffer] : parameterDescription.UniformBuffers)
		{
			B3D_TEST_ASSERT_MSG(uniformBuffer.UsesDynamicOffset, name)

			const GpuDescriptorTableEntry* rootEntry = tableLayout.FindRootResourceEntry(GpuParameterType::UniformBuffer, uniformBuffer.Set, uniformBuffer.Slot);

			B3D_TEST_ASSERT_MSG(rootEntry != nullptr && rootEntry->BindingIndex == expectedIndex, name)
		}

		for(u32 tableIndex = 1; tableIndex < (u32)tableLayout.Tables.size(); tableIndex++)
		{
			for(const GpuDescriptorTableEntry& entry : tableLayout.GetEntries(tableLayout.Tables[tableIndex]))
				B3D_TEST_ASSERT(entry.Kind != GpuDescriptorEntryKind::Resource || entry.Type != GpuParameterType::UniformBuffer)
		}

		// The texture still lives in the fragment stage's argument buffer
		bool foundTexture = false;
		for(u32 tableIndex = 1; tableIndex < (u32)tableLayout.Tables.size(); tableIndex++)
		{
			for(const GpuDescriptorTableEntry& entry : tableLayout.GetEntries(tableLayout.Tables[tableIndex]))
				foundTexture |= entry.Kind == GpuDescriptorEntryKind::Resource && entry.Type == GpuParameterType::SampledTexture;
		}

		if(stage == GPT_FRAGMENT_PROGRAM)
			B3D_TEST_ASSERT(foundTexture)
	}
}
#endif

void GpuBackendTestSuite::TestPushConstantMetadata()
{
	GpuProgramParameterDescription vertex;
	vertex.PushConstantBufferSize = 4;
	GpuProgramParameterDescription fragment;
	fragment.PushConstantBufferSize = 12;

	GpuProgramParameterDescription combined;
	B3D_TEST_ASSERT(combined.TryCombine(vertex, GpuProgramStageBit::Vertex).IsSuccessful())
	B3D_TEST_ASSERT(combined.TryCombine(fragment, GpuProgramStageBit::Fragment).IsSuccessful())
	B3D_TEST_ASSERT(combined.PushConstantBufferSize == 12)

	TInlineArray<GpuProgramParameterDescription, 4> perSetDescriptions;
	combined.SplitBySet(perSetDescriptions);
	B3D_TEST_ASSERT(perSetDescriptions.Size() == 0)
}

void GpuBackendTestSuite::TestPushConstantWrites()
{
	const Array<u32, 4> values = { 1, 2, 3, 4 };

	B3D_TEST_ASSERT(ValidatePushConstantWrite(16, 0, 16, values.data()).IsSuccessful())
	B3D_TEST_ASSERT(ValidatePushConstantWrite(16, 4, 8, values.data()).IsSuccessful())
	B3D_TEST_ASSERT(ValidatePushConstantWrite(0, 16, 0, nullptr).IsSuccessful())
	B3D_TEST_ASSERT(!ValidatePushConstantWrite(0, 0, 4, values.data()).IsSuccessful())
	B3D_TEST_ASSERT(!ValidatePushConstantWrite(8, 0, 4, values.data()).IsSuccessful())
	B3D_TEST_ASSERT(!ValidatePushConstantWrite(16, 2, 4, values.data()).IsSuccessful())
	B3D_TEST_ASSERT(!ValidatePushConstantWrite(16, 12, 8, values.data()).IsSuccessful())
	B3D_TEST_ASSERT(!ValidatePushConstantWrite(16, 0, 4, nullptr).IsSuccessful())

	GpuPushConstantPayload payload;
	payload.Write(4, 8, values.data() + 1);
	B3D_TEST_ASSERT(payload.Values[0] == 0)
	B3D_TEST_ASSERT(payload.Values[1] == 2)
	B3D_TEST_ASSERT(payload.Values[2] == 3)
	B3D_TEST_ASSERT(payload.Values[3] == 0)

	const u32 lastValue = 9;
	payload.Write(12, 4, &lastValue);
	B3D_TEST_ASSERT(payload.Values[3] == 9)
	payload.Clear();
	const Array<u32, 4> emptyValues{};
	B3D_TEST_ASSERT(payload.Values == emptyValues)
}

void GpuBackendTestSuite::TestPushConstantSerialization()
{
	GpuProgramCreateInformation createInformation;
	createInformation.Name = "PushConstantSerialization";
	createInformation.Type = GPT_COMPUTE_PROGRAM;
	createInformation.ShaderReflection = B3DMakeShared<ShaderReflection>();
	createInformation.ShaderReflection->EntryPoints[createInformation.EntryPoint].Type = createInformation.Type;
	createInformation.ShaderReflection->EntryPoints[createInformation.EntryPoint].PushConstantBufferSize = 12;
	createInformation.Bytecode = B3DMakeShared<GpuProgramBytecode>();
	createInformation.Bytecode->ParameterDescription = B3DMakeShared<GpuProgramParameterDescription>();
	createInformation.Bytecode->ParameterDescription->PushConstantBufferSize = 12;

	const TShared<MemoryDataStream> stream = B3DMakeShared<MemoryDataStream>();
	BinarySerializer serializer;
	serializer.Encode(&createInformation, stream);
	stream->Seek(0);

	const TShared<GpuProgramCreateInformation> decoded = B3DRTTICast<GpuProgramCreateInformation>(
		serializer.Decode(stream, (u32)stream->Size()));
	B3D_TEST_ASSERT(decoded != nullptr)
	if(decoded == nullptr)
		return;

	B3D_TEST_ASSERT(decoded->GetEntryPointReflection().PushConstantBufferSize == 12)
	B3D_TEST_ASSERT(decoded->Bytecode != nullptr)
	if(decoded->Bytecode == nullptr)
		return;

	B3D_TEST_ASSERT(decoded->Bytecode->ParameterDescription != nullptr)
	if(decoded->Bytecode->ParameterDescription == nullptr)
		return;

	B3D_TEST_ASSERT(decoded->Bytecode->ParameterDescription->PushConstantBufferSize == 12)
}

#if !B3D_PLATFORM_PS5
void GpuBackendTestSuite::TestHostPushConstantShaderCompilation()
{
	TestPushConstantShaderCompilation(*this, "vksl");
#if B3D_PLATFORM_MACOS
	TestPushConstantShaderCompilation(*this, "msl");
#endif
#if B3D_PLATFORM_WIN32
	TestPushConstantShaderCompilation(*this, "hlsl");
#endif
}
#endif

void GpuBackendTestSuite::TestVulkanStorageBufferAccessReflection()
{
	const TShared<IGpuBytecodeCompiler> compiler = ShaderCompilers::Instance().GetBytecodeCompiler("vksl");
	B3D_TEST_ASSERT(compiler != nullptr)
	if(compiler == nullptr)
		return;

	GpuProgramCreateInformation createInformation;
	createInformation.Name = "StorageBufferAccessReflection";
	createInformation.Language = "vksl";
	createInformation.Type = GPT_COMPUTE_PROGRAM;
	createInformation.EntryPoint = "main";
	createInformation.Source = R"(
StructuredBuffer<float4> readOnlyData : register(t0);
RWStructuredBuffer<float4> writableData : register(u1);
RWStructuredBuffer<float4> writeOnlyData : register(u2);
StructuredBuffer<float4> unusedReadOnlyData : register(t3);
RWStructuredBuffer<float4> unusedWritableData : register(u4);
cbuffer UnusedParameters : register(b5)
{
	float4 UnusedValue;
};

[numthreads(1, 1, 1)]
void main()
{
	// Passing a resource through a local makes DXC list only the resources this stage reads on the entry point
	StructuredBuffer<float4> source = readOnlyData;
	writeOnlyData[0] = source[0] + writableData[0];
}
)";

	const TShared<GpuProgramBytecode> bytecode = compiler->CompileBytecode(createInformation);
	B3D_TEST_ASSERT(bytecode != nullptr)
	if(bytecode == nullptr)
		return;

	B3D_TEST_ASSERT_MSG(bytecode->Instructions.Data != nullptr, bytecode->Messages)
	B3D_TEST_ASSERT(bytecode->ParameterDescription != nullptr)
	if(bytecode->ParameterDescription == nullptr)
		return;

	// Resources the entry point never reads must still be reflected, as parameter sets are shared between stages
	B3D_TEST_ASSERT(bytecode->ParameterDescription->UniformBuffers.count("UnusedParameters") == 1)
	B3D_TEST_ASSERT(bytecode->ParameterDescription->Buffers.size() == 5)
	for(const auto& [name, buffer] : bytecode->ParameterDescription->Buffers)
	{
		const bool isReadOnly = buffer.Slot == 0 || buffer.Slot == 3;
		B3D_TEST_ASSERT_MSG(buffer.Type == (isReadOnly ? GPOT_STRUCTURED_BUFFER : GPOT_RWSTRUCTURED_BUFFER), name)
	}
}

void GpuBackendTestSuite::TestHlslShaderModel66Compilation()
{
#if B3D_PLATFORM_WIN32
	const TShared<IGpuBytecodeCompiler> compiler = ShaderCompilers::Instance().GetBytecodeCompiler("hlsl");
	B3D_TEST_ASSERT(compiler != nullptr)

	auto compile = [&](const String& name, GpuProgramType type, const String& source)
	{
		GpuProgramCreateInformation createInformation;
		createInformation.Name = name;
		createInformation.Source = source;
		createInformation.EntryPoint = "main";
		createInformation.Language = "hlsl";
		createInformation.Type = type;

		const TShared<GpuProgramBytecode> bytecode = compiler->CompileBytecode(createInformation);
		B3D_TEST_ASSERT(bytecode != nullptr)
		B3D_TEST_ASSERT(bytecode->Instructions.Data != nullptr)
		B3D_TEST_ASSERT(bytecode->Instructions.Size != 0)
		B3D_TEST_ASSERT(bytecode->CompilerId == "HLSL_DXC")
		B3D_TEST_ASSERT(compiler->IsUpToDate(*bytecode))

		bool containsDxilPart = false;
		for(u32 offset = 0; offset + 4 <= bytecode->Instructions.Size; offset++)
		{
			const u8* marker = bytecode->Instructions.Data + offset;
			if(marker[0] == 'D' && marker[1] == 'X' && marker[2] == 'I' && marker[3] == 'L')
			{
				containsDxilPart = true;
				break;
			}
		}
		B3D_TEST_ASSERT(containsDxilPart)

		return bytecode;
	};

	const String vertexSource = R"(
cbuffer FrameData : register(b2, space1)
{
	column_major float4x4 Transform;
	float Exponent;
};

struct VertexInput
{
	float3 Position : POSITION0;
	float2 Uv : TEXCOORD0;
};

struct VertexOutput
{
	float4 Position : SV_Position;
	float Value : TEXCOORD0;
};

VertexOutput main(VertexInput input)
{
	VertexOutput output;
	output.Position = mul(Transform, float4(input.Position, 1.0f));
	output.Value = pow(abs(input.Uv.x + 1.0f), Exponent);
	return output;
}
)";
	const TShared<GpuProgramBytecode> vertexBytecode = compile("HlslVertex", GPT_VERTEX_PROGRAM, vertexSource);
	B3D_TEST_ASSERT(vertexBytecode->VertexInput.size() == 2)
	B3D_TEST_ASSERT(vertexBytecode->ParameterDescription != nullptr)
	B3D_TEST_ASSERT(vertexBytecode->ParameterDescription->UniformBuffers.find("FrameData") != vertexBytecode->ParameterDescription->UniformBuffers.end())
	const auto transformMember = vertexBytecode->ParameterDescription->UniformBufferMembers.find("Transform");
	const auto exponentMember = vertexBytecode->ParameterDescription->UniformBufferMembers.find("Exponent");
	B3D_TEST_ASSERT(transformMember != vertexBytecode->ParameterDescription->UniformBufferMembers.end())
	B3D_TEST_ASSERT(exponentMember != vertexBytecode->ParameterDescription->UniformBufferMembers.end())
	B3D_TEST_ASSERT(transformMember->second.GpuOffset == 0)
	B3D_TEST_ASSERT(exponentMember->second.GpuOffset == 16)

	const String fragmentSource = R"(
Texture2D<float4> InputTextures[3] : register(t2, space1);
SamplerState InputSampler : register(s1, space1);

float4 main(float2 uv : TEXCOORD0) : SV_Target0
{
	return InputTextures[1].Sample(InputSampler, uv);
}
)";
	const TShared<GpuProgramBytecode> fragmentBytecode = compile("HlslFragment", GPT_FRAGMENT_PROGRAM, fragmentSource);
	B3D_TEST_ASSERT(fragmentBytecode->ParameterDescription != nullptr)
	B3D_TEST_ASSERT(fragmentBytecode->ParameterDescription->SampledTextures.find("InputTextures") != fragmentBytecode->ParameterDescription->SampledTextures.end())
	B3D_TEST_ASSERT(fragmentBytecode->ParameterDescription->Samplers.find("InputSampler") != fragmentBytecode->ParameterDescription->Samplers.end())
	B3D_TEST_ASSERT(fragmentBytecode->ResourceTableLayout != nullptr)
	B3D_TEST_ASSERT(fragmentBytecode->ResourceTableLayout->Tables.size() == 2)
	B3D_TEST_ASSERT(fragmentBytecode->ResourceTableLayout->Tables[1].Set == 1)
	const TArrayView<const GpuDescriptorTableEntry> fragmentEntries = fragmentBytecode->ResourceTableLayout->GetEntries(
		fragmentBytecode->ResourceTableLayout->Tables[1]);
	B3D_TEST_ASSERT(fragmentEntries.Size() == 2)
	B3D_TEST_ASSERT(fragmentEntries[1].DescriptorCount == 3)

	const String geometrySource = R"(
struct Vertex
{
	float4 Position : SV_Position;
};

[maxvertexcount(3)]
void main(triangle Vertex input[3], inout TriangleStream<Vertex> outputStream)
{
	outputStream.Append(input[0]);
	outputStream.Append(input[1]);
	outputStream.Append(input[2]);
}
)";
	compile("HlslGeometry", GPT_GEOMETRY_PROGRAM, geometrySource);

	const String hullSource = R"(
struct ControlPoint
{
	float4 Position : POSITION0;
};

struct PatchConstants
{
	float Edges[3] : SV_TessFactor;
	float Inside : SV_InsideTessFactor;
};

PatchConstants GetPatchConstants(InputPatch<ControlPoint, 3> input)
{
	PatchConstants output;
	output.Edges[0] = 1.0f;
	output.Edges[1] = 1.0f;
	output.Edges[2] = 1.0f;
	output.Inside = 1.0f;
	return output;
}

[domain("tri")]
[partitioning("integer")]
[outputtopology("triangle_cw")]
[outputcontrolpoints(3)]
[patchconstantfunc("GetPatchConstants")]
ControlPoint main(InputPatch<ControlPoint, 3> input, uint controlPointId : SV_OutputControlPointID)
{
	return input[controlPointId];
}
)";
	compile("HlslHull", GPT_HULL_PROGRAM, hullSource);

	const String domainSource = R"(
struct ControlPoint
{
	float4 Position : POSITION0;
};

struct PatchConstants
{
	float Edges[3] : SV_TessFactor;
	float Inside : SV_InsideTessFactor;
};

[domain("tri")]
float4 main(PatchConstants constants, float3 barycentric : SV_DomainLocation,
	const OutputPatch<ControlPoint, 3> input) : SV_Position
{
	return input[0].Position * barycentric.x + input[1].Position * barycentric.y +
		input[2].Position * barycentric.z + constants.Inside * 0.0f;
}
)";
	compile("HlslDomain", GPT_DOMAIN_PROGRAM, domainSource);

	const String computeSource = R"(
RWStructuredBuffer<uint> OutputData : register(u0, space2);

[numthreads(8, 4, 2)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	OutputData[dispatchThreadId.x] = dispatchThreadId.y;
}
)";
	const TShared<GpuProgramBytecode> computeBytecode = compile("HlslCompute", GPT_COMPUTE_PROGRAM, computeSource);
	B3D_TEST_ASSERT(computeBytecode->ThreadGroupSize[0] == 8)
	B3D_TEST_ASSERT(computeBytecode->ThreadGroupSize[1] == 4)
	B3D_TEST_ASSERT(computeBytecode->ThreadGroupSize[2] == 2)

	const String waveSource = R"(
RWStructuredBuffer<uint> OutputData : register(u0);

[numthreads(32, 1, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	OutputData[dispatchThreadId.x] = WaveActiveSum(dispatchThreadId.x + 1);
}
)";
	compile("HlslWave", GPT_COMPUTE_PROGRAM, waveSource);

	const String bindlessSource = R"(
cbuffer ResourceIndices : register(b0)
{
	uint TextureIndex;
	uint SamplerIndex;
};

float4 main(float2 uv : TEXCOORD0) : SV_Target0
{
	Texture2D<float4> textureResource = ResourceDescriptorHeap[TextureIndex];
	SamplerState samplerResource = SamplerDescriptorHeap[SamplerIndex];
	return textureResource.Sample(samplerResource, uv);
}
)";
	compile("HlslBindless", GPT_FRAGMENT_PROGRAM, bindlessSource);

	GpuProgramBytecode fxcBytecode;
	fxcBytecode.CompilerId = "HLSL_FXC";
	fxcBytecode.CompilerVersion = 6;
	B3D_TEST_ASSERT(!compiler->IsUpToDate(fxcBytecode))
#endif
}

void GpuBackendTestSuite::TestRayTracingBytecodeReflection()
{
	// Every program also calls a helper function, which reflection mustn't mistake for the program's own function
	const String declarations = R"(
RaytracingAccelerationStructure Scene : register(t0);
RWTexture2D<float4> Output : register(u1);

struct Payload
{
	float4 Color;
};

struct SphereAttributes
{
	float3 Normal;
};

struct CallableData
{
	float4 Value;
};

float4 Darken(float4 color)
{
	return color * 0.5f;
}
)";

	struct ProgramSource
	{
		GpuProgramType Type;
		const char* EntryPoint;
		const char* Body;
	};

	const ProgramSource programSources[] =
	{
		{ GPT_RAY_GENERATION_PROGRAM, "RayGen", R"(
[shader("raygeneration")]
void RayGen()
{
	RayDesc ray;
	ray.Origin = float3(DispatchRaysIndex().xy, 0.0f);
	ray.TMin = 0.0f;
	ray.Direction = float3(0.0f, 0.0f, 1.0f);
	ray.TMax = 1000.0f;

	Payload payload = (Payload)0;
	TraceRay(Scene, RAY_FLAG_NONE, 0xFF, 0, 1, 0, ray, payload);
	Output[DispatchRaysIndex().xy] = Darken(payload.Color);
}
)" },
		{ GPT_MISS_PROGRAM, "Miss", R"(
[shader("miss")]
void Miss(inout Payload payload)
{
	payload.Color = Darken(float4(0.0f, 0.0f, 1.0f, 1.0f));
}
)" },
		{ GPT_CLOSEST_HIT_PROGRAM, "ClosestHit", R"(
[shader("closesthit")]
void ClosestHit(inout Payload payload, in BuiltInTriangleIntersectionAttributes attributes)
{
	payload.Color = Darken(float4(attributes.barycentrics, 0.0f, 1.0f));
}
)" },
		{ GPT_ANY_HIT_PROGRAM, "AnyHit", R"(
[shader("anyhit")]
void AnyHit(inout Payload payload, in BuiltInTriangleIntersectionAttributes attributes)
{
	if(Darken(float4(attributes.barycentrics, 0.0f, 1.0f)).x > 0.25f)
		IgnoreHit();
}
)" },
		{ GPT_INTERSECTION_PROGRAM, "Intersection", R"(
[shader("intersection")]
void Intersection()
{
	SphereAttributes attributes;
	attributes.Normal = Darken(float4(ObjectRayDirection(), 0.0f)).xyz;
	ReportHit(RayTCurrent(), 0, attributes);
}
)" },
		{ GPT_CALLABLE_PROGRAM, "Callable", R"(
[shader("callable")]
void Callable(inout CallableData data)
{
	data.Value = Darken(data.Value);
}
)" },
	};

	const String inlineSource = R"(
RaytracingAccelerationStructure Scene : register(t0);
RWStructuredBuffer<float> Distances : register(u1);

[numthreads(8, 1, 1)]
void main(uint3 threadId : SV_DispatchThreadID)
{
	RayDesc ray;
	ray.Origin = float3(threadId.x, 0.0f, 0.0f);
	ray.TMin = 0.0f;
	ray.Direction = float3(0.0f, 0.0f, 1.0f);
	ray.TMax = 1000.0f;

	RayQuery<RAY_FLAG_NONE> query;
	query.TraceRayInline(Scene, RAY_FLAG_NONE, 0xFF, ray);
	query.Proceed();
	Distances[threadId.x] = query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? query.CommittedRayT() : -1.0f;
}
)";

	Vector<String> languages = { "vksl" };
#if B3D_PLATFORM_WIN32
	languages.push_back("hlsl");
#endif

	for(const String& language : languages)
	{
		const TShared<IGpuBytecodeCompiler> compiler = ShaderCompilers::Instance().GetBytecodeCompiler(language);
		B3D_TEST_ASSERT_MSG(compiler != nullptr, language)
		if(compiler == nullptr)
			continue;

		auto fnCompile = [this, &compiler, &language](GpuProgramType type, const String& entryPoint, const String& source) -> TShared<GpuProgramBytecode>
		{
			GpuProgramCreateInformation createInformation;
			createInformation.Name = String("RayTracing_") + GetProgramTypeName(type);
			createInformation.Source = source;
			createInformation.EntryPoint = entryPoint;
			createInformation.Language = language;
			createInformation.Type = type;

			const TShared<GpuProgramBytecode> bytecode = compiler->CompileBytecode(createInformation);
			const bool isCompiled = bytecode != nullptr && bytecode->Instructions.Data != nullptr && bytecode->ParameterDescription != nullptr;
			B3D_TEST_ASSERT_MSG(isCompiled, language + " " + createInformation.Name + ": " + (bytecode != nullptr ? bytecode->Messages : String()))

			return isCompiled ? bytecode : nullptr;
		};

		// The acceleration structure is a parameter of its own, and on D3D12 also a resource table binding of its own
		auto fnCheckScene = [this, &language](const GpuProgramBytecode& bytecode, GpuProgramType type)
		{
			const String context = language + " " + GetProgramTypeName(type);
			const GpuProgramParameterDescription& parameterDescription = *bytecode.ParameterDescription;
			const auto found = parameterDescription.AccelerationStructures.find("Scene");
			B3D_TEST_ASSERT_MSG(parameterDescription.AccelerationStructures.size() == 1 && found != parameterDescription.AccelerationStructures.end(), context)
			B3D_TEST_ASSERT_MSG(parameterDescription.Buffers.count("Scene") == 0 && parameterDescription.SampledTextures.count("Scene") == 0, context)
			if(found == parameterDescription.AccelerationStructures.end())
				return;

			B3D_TEST_ASSERT_MSG(found->second.Type == GPOT_ACCELERATION_STRUCTURE && found->second.Set == 0 && found->second.ArraySize == 1, context)

			if(language == "hlsl")
			{
				B3D_TEST_ASSERT_MSG(bytecode.ResourceTableLayout != nullptr, context)
				if(bytecode.ResourceTableLayout == nullptr)
					return;

				u32 accelerationStructureEntryCount = 0;
				for(const GpuDescriptorTableEntry& entry : bytecode.ResourceTableLayout->Entries)
				{
					if(entry.Kind == GpuDescriptorEntryKind::Resource && entry.Type == GpuParameterType::AccelerationStructure)
					{
						B3D_TEST_ASSERT_MSG(entry.Slot == found->second.Slot && entry.DescriptorCount == 1, context)
						accelerationStructureEntryCount++;
					}
				}

				B3D_TEST_ASSERT_MSG(accelerationStructureEntryCount == 1, context)
			}
		};

		for(const ProgramSource& programSource : programSources)
		{
			const TShared<GpuProgramBytecode> bytecode = fnCompile(programSource.Type, programSource.EntryPoint, declarations + programSource.Body);

			// DXIL reflects only the resources a program uses, while SPIR-V keeps every declared resource
			if(bytecode != nullptr && (programSource.Type == GPT_RAY_GENERATION_PROGRAM || language == "vksl"))
				fnCheckScene(*bytecode, programSource.Type);
		}

		const TShared<GpuProgramBytecode> inlineBytecode = fnCompile(GPT_COMPUTE_PROGRAM, "main", inlineSource);
		if(inlineBytecode != nullptr)
			fnCheckScene(*inlineBytecode, GPT_COMPUTE_PROGRAM);
	}
}

void GpuBackendTestSuite::TestQueueStageFlags()
{
	B3D_TEST_ASSERT(GpuBackendUtility::GetQueueStageFlags(GQT_GRAPHICS) == GpuStageFlag::All)
	B3D_TEST_ASSERT(GpuBackendUtility::GetQueueStageFlags(GQT_COMPUTE).IsSet(GpuStageFlag::ComputeShaderNonUniform))
	B3D_TEST_ASSERT(!GpuBackendUtility::GetQueueStageFlags(GQT_COMPUTE).IsSetAny(GpuStageFlag::VertexShaderNonUniform | GpuStageFlag::FragmentShaderNonUniform))

	// Ray tracing dispatches and acceleration structure builds run on graphics and compute queues
	const GpuStageFlags rayTracingStages = GpuStageFlag::RayTracingShaderNonUniform | GpuStageFlag::RayTracingShaderUniform | GpuStageFlag::RayTracingShaderAccelerationStructure |
		GpuStageFlag::ComputeShaderAccelerationStructure | GpuStageFlag::AccelerationStructureBuild | GpuStageFlag::AccelerationStructureBuildInput;
	B3D_TEST_ASSERT(GpuBackendUtility::GetQueueStageFlags(GQT_COMPUTE).IsSetAll(rayTracingStages))
	B3D_TEST_ASSERT(GpuBackendUtility::GetQueueStageFlags(GQT_TRANSFER) == (GpuStageFlag::Transfer | GpuStageFlag::Host))
}

void GpuBackendTestSuite::TestMemoryCapabilities()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const GpuDeviceCapabilities& capabilities = backend.GetDevice(0)->GetCapabilities();
	const bool hasResizableBar = capabilities.HasCapability(RSC_RESIZABLE_BAR);

	const GpuMemoryManager& memoryManager = backend.GetDevice(0)->GetMemoryManager();
	const TOptional<u64> capacity = memoryManager.GetDeviceMemoryCapacity();
	if(memoryManager.GetDeviceMemoryUsage().has_value())
		B3D_TEST_ASSERT(capacity.value_or(0) > 0)

	// Resizable BAR is a feature of discrete GPUs, which the config variable turns off
	B3D_TEST_ASSERT(!hasResizableBar || !capabilities.HasCapability(RSC_UNIFIED_MEMORY))
	B3D_TEST_ASSERT(!hasResizableBar || gGpuResizableBar.Get())
}

void GpuBackendTestSuite::TestBufferPlacement()
{
	struct PlacementCase
	{
		GpuBufferMemory Memory;
		GpuBufferFlags Flags;
		GpuBufferPlacement Slow; /**< Discrete GPU without Resizable BAR, or unified memory the GPU reads more slowly where the CPU can see it (AMD). */
		GpuBufferPlacement FullSpeed; /**< Discrete GPU with Resizable BAR, or unified memory the GPU reads at full speed where the CPU can see it. */
	};

	using M = GpuBufferMemory;
	using P = GpuBufferPlacement;
	const PlacementCase cases[] =
	{
		{ M::Device, GpuBufferFlag::None, P::UnmappedGpu, P::MappedGpuOrUnmapped },
		{ M::Device, GpuBufferFlag::Bindless | GpuBufferFlag::AccelerationStructureInput, P::UnmappedGpu, P::MappedGpuOrUnmapped },
		{ M::Device, GpuBufferFlag::GpuWrite, P::UnmappedGpu, P::UnmappedGpu },
		{ M::Mapped, GpuBufferFlag::None, P::MappedSystem, P::MappedGpuOrSystem },
		{ M::Mapped, GpuBufferFlag::GpuWrite, P::MappedSystem, P::MappedGpuOrSystem },
		{ M::MappedCached, GpuBufferFlag::None, P::MappedCached, P::MappedCached },
		{ M::MappedCached, GpuBufferFlag::GpuWrite, P::MappedCached, P::MappedCached },
	};

	for(u32 caseIndex = 0; caseIndex < (u32)std::size(cases); caseIndex++)
	{
		const PlacementCase& placementCase = cases[caseIndex];
		const GpuBufferPlacement placements[] =
		{
			GpuBackendUtility::GetBufferPlacement(placementCase.Memory, placementCase.Flags, false),
			GpuBackendUtility::GetBufferPlacement(placementCase.Memory, placementCase.Flags, true)
		};

		const GpuBufferPlacement expectedPlacements[] = { placementCase.Slow, placementCase.FullSpeed };
		for(u32 deviceIndex = 0; deviceIndex < (u32)std::size(placements); deviceIndex++)
		{
			B3D_TEST_ASSERT_MSG(placements[deviceIndex] == expectedPlacements[deviceIndex], StringUtility::Format("Case {0}, device {1}: placement {2}, "
				"expected {3}.", caseIndex, deviceIndex, (u32)placements[deviceIndex], (u32)expectedPlacements[deviceIndex]))
		}
	}
}

void GpuBackendTestSuite::TestCpuWrittenBufferReadback()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	GetRenderThread().PostCommand([this, &device]()
	{
		static constexpr u32 kWordCount = 64;
		const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kWordCount,
			GpuBufferFlag::None, GpuBufferMemory::Mapped));
		B3D_TEST_ASSERT(buffer != nullptr)
		if(buffer == nullptr)
			return;

		u32 writtenWords[kWordCount];
		for(u32 wordIndex = 0; wordIndex < kWordCount; wordIndex++)
			writtenWords[wordIndex] = wordIndex * 3 + 1;

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		render::GpuBufferUtility::Write(buffer, 0, sizeof(writtenWords), writtenWords);

		// Reads only part of the buffer, at an offset
		static constexpr u32 kFirstReadWord = 8;
		static constexpr u32 kReadWordCount = 32;
		u32 readWords[kReadWordCount] = {};
		render::GpuBufferUtility::Read(buffer, kFirstReadWord * sizeof(u32), sizeof(readWords), readWords);

		for(u32 wordIndex = 0; wordIndex < kReadWordCount; wordIndex++)
		{
			const u32 expectedWord = writtenWords[kFirstReadWord + wordIndex];
			B3D_TEST_ASSERT_MSG(readWords[wordIndex] == expectedWord, StringUtility::Format("Word {0}: {1}, expected {2}.", wordIndex, readWords[wordIndex], expectedWord))
		}

		device->WaitUntilIdle();
	}, "GpuBackendTestSuite::TestCpuWrittenBufferReadback", true);
}

void GpuBackendTestSuite::TestBufferMemory()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	GetRenderThread().PostCommand([this, &device]()
	{
		struct MemoryCase
		{
			GpuBufferMemory Memory;
			GpuBufferFlags Flags;
		};

		const MemoryCase memoryCases[] =
		{
			{ GpuBufferMemory::Device, GpuBufferFlag::None },
			{ GpuBufferMemory::Device, GpuBufferFlag::GpuWrite },
			{ GpuBufferMemory::Mapped, GpuBufferFlag::None },
			{ GpuBufferMemory::Mapped, GpuBufferFlag::GpuWrite },
			{ GpuBufferMemory::MappedCached, GpuBufferFlag::None },
			{ GpuBufferMemory::MappedCached, GpuBufferFlag::GpuWrite }
		};

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<render::GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
		const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);
		for(u32 caseIndex = 0; caseIndex < (u32)std::size(memoryCases); caseIndex++)
		{
			static constexpr u32 kWordCount = 64;
			const MemoryCase& memoryCase = memoryCases[caseIndex];
			const bool isMappedMemory = memoryCase.Memory != GpuBufferMemory::Device;
			const GpuBufferCreateInformation bufferInformation = GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kWordCount, memoryCase.Flags,
				memoryCase.Memory);

			const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(bufferInformation);
			const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(kWordCount * sizeof(u32)));
			B3D_TEST_ASSERT(buffer != nullptr && readback != nullptr)
			if(buffer == nullptr || readback == nullptr)
				continue;

			// Map() succeeds exactly where the device mapped the buffer, which it always does for mapped memory
			{
				const render::GpuBufferMappedScope mapping = buffer->Map(GpuMapOption::Read);
				B3D_TEST_ASSERT_MSG(!isMappedMemory || buffer->IsMappable(), StringUtility::Format("Case {0} isn't mapped.", caseIndex))
				B3D_TEST_ASSERT_MSG(mapping.IsValid() == buffer->IsMappable(), StringUtility::Format("Case {0}: Map() {1}, mapped memory {2}.",
					caseIndex, mapping.IsValid(), buffer->IsMappable()))
			}

			u32 writtenWords[kWordCount];
			for(u32 wordIndex = 0; wordIndex < kWordCount; wordIndex++)
				writtenWords[wordIndex] = 0xB0F00000 + (caseIndex << 8) + wordIndex;

			render::GpuBufferUtility::Write(buffer, 0, sizeof(writtenWords), writtenWords);

			// A GPU copy reads what the CPU wrote, then the buffer returns to rest
			const TShared<render::GpuCommandBuffer> commands = pool->Create(render::GpuCommandBufferCreateInformation::Create("Buffer memory"));
			const GpuAccessState restingState = GpuBackendUtility::GetRestingState(*buffer, commands->GetQueueType());

			const GpuBufferBarrier copyBarriers[] = { GpuBufferBarrier(buffer, restingState, transferRead), GpuBufferBarrier(readback, GpuAccessState(), transferWrite) };
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(copyBarriers, 2)));
			commands->CopyBufferToBuffer(buffer, readback, 0, 0, sizeof(writtenWords));

			const GpuBufferBarrier restBarriers[] = { GpuBufferBarrier(buffer, transferRead, restingState), GpuBarrierTestUtility::CreateReadbackBarrier(readback) };
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(restBarriers, 2)));
			context->SubmitCommandBuffer(commands);
			device->WaitUntilIdle();
			{
				const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
				B3D_TEST_ASSERT(mapping.IsValid())
				if(mapping.IsValid())
					B3D_TEST_ASSERT_MSG(memcmp(mapping.GetMappedMemory(), writtenWords, sizeof(writtenWords)) == 0, StringUtility::Format("GPU copy of case {0}.", caseIndex))
			}

			// Reads only part of the buffer, at an offset
			static constexpr u32 kFirstReadWord = 8;
			static constexpr u32 kReadWordCount = 32;
			u32 readWords[kReadWordCount] = {};
			render::GpuBufferUtility::Read(buffer, kFirstReadWord * sizeof(u32), sizeof(readWords), readWords);
			B3D_TEST_ASSERT_MSG(memcmp(readWords, writtenWords + kFirstReadWord, sizeof(readWords)) == 0, StringUtility::Format("Read of case {0}.", caseIndex))
			device->WaitUntilIdle();

			if(!isMappedMemory)
				continue;

			// The CPU reads what the GPU wrote to mapped memory through Map(). A GPU copy writes the buffer, standing in for a shader.
			const TShared<render::GpuBuffer> source = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingWrite(kWordCount * sizeof(u32)));
			B3D_TEST_ASSERT(source != nullptr)
			if(source == nullptr)
				continue;

			for(u32 wordIndex = 0; wordIndex < kWordCount; wordIndex++)
				writtenWords[wordIndex] = 0xC0F00000 + (caseIndex << 8) + wordIndex;

			{
				const render::GpuBufferMappedScope mapping = source->Map(GpuMapOption::Write);
				B3D_TEST_ASSERT(mapping.IsValid())
				if(!mapping.IsValid())
					continue;

				memcpy(mapping.GetMappedMemory(), writtenWords, sizeof(writtenWords));
			}

			const TShared<render::GpuCommandBuffer> writeCommands = pool->Create(render::GpuCommandBufferCreateInformation::Create("Buffer memory GPU write"));
			const GpuAccessState sourceRestingState = GpuBackendUtility::GetRestingState(*source, writeCommands->GetQueueType());

			const GpuBufferBarrier writeBarriers[] = { GpuBufferBarrier(source, sourceRestingState, transferRead), GpuBufferBarrier(buffer, restingState, transferWrite) };
			writeCommands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(writeBarriers, 2)));
			writeCommands->CopyBufferToBuffer(source, buffer, 0, 0, sizeof(writtenWords));

			const GpuBufferBarrier hostReadBarriers[] = { GpuBufferBarrier(source, transferRead, sourceRestingState), GpuBarrierTestUtility::CreateReadbackBarrier(buffer) };
			writeCommands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(hostReadBarriers, 2)));
			context->SubmitCommandBuffer(writeCommands);
			device->WaitUntilIdle();
			{
				const render::GpuBufferMappedScope mapping = buffer->Map(GpuMapOption::Read);
				B3D_TEST_ASSERT(mapping.IsValid())
				if(mapping.IsValid())
					B3D_TEST_ASSERT_MSG(memcmp(mapping.GetMappedMemory(), writtenWords, sizeof(writtenWords)) == 0, StringUtility::Format("Map() read of case {0}.", caseIndex))
			}

			device->WaitUntilIdle();
		}
	}, "GpuBackendTestSuite::TestBufferMemory", true);
}

void GpuBackendTestSuite::TestCpuWrittenBufferRelocation()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	GetRenderThread().PostCommand([this, &device]()
	{
		const GpuBufferMemory memoryTypes[] = { GpuBufferMemory::Device, GpuBufferMemory::Mapped, GpuBufferMemory::MappedCached };
		for(GpuBufferMemory memory : memoryTypes)
		{
			// The tested buffer is 1 MB, which is too large for the holes other tests leave in memory. Otherwise it could land in the lowest of
			// those holes, with nowhere to move to. This way it follows the fillers in the free memory at the end of a heap.
			static constexpr u32 kWordCount = 256 * 1024;
			static constexpr u32 kRewrittenWordCount = kWordCount / 2;
			const GpuBufferCreateInformation bufferInformation = GpuBufferCreateInformation::CreateVertex(sizeof(u32), kWordCount, GpuBufferFlag::None, memory);

			// Buffers created before the tested one and destroyed once it exists leave free memory below it
			TArray<TShared<render::GpuBuffer>> fillerBuffers;
			for(u32 fillerIndex = 0; fillerIndex < 4; fillerIndex++)
				fillerBuffers.Add(device->CreateGpuBuffer(bufferInformation));

			const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(bufferInformation);
			B3D_TEST_ASSERT(buffer != nullptr)
			if(buffer == nullptr)
				continue;

			TArray<u32> words(kWordCount);
			for(u32 wordIndex = 0; wordIndex < kWordCount; wordIndex++)
				words[wordIndex] = 0xA0000000 + wordIndex;

			render::GpuBufferUtility::Write(buffer, 0, kWordCount * sizeof(u32), words.Data());
			device->GetTransferQueue().SubmitAllQueuedTransfers();
			device->WaitUntilIdle();

			GpuBindlessHeaps* const bindlessHeaps = device->GetBindlessHeaps();
			const auto fnReleaseMovedResources = [&device, bindlessHeaps]()
			{
				if(bindlessHeaps != nullptr)
					bindlessHeaps->ApplyPendingChanges();

				device->WaitUntilIdle();

				if(bindlessHeaps != nullptr)
					bindlessHeaps->ProcessAllReleases();

				device->ReleaseUnpinnedResources(true);
			};

			fillerBuffers.Clear();
			fnReleaseMovedResources();

			const IGpuResource* const originalNativeResource = buffer->GetGpuResource();

			// Run passes until the tested buffer moves. Each pass moves the resources highest in memory first, which may be ones other tests left
			// behind. The move's copy is queued on the transfer queue and submitted like at the end of a frame, and right after, while the GPU
			// may still be copying the contents, the CPU rewrites the first half of the buffer through GpuBufferUtility, which queues the write
			// on the transfer queue, behind the copy. Buffers explicitly allocated in host memory stay in place.
			GpuMemoryDefragmenter& defragmenter = device->GetMemoryDefragmenter();
			const bool wasEnabled = gGpuDefragmentation.Get();
			gGpuDefragmentation.Set(true);

			// Before each pass the CPU also rewrites the second half of the buffer, which stays queued on the transfer queue while the pass runs.
			// The move then copies the old native buffer after that write.
			for(u32 wordIndex = kRewrittenWordCount; wordIndex < kWordCount; wordIndex++)
				words[wordIndex] = 0xC0000000 + wordIndex;

			const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
			const TShared<GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
			const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(sizeof(u32)));

			bool isMoved = false;
			for(u32 passIndex = 0; passIndex < 256 && !isMoved; passIndex++)
			{
				// A device buffer used every frame must still be movable. Leave the read queued throughout planning.
				if(memory == GpuBufferMemory::Device)
				{
					const TShared<GpuCommandBuffer> commands = pool->Create(GpuCommandBufferCreateInformation::Create("Read before defragmentation"));
					GpuBackendUtility::CopyToStagingBuffer(*commands, buffer, 0, sizeof(u32), readback);
					context->SubmitCommandBuffer(commands, GpuQueueMask::kNone);
				}

				render::GpuBufferUtility::Write(buffer, kRewrittenWordCount * sizeof(u32), (kWordCount - kRewrittenWordCount) * sizeof(u32),
					words.Data() + kRewrittenWordCount);

				defragmenter.EndFrame();
				device->GetTransferQueue().SubmitAllQueuedTransfers();

				isMoved = buffer->GetGpuResource() != originalNativeResource;
				if(isMoved)
				{
					for(u32 wordIndex = 0; wordIndex < kRewrittenWordCount; wordIndex++)
						words[wordIndex] = 0xB0000000 + wordIndex;

					render::GpuBufferUtility::Write(buffer, 0, kRewrittenWordCount * sizeof(u32), words.Data());
					device->GetTransferQueue().SubmitAllQueuedTransfers();
				}

				device->WaitUntilIdle();
				fnReleaseMovedResources();

				if(defragmenter.GetStatistics().LastPassMoveCount == 0)
					break;
			}

			gGpuDefragmentation.Set(wasEnabled);

			const bool isMovable = memory == GpuBufferMemory::Device;
			B3D_TEST_ASSERT_MSG(isMoved == isMovable, StringUtility::Format("Memory {0}: moved {1}, expected {2}.", (u32)memory, isMoved, isMovable))

			if(isMovable)
			{
				const u32 originalWord = 0xA0000000;
				const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
				B3D_TEST_ASSERT(mapping.IsValid() && memcmp(mapping.GetMappedMemory(), &originalWord, sizeof(originalWord)) == 0)
			}

			// Each half holds the CPU's last write to it, the second half through the copy
			TArray<u32> readWords(kWordCount);
			render::GpuBufferUtility::Read(buffer, 0, kWordCount * sizeof(u32), readWords.Data());

			u32 firstDifferentWordIndex = kWordCount;
			for(u32 wordIndex = 0; wordIndex < kWordCount && firstDifferentWordIndex == kWordCount; wordIndex++)
			{
				if(readWords[wordIndex] != words[wordIndex])
					firstDifferentWordIndex = wordIndex;
			}

			B3D_TEST_ASSERT_MSG(firstDifferentWordIndex == kWordCount, StringUtility::Format("Word {0} differs after the defragmentation. Memory: {1}.",
				firstDifferentWordIndex, (u32)memory))

			device->WaitUntilIdle();
		}
	}, "GpuBackendTestSuite::TestCpuWrittenBufferRelocation", true);
}

void GpuBackendTestSuite::TestBackgroundBufferRelocation()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	if(device->GetQueueCount(GQT_TRANSFER) == 0 && device->GetQueueCount(GQT_COMPUTE) == 0)
		return;

	GetRenderThread().PostCommand([this, &device]()
	{
		// Free space below the source so that each cancelled move can be retried.
		static constexpr u32 kWordCount = 256 * 1024;
		const GpuBufferCreateInformation information = GpuBufferCreateInformation::CreateVertex(sizeof(u32), kWordCount);
		TArray<TShared<render::GpuBuffer>> fillers;
		for(u32 index = 0; index < 4; index++)
			fillers.Add(device->CreateGpuBuffer(information));

		const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(information);
		TShared<render::GpuBuffer> discarded = device->CreateGpuBuffer(information);
		const IGpuResource* original = buffer->GetGpuResource();
		const u32 initial[] = { 11, 22 };
		render::GpuBufferUtility::Write(buffer, 0, sizeof(initial), initial);
		device->GetTransferQueue().SubmitAllQueuedTransfers();
		device->WaitUntilIdle();

		fillers.Clear();
		device->ReleaseUnpinnedResources(true);

		GpuMemoryDefragmenter& defragmenter = device->GetMemoryDefragmenter();
		const bool wasEnabled = gGpuDefragmentation.Get();
		gGpuDefragmentation.Set(true);

		const bool isMappable = buffer->IsMappable();
		B3D_TEST_ASSERT(!buffer->WillMapWait(GpuMapOption::Write))

		const auto fnBeginCopy = [&](bool retry = true)
		{
			device->BeginFrame();

			// A cancelled move should yield the next frame's budget, then become eligible again.
			if(retry)
				B3D_TEST_ASSERT(!buffer->IsBeingDefragmented())

			for(u32 frame = 0; retry && frame < 16 && !buffer->IsBeingDefragmented(); frame++)
			{
				device->EndFrame();
				device->BeginFrame();
			}

			B3D_TEST_ASSERT(defragmenter.GetStatistics().PendingMoveByteCount >= buffer->GetTotalSize())
			B3D_TEST_ASSERT(buffer->GetGpuResource() == original)
			B3D_TEST_ASSERT(!original->HasQueuedTransfers())
			B3D_TEST_ASSERT(buffer->IsMappable() == isMappable)
			B3D_TEST_ASSERT(buffer->IsBeingDefragmented())
			B3D_TEST_ASSERT(buffer->WillMapWait(GpuMapOption::Write) == isMappable)
			B3D_TEST_ASSERT(!buffer->WillMapWait(GpuMapOption::Read))
			B3D_TEST_ASSERT(original->GetUseInfo(GpuAccessFlag::Read) != GpuQueueMask::kNone)
		};

		const auto fnFinishCopy = [&]()
		{
			device->GetTransferQueue().SubmitAllQueuedTransfers();
			device->WaitUntilIdle();
			device->EndFrame();
			B3D_TEST_ASSERT(defragmenter.GetStatistics().PendingMoveCount == 0)
			device->ReleaseUnpinnedResources(true);
		};

		// A busy queue carries the same copy into the next frame without blocking publication of other moves.
		SignalEvent submitThreadRelease;
		device->GetSubmitThread().QueueWaitForEvent(submitThreadRelease);
		fnBeginCopy(false);

		// Replacing a native buffer must immediately detach the pending read of the old allocation.
		B3D_TEST_ASSERT(discarded->IsBeingDefragmented())
		const bool recreated = device->GetTransferQueue().TryRecreateNativeResource(*discarded);
		B3D_TEST_ASSERT(recreated && !discarded->IsBeingDefragmented())
		B3D_TEST_ASSERT(!discarded->WillMapWait(GpuMapOption::Write))
		const IGpuResource* replacementResource = discarded->GetGpuResource();

		if(GpuSubmitThread::IsEnabled())
		{
			const u64 pendingBytes = defragmenter.GetStatistics().PendingMoveByteCount;
			defragmenter.EndFrame();
			device->BeginFrame();
			B3D_TEST_ASSERT(defragmenter.GetStatistics().PendingMoveByteCount == pendingBytes)
			B3D_TEST_ASSERT(buffer->GetGpuResource() == original)
		}

		submitThreadRelease.Signal();

		// A relocation lock acquired after planning also prevents the swap.
		{
			const GpuRelocationLock lock = buffer->LockRelocation();
			fnFinishCopy();
			B3D_TEST_ASSERT(buffer->GetGpuResource() == original)
			B3D_TEST_ASSERT(defragmenter.GetStatistics().LastPassCancelledCount > 0)
		}

		B3D_TEST_ASSERT(discarded->GetGpuResource() == replacementResource)

		// The defragmenter must not keep the buffer alive until the retry frame.
		const WeakSPtr<render::GpuBuffer> discardedBuffer = discarded;
		discarded = nullptr;
		B3D_TEST_ASSERT(discardedBuffer.expired())

		// A partial write can finish before publication. The copy must still be discarded.
		fnBeginCopy();
		const u32 replacement = 33;
		render::GpuBufferUtility::Write(buffer, sizeof(u32), sizeof(u32), &replacement, render::GpuBufferWriteFlag::NoOverwrite);
		fnFinishCopy();
		B3D_TEST_ASSERT(buffer->GetGpuResource() == original)
		B3D_TEST_ASSERT(defragmenter.GetStatistics().LastPassCancelledCount > 0)

		u32 words[2];
		render::GpuBufferUtility::Read(buffer, 0, sizeof(words), words);
		B3D_TEST_ASSERT(words[0] == initial[0] && words[1] == replacement)

		// Direct CPU access must wait for the transfer read and invalidate its result.
		u32 firstWord = initial[0];
		if(isMappable)
		{
			fnBeginCopy();

			firstWord = 44;
			{
				const render::GpuBufferMappedScope mapping = buffer->Map(GpuMapOption::Write);
				B3D_TEST_ASSERT(!buffer->IsBeingDefragmented() && !buffer->WillMapWait(GpuMapOption::Write))
				memcpy(mapping.GetMappedMemory(), &firstWord, sizeof(firstWord));
			}

			fnFinishCopy();
			B3D_TEST_ASSERT(buffer->GetGpuResource() == original)
			B3D_TEST_ASSERT(defragmenter.GetStatistics().LastPassCancelledCount > 0)

			// A mapping that is still open at the end of the frame keeps the buffer in place, even if it only reads
			fnBeginCopy();
			{
				const render::GpuBufferMappedScope mapping = buffer->Map(GpuMapOption::Read);
				fnFinishCopy();
				B3D_TEST_ASSERT(buffer->GetGpuResource() == original)
				B3D_TEST_ASSERT(defragmenter.GetStatistics().LastPassCancelledCount > 0)
				B3D_TEST_ASSERT(memcmp(mapping.GetMappedMemory(), &firstWord, sizeof(firstWord)) == 0)
			}
		}

		// An asynchronous upload must stage its write even on devices where it could normally write directly.
		fnBeginCopy();
		const TShared<u32> uploaded = B3DMakeShared<u32>(55);
		GpuAsyncUploadBatch batch;
		batch.AddBufferUpload(buffer, sizeof(u32), GpuUploadSource(uploaded, sizeof(u32)));

		bool completed = false;
		device->GetAsyncUploader().QueueBatch(std::move(batch), GpuUploadPriority::Normal, [&completed](Result result)
		{
			completed = result.IsSuccessful();
		});

		device->GetAsyncUploader().WaitForAllBatches();
		fnFinishCopy();
		B3D_TEST_ASSERT(completed)
		B3D_TEST_ASSERT(buffer->GetGpuResource() == original)
		B3D_TEST_ASSERT(defragmenter.GetStatistics().LastPassCancelledCount > 0)

		// Neither mapping for read nor a graphics read should cancel the copy.
		fnBeginCopy();
		if(isMappable)
		{
			const render::GpuBufferMappedScope read = buffer->Map(0, sizeof(u32), GpuMapOption::Read);
			B3D_TEST_ASSERT(read.IsValid())
		}

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
		const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(sizeof(initial)));
		const TShared<GpuCommandBuffer> commands = pool->Create(GpuCommandBufferCreateInformation::Create("Read during buffer relocation"));
		GpuBackendUtility::CopyToStagingBuffer(*commands, buffer, 0, sizeof(initial), readback);
		context->SubmitCommandBuffer(commands, GpuQueueMask::kNone);
		fnFinishCopy();
		gGpuDefragmentation.Set(wasEnabled);

		B3D_TEST_ASSERT(buffer->GetGpuResource() != original)
		const u32 expected[] = { firstWord, *uploaded };
		const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
		B3D_TEST_ASSERT(mapping.IsValid() && memcmp(mapping.GetMappedMemory(), expected, sizeof(expected)) == 0)

		render::GpuBufferUtility::Read(buffer, 0, sizeof(words), words);
		B3D_TEST_ASSERT(memcmp(words, expected, sizeof(expected)) == 0)
	}, "GpuBackendTestSuite::TestBackgroundBufferRelocation", true);
}

void GpuBackendTestSuite::TestBackgroundTextureRelocation()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	const bool hasCopyQueue = device->GetQueueCount(GQT_TRANSFER) != 0 || device->GetQueueCount(GQT_COMPUTE) != 0;
	if(!hasCopyQueue || !device->GetCapabilities().HasCapability(RSC_CONCURRENT_SAMPLED_TEXTURE_COPIES))
		return;

	GetRenderThread().PostCommand([this, &device]()
	{
		GpuMemoryDefragmenter& defragmenter = device->GetMemoryDefragmenter();
		const bool wasEnabled = gGpuDefragmentation.Get();
		gGpuDefragmentation.Set(true);

		const auto fnFinishCopy = [&]()
		{
			device->GetTransferQueue().SubmitAllQueuedTransfers();
			device->WaitUntilIdle();
			device->EndFrame();
			B3D_TEST_ASSERT(defragmenter.GetStatistics().PendingMoveCount == 0)

			device->WaitUntilIdle();
			device->ReleaseUnpinnedResources(true);
		};

		// Move everything other tests left behind first, so that only the textures of this test can move
		for(u32 passIndex = 0; passIndex < 256; passIndex++)
		{
			device->BeginFrame();
			fnFinishCopy();

			if(defragmenter.GetStatistics().LastPassMoveCount == 0)
				break;
		}

		static constexpr u32 kSize = 512;
		static constexpr u32 kMipLevelCount = 3;
		static constexpr u32 kLayerCount = 2;
		TextureCreateInformation information = TextureCreateInformation::Create2D(PF_RGBA8, kSize, kSize, TextureUsageFlag::StoreOnGPU);
		information.MipMapCount = kMipLevelCount - 1;
		information.ArraySliceCount = kLayerCount;

		// Free space below the textures so that each cancelled move can be retried
		TArray<TShared<render::Texture>> fillers;
		for(u32 index = 0; index < 6; index++)
			fillers.Add(device->CreateTexture(information));

		const TShared<render::Texture> texture = device->CreateTexture(information);
		TShared<render::Texture> recreatedTexture = device->CreateTexture(information);
		TShared<render::Texture> unwrittenTexture = device->CreateTexture(information);

		// Every subresource holds a different value
		const auto fnWrite = [](const TShared<render::Texture>& destination, u32 mipLevel, u32 layer, u8 value)
		{
			const TShared<PixelData> pixels = PixelData::Create(kSize >> mipLevel, kSize >> mipLevel, 1, PF_RGBA8);
			memset(pixels->GetData(), value, pixels->GetSize());
			render::TextureUtility::Write(destination, *pixels, mipLevel, layer);
		};

		const auto fnUpload = [&device](const TShared<render::Texture>& destination, u32 mipLevel, u32 layer, u8 value)
		{
			const TShared<PixelData> pixels = PixelData::Create(kSize >> mipLevel, kSize >> mipLevel, 1, PF_RGBA8);
			memset(pixels->GetData(), value, pixels->GetSize());

			GpuAsyncUploadBatch batch;
			batch.AddTextureUpload(destination, layer, mipLevel, 1, PF_RGBA8, GpuUploadSource(TShared<const void>(pixels, pixels->GetData()), pixels->GetSize()));

			bool isUploaded = false;
			device->GetAsyncUploader().QueueBatch(std::move(batch), GpuUploadPriority::Normal, [&isUploaded](Result result) { isUploaded = result.IsSuccessful(); });
			device->GetAsyncUploader().WaitForAllBatches();
			return isUploaded;
		};

		u8 values[kLayerCount][kMipLevelCount];
		for(u32 layer = 0; layer < kLayerCount; layer++)
		{
			for(u32 mipLevel = 0; mipLevel < kMipLevelCount; mipLevel++)
			{
				values[layer][mipLevel] = (u8)(1 + layer * kMipLevelCount + mipLevel);
				B3D_TEST_ASSERT(fnUpload(texture, mipLevel, layer, values[layer][mipLevel]))
				fnWrite(recreatedTexture, mipLevel, layer, values[layer][mipLevel]);
			}
		}

		device->GetTransferQueue().SubmitAllQueuedTransfers();
		device->WaitUntilIdle();

		fillers.Clear();
		device->ReleaseUnpinnedResources(true);

		const IGpuResource* const original = texture->GetGpuResource();
		const auto fnBeginCopy = [&]()
		{
			// A cancelled move should yield the budget of the next frames, then become eligible again
			device->BeginFrame();
			for(u32 frame = 0; frame < 16 && defragmenter.GetStatistics().PendingMoveCount == 0; frame++)
			{
				device->EndFrame();
				device->BeginFrame();
			}

			B3D_TEST_ASSERT(defragmenter.GetStatistics().PendingMoveCount > 0)
			B3D_TEST_ASSERT(texture->GetGpuResource() == original)
			B3D_TEST_ASSERT(!original->HasQueuedTransfers())
		};

		// Textures without contents only move at frame end. A new native resource and a relocation lock acquired after planning discard the copy.
		fnBeginCopy();
		B3D_TEST_ASSERT(defragmenter.GetStatistics().PendingMoveCount == 2)
		B3D_TEST_ASSERT(!unwrittenTexture->GetGpuResource()->IsBound())
		B3D_TEST_ASSERT(device->GetTransferQueue().TryRecreateNativeResource(*recreatedTexture))

		const IGpuResource* const recreatedResource = recreatedTexture->GetGpuResource();
		{
			const GpuRelocationLock lock = texture->LockRelocation();
			const GpuRelocationLock recreatedTextureLock = recreatedTexture->LockRelocation();
			fnFinishCopy();
		}

		B3D_TEST_ASSERT(texture->GetGpuResource() == original)
		B3D_TEST_ASSERT(recreatedTexture->GetGpuResource() == recreatedResource)
		B3D_TEST_ASSERT(defragmenter.GetStatistics().LastPassCancelledCount == 2)

		recreatedTexture = nullptr;
		unwrittenTexture = nullptr;
		device->ReleaseUnpinnedResources(true);

		// A write to one subresource can finish before publication. The copy must still be discarded.
		fnBeginCopy();
		values[1][1] = 0xAB;
		fnWrite(texture, 1, 1, values[1][1]);
		fnFinishCopy();
		B3D_TEST_ASSERT(texture->GetGpuResource() == original)
		B3D_TEST_ASSERT(defragmenter.GetStatistics().LastPassCancelledCount > 0)

		// So must the copy that an async upload overlaps, although the upload also releases its relocation lock before publication
		fnBeginCopy();
		values[1][0] = 0xBC;
		B3D_TEST_ASSERT(fnUpload(texture, 0, 1, values[1][0]))
		B3D_TEST_ASSERT(!texture->IsRelocationLocked())
		fnFinishCopy();
		B3D_TEST_ASSERT(texture->GetGpuResource() == original)
		B3D_TEST_ASSERT(defragmenter.GetStatistics().LastPassCancelledCount > 0)

		// Reads on the graphics queue shouldn't cancel the copy
		const ImageSubresourcePitch pitch = texture->GetStagingBufferPitchForSubresource(0, 0);
		const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(pitch.RowPitch * pitch.SliceHeight * sizeof(u32)));
		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);

		fnBeginCopy();
		const TShared<GpuCommandBuffer> commands = pool->Create(GpuCommandBufferCreateInformation::Create("Read during texture relocation"));
		GpuBackendUtility::CopyToStagingBuffer(*commands, texture, 0, 0, readback);
		context->SubmitCommandBuffer(commands, GpuQueueMask::kNone);
		fnFinishCopy();
		gGpuDefragmentation.Set(wasEnabled);

		B3D_TEST_ASSERT(texture->GetGpuResource() != original)
		{
			const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
			B3D_TEST_ASSERT(mapping.IsValid() && *(const u8*)mapping.GetMappedMemory() == values[0][0])
		}

		// The first and last pixels of every subresource moved with the texture, and it can still be written
		values[0][2] = 0xCD;
		fnWrite(texture, 2, 0, values[0][2]);
		for(u32 layer = 0; layer < kLayerCount; layer++)
		{
			for(u32 mipLevel = 0; mipLevel < kMipLevelCount; mipLevel++)
			{
				const TShared<PixelData> pixels = PixelData::Create(kSize >> mipLevel, kSize >> mipLevel, 1, PF_RGBA8);
				render::TextureUtility::Read(texture, *pixels, mipLevel, layer);

				const u8* const data = pixels->GetData();
				B3D_TEST_ASSERT_MSG(data[0] == values[layer][mipLevel] && data[pixels->GetSize() - 1] == values[layer][mipLevel],
					StringUtility::Format("Mip level {0} of layer {1} differs after the move.", mipLevel, layer))
			}
		}

		device->WaitUntilIdle();
	}, "GpuBackendTestSuite::TestBackgroundTextureRelocation", true);
}

void GpuBackendTestSuite::TestRelocationDuringSubmission()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	GetRenderThread().PostCommand([this, &device]
	{
		const u32 words[] = { 1, 2, 3, 4 };
		const GpuBufferCreateInformation information = GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), 4, GpuBufferFlag::GpuWrite);
		const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(information);
		const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(sizeof(words)));
		B3D_TEST_ASSERT(buffer != nullptr && readback != nullptr)
		if(!buffer || !readback)
			return;

		const IGpuResource* const original = buffer->GetGpuResource();

		GpuMemoryManager& memoryManager = device->GetMemoryManager();
		const GpuMemoryRequirements requirements = memoryManager.GetMemoryRequirements(information);
		IGpuAllocator& allocator = memoryManager.GetPersistentAllocator(requirements.MemoryType);
		GpuAllocation allocation;
		B3D_TEST_ASSERT(allocator.TryAllocate(requirements.Size, (u32)requirements.Alignment, allocation))
		if(!allocation.IsOwned())
			return;

		TShared<render::GpuBuffer> target = device->CreateGpuBuffer(information, allocation);
		B3D_TEST_ASSERT(target != nullptr)
		if(!target)
		{
			allocator.Free(allocation);
			return;
		}

		const IGpuResource* const destination = target->GetGpuResource();
		GpuTransferQueue& transfers = device->GetTransferQueue();

		// Use a real GPU write even when device memory is mapped, followed by a read of the same allocation.
		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
		const TShared<GpuCommandBuffer> commands = pool->Create(GpuCommandBufferCreateInformation::Create("Write and read before relocation"));
		GpuBufferUtility::Write(buffer, 0, sizeof(words), words, GpuBufferWriteFlag::Normal, commands);
		GpuBackendUtility::CopyToStagingBuffer(*commands, buffer, 0, sizeof(words), readback);

		B3D_TEST_ASSERT(original->HasUnsubmittedReferences())
		B3D_TEST_ASSERT(!transfers.TryQueueRelocation(buffer, target))
		B3D_TEST_ASSERT(buffer->GetGpuResource() == original && target->GetGpuResource() == destination)

		// Planning must skip both resources before reserving any destination memory for them.
		if(allocator.SupportsDefragmentation())
		{
			const TShared<render::GpuBuffer> lockedBuffer = device->CreateGpuBuffer(information);
			B3D_TEST_ASSERT(lockedBuffer != nullptr)
			if(!lockedBuffer)
				return;

			const GpuRelocationLock lock = lockedBuffer->LockRelocation();
			GpuMemoryDefragmenter& defragmenter = device->GetMemoryDefragmenter();
			const bool wasEnabled = gGpuDefragmentation.Get();
			gGpuDefragmentation.Set(true);
			defragmenter.EndFrame();
			gGpuDefragmentation.Set(wasEnabled);

			const GpuDefragmentationStatistics& statistics = defragmenter.GetStatistics();
			B3D_TEST_ASSERT(statistics.LastPassLockedCount > 0)
			B3D_TEST_ASSERT(statistics.LastPassUnsubmittedCount > 0)
			B3D_TEST_ASSERT(buffer->GetGpuResource() == original)
		}

		// Discard the second writer both during recording and after End(). Only the first writer should remain bound.
		for(bool endRecording : { false, true })
		{
			const TShared<GpuCommandBufferPool> discardedPool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
			const TShared<GpuCommandBuffer> discarded = discardedPool->Create(GpuCommandBufferCreateInformation::Create("Discarded writer"));
			const u32 replacement = 99;
			GpuBufferUtility::Write(buffer, 0, sizeof(replacement), &replacement, GpuBufferWriteFlag::Normal, discarded);

			if(endRecording)
				discarded->End();

			B3D_TEST_ASSERT(original->GetBoundCount() == 2)
			B3D_TEST_ASSERT(original->HasUnsubmittedReferences())
			B3D_TEST_ASSERT(!transfers.TryQueueRelocation(buffer, target))
		}

		B3D_TEST_ASSERT(original->GetBoundCount() == 1)
		context->SubmitCommandBuffer(commands, GpuQueueMask::kNone);

		B3D_TEST_ASSERT(!original->HasUnsubmittedReferences())
		B3D_TEST_ASSERT(transfers.TryQueueRelocation(buffer, target))
		B3D_TEST_ASSERT(buffer->GetGpuResource() == destination && target->GetGpuResource() == original)

		// The queued move must keep the original allocation alive when the holder goes away.
		B3D_TEST_ASSERT(original->GetPinCount() > 0)
		target.reset();

		const u32 lastWord = 8;
		GpuBufferUtility::Write(buffer, 3 * sizeof(u32), sizeof(lastWord), &lastWord);

		u32 actual[4] = {};
		GpuBufferUtility::Read(buffer, 0, sizeof(actual), actual);
		B3D_TEST_ASSERT(actual[0] == 1 && actual[1] == 2 && actual[2] == 3 && actual[3] == lastWord)

		device->WaitUntilIdle();
		const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
		B3D_TEST_ASSERT(mapping.IsValid() && memcmp(mapping.GetMappedMemory(), words, sizeof(words)) == 0)
	}, "GpuBackendTestSuite::TestRelocationDuringSubmission", true);
}

void GpuBackendTestSuite::TestRelocationLocks()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	GetRenderThread().PostCommand([this, &device]
	{
		// Prepare both ends of a move, as the defragmenter does before queuing it.
		GpuMemoryManager& memoryManager = device->GetMemoryManager();
		const GpuBufferCreateInformation information = GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), 16, GpuBufferFlag::None);
		const GpuMemoryRequirements requirements = memoryManager.GetMemoryRequirements(information);
		IGpuAllocator& allocator = memoryManager.GetPersistentAllocator(requirements.MemoryType);

		GpuAllocation allocation;
		B3D_TEST_ASSERT(allocator.TryAllocate(requirements.Size, (u32)requirements.Alignment, allocation))
		if(!allocation.IsOwned())
			return;

		const TShared<render::GpuBuffer> source = device->CreateGpuBuffer(information);
		const TShared<render::GpuBuffer> target = device->CreateGpuBuffer(information, allocation);
		B3D_TEST_ASSERT(source != nullptr && target != nullptr)
		if(!source || !target)
			return;

		const IGpuResource* const original = source->GetGpuResource();
		const IGpuResource* const destination = target->GetGpuResource();
		GpuTransferQueue& queue = device->GetTransferQueue();

		// A lock acquired off the render thread after planning must cancel the move.
		GpuRelocationLock sourceLock;
		std::thread lockWorker([&] { sourceLock = source->LockRelocation(); });
		lockWorker.join();

		B3D_TEST_ASSERT(!queue.TryQueueRelocation(source, target))
		B3D_TEST_ASSERT(source->GetGpuResource() == original && target->GetGpuResource() == destination)
		sourceLock.Release();

		// A locked target must also leave the source available for a later move.
		GpuRelocationLock targetLock = target->LockRelocation();
		B3D_TEST_ASSERT(!queue.TryQueueRelocation(source, target))
		B3D_TEST_ASSERT(source->GetGpuResource() == original && target->GetGpuResource() == destination)
		targetLock.Release();

		// Race a lock against the actual exchange. Whichever wins, the handle must stay stable until release.
		const IGpuResource* observed = nullptr;
		std::thread worker([&]
		{
			sourceLock = source->LockRelocation();
			observed = source->GetGpuResource();
		});

		const bool moved = queue.TryQueueRelocation(source, target);
		worker.join();

		B3D_TEST_ASSERT(observed == (moved ? destination : original))
		B3D_TEST_ASSERT(source->GetGpuResource() == observed)
		sourceLock.Release();

		if(!moved)
			B3D_TEST_ASSERT(queue.TryQueueRelocation(source, target))

		B3D_TEST_ASSERT(source->GetGpuResource() == destination && target->GetGpuResource() == original)

		queue.SubmitAllQueuedTransfers();
		device->WaitUntilIdle();
	}, "GpuBackendTestSuite::TestRelocationLocks", true);
}

void GpuBackendTestSuite::TestMappedScopes()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	GetRenderThread().PostCommand([this, &device]
	{
		GpuTransferQueue& transferQueue = device->GetTransferQueue();

		// Textures report they are mappable only if mapping works
		for(TextureUsageFlag usage : { TextureUsageFlag::Default, TextureUsageFlag::StoreOnCPUWithGPUAccess })
		{
			TextureCreateInformation textureInformation = TextureCreateInformation::Create2D(PF_RGBA8, 16, 16);
			textureInformation.Usage = usage;

			const TShared<render::Texture> texture = device->CreateTexture(textureInformation);
			B3D_TEST_ASSERT(texture != nullptr)
			if(texture == nullptr || !texture->IsMappable())
				continue;

			{
				const render::GpuTextureMappedScope mapping = texture->Map(0, 0, GpuMapOption::Write);
				B3D_TEST_ASSERT(mapping.IsValid())
				B3D_TEST_ASSERT(texture->IsRelocationLocked())
				B3D_TEST_ASSERT(!transferQueue.TryRecreateNativeResource(*texture))
			}

			B3D_TEST_ASSERT(!texture->IsRelocationLocked())
			B3D_TEST_ASSERT(transferQueue.TryRecreateNativeResource(*texture))
		}

		static constexpr u32 kWordCount = 64 * 1024;
		static constexpr u32 kSize = kWordCount * sizeof(u32);
		const GpuBufferCreateInformation information = GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kWordCount);

		const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(information);
		B3D_TEST_ASSERT(buffer != nullptr)
		if(buffer == nullptr || !buffer->IsMappable())
			return;

		// Creates a buffer that can receive the tested one, as the defragmenter does
		const auto fnCreateTarget = [&device, &information]() -> TShared<render::GpuBuffer>
		{
			GpuMemoryManager& memoryManager = device->GetMemoryManager();
			const GpuMemoryRequirements requirements = memoryManager.GetMemoryRequirements(information);

			GpuAllocation allocation;
			if(!memoryManager.GetPersistentAllocator(requirements.MemoryType).TryAllocate(requirements.Size, (u32)requirements.Alignment, allocation))
				return nullptr;

			return device->CreateGpuBuffer(information, allocation);
		};

		TArray<u32> words(kWordCount);
		for(u32 wordIndex = 0; wordIndex < kWordCount; wordIndex++)
			words[wordIndex] = 0xA0000000 + wordIndex;

		const auto fnHasExpectedWords = [&buffer, &words]()
		{
			TArray<u32> readWords(kWordCount);
			render::GpuBufferUtility::Read(buffer, 0, kSize, readWords.Data());

			return memcmp(readWords.Data(), words.Data(), kSize) == 0;
		};

		// Neither a move nor a discard can replace the memory of an open mapping
		const IGpuResource* const original = buffer->GetGpuResource();
		TShared<render::GpuBuffer> target = fnCreateTarget();
		B3D_TEST_ASSERT(target != nullptr)
		if(target == nullptr)
			return;

		{
			render::GpuBufferMappedScope mapping = buffer->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(buffer->IsRelocationLocked())
			B3D_TEST_ASSERT(!transferQueue.TryQueueRelocation(buffer, target))
			B3D_TEST_ASSERT(!transferQueue.TryRecreateNativeResource(*buffer))
			B3D_TEST_ASSERT(buffer->GetGpuResource() == original)

			memcpy(mapping.GetMappedMemory(), words.Data(), kSize);

			mapping.Unmap();
			B3D_TEST_ASSERT(!buffer->IsRelocationLocked())
		}

		B3D_TEST_ASSERT(fnHasExpectedWords())

		// The new memory has no contents until the queued copy runs, so reading it must wait
		B3D_TEST_ASSERT(!buffer->WillMapWait(GpuMapOption::Read) && !buffer->WillMapWait(GpuMapOption::Write))
		B3D_TEST_ASSERT(transferQueue.TryQueueRelocation(buffer, target))
		B3D_TEST_ASSERT(buffer->GetGpuResource() != original)
		B3D_TEST_ASSERT(buffer->WillMapWait(GpuMapOption::Read) && buffer->WillMapWait(GpuMapOption::Write))
		{
			const render::GpuBufferMappedScope mapping = buffer->Map(GpuMapOption::Read);
			B3D_TEST_ASSERT(mapping.IsValid() && memcmp(mapping.GetMappedMemory(), words.Data(), kSize) == 0)
		}

		B3D_TEST_ASSERT(!buffer->WillMapWait(GpuMapOption::Read) && !buffer->WillMapWait(GpuMapOption::Write))

		// The copy must not overwrite a write that follows it
		target = fnCreateTarget();
		B3D_TEST_ASSERT(target != nullptr && transferQueue.TryQueueRelocation(buffer, target))
		{
			words[1] = 0xB0000000;
			const render::GpuBufferMappedScope mapping = buffer->Map(sizeof(u32), sizeof(u32), GpuMapOption::Write);
			memcpy(mapping.GetMappedMemory(), &words[1], sizeof(u32));
		}

		transferQueue.SubmitAllQueuedTransfers();
		B3D_TEST_ASSERT(fnHasExpectedWords())

		// Simulate a copy that has left the transfer queue but hasn't finished writing the buffer. A write that doesn't touch memory the GPU
		// uses must still be staged, as the copy covers the entire buffer.
		device->WaitUntilIdle();
		IGpuResource& resource = *buffer->GetGpuResource();
		const GpuQueueId graphics(GQT_GRAPHICS, 0);
		resource.NotifyBound();
		resource.NotifyUsed(graphics, GpuAccessFlag::Write);
		B3D_TEST_ASSERT(buffer->WillMapWait(GpuMapOption::Write | GpuMapOption::NoOverwrite))

		words[2] = 0xC0000000;
		render::GpuBufferUtility::Write(buffer, 2 * sizeof(u32), sizeof(u32), &words[2], render::GpuBufferWriteFlag::NoOverwrite);
		B3D_TEST_ASSERT(resource.HasQueuedTransfers())
		resource.NotifyDone(graphics, GpuAccessFlag::Write);

		B3D_TEST_ASSERT(fnHasExpectedWords())
		device->WaitUntilIdle();
	}, "GpuBackendTestSuite::TestMappedScopes", true);
}

void GpuBackendTestSuite::TestResourceChangeStamps()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	GetRenderThread().PostCommand([this, &device]()
	{
		GpuTransferQueue& transferQueue = device->GetTransferQueue();

		// Parameter sets find out through the change stamp that a buffer or texture has a new native resource
		TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), 16, GpuBufferFlag::None));
		B3D_TEST_ASSERT(buffer != nullptr)
		if(buffer != nullptr)
		{
			const u32 changeStamp = buffer->GetChangeStamp();
			B3D_TEST_ASSERT(changeStamp != 0 && changeStamp != kGpuChangeStampUnresolved)
			B3D_TEST_ASSERT(buffer->GetChangeStamp() == changeStamp)

			{
				GpuRelocationLock first = buffer->LockRelocation();
				GpuRelocationLock second = buffer->LockRelocation();
				B3D_TEST_ASSERT(buffer->IsRelocationLocked())
				B3D_TEST_ASSERT(!transferQueue.TryRecreateNativeResource(*buffer))

				first = std::move(second);
				second.Release();
				B3D_TEST_ASSERT(buffer->IsRelocationLocked())
				B3D_TEST_ASSERT(!transferQueue.TryRecreateNativeResource(*buffer))
				B3D_TEST_ASSERT(buffer->GetChangeStamp() == changeStamp)
			}

			B3D_TEST_ASSERT(!buffer->IsRelocationLocked())
			B3D_TEST_ASSERT(transferQueue.TryRecreateNativeResource(*buffer))
			B3D_TEST_ASSERT(buffer->GetChangeStamp() != changeStamp)

			// A lock can outlive the caller's last reference to the buffer.
			const std::weak_ptr<render::GpuBuffer> owner = buffer;
			GpuRelocationLock relocationLock = buffer->LockRelocation();
			buffer = nullptr;

			GpuRelocationLock movedLock(std::move(relocationLock));
			relocationLock.Release();
			B3D_TEST_ASSERT(!owner.expired())

			movedLock.Release();
			B3D_TEST_ASSERT(owner.expired())
		}

		TextureCreateInformation textureInformation;
		textureInformation.Name = "Change stamp texture";
		textureInformation.Width = 4;
		textureInformation.Height = 4;
		textureInformation.Format = PF_RGBA8;
		textureInformation.Usage = TextureUsageFlag::Default;

		const TShared<render::Texture> texture = device->CreateTexture(textureInformation);
		B3D_TEST_ASSERT(texture != nullptr)
		if(texture != nullptr)
		{
			const u32 changeStamp = texture->GetChangeStamp();
			B3D_TEST_ASSERT(changeStamp != 0 && changeStamp != kGpuChangeStampUnresolved)
			B3D_TEST_ASSERT(texture->GetChangeStamp() == changeStamp)

			GpuRelocationLock relocationLock = texture->LockRelocation();
			B3D_TEST_ASSERT(!transferQueue.TryRecreateNativeResource(*texture))
			B3D_TEST_ASSERT(texture->GetChangeStamp() == changeStamp)

			relocationLock.Release();
			B3D_TEST_ASSERT(transferQueue.TryRecreateNativeResource(*texture))
			B3D_TEST_ASSERT(texture->GetChangeStamp() != changeStamp)
		}

		device->WaitUntilIdle();
	}, "GpuBackendTestSuite::TestResourceChangeStamps", true);
}

void GpuBackendTestSuite::TestTransferQueue()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	GetRenderThread().PostCommand([this, &device]()
	{
		static constexpr u32 kWordCount = 64;
		static constexpr u32 kSize = kWordCount * sizeof(u32);

		GpuTransferQueue& transferQueue = device->GetTransferQueue();
		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<render::GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
		const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);

		// Buffers shaders write are never written through a mapping, so their writes go through the transfer queue
		const auto fnCreateBuffer = [&device](GpuBufferMemory memory, GpuBufferFlags flags = GpuBufferFlag::GpuWrite)
		{
			return device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kWordCount, flags, memory));
		};

		const auto fnFillWords = [](u32* words, u32 firstValue)
		{
			for(u32 wordIndex = 0; wordIndex < kWordCount; wordIndex++)
				words[wordIndex] = firstValue + wordIndex;
		};

		const auto fnHasQueuedTransfers = [](const render::GpuBuffer& buffer)
		{
			return buffer.GetGpuResource()->HasQueuedTransfers();
		};

		// Records a copy of @p buffer into a new readback buffer, at rest before and after
		struct Readback
		{
			TShared<render::GpuCommandBuffer> Commands;
			TShared<render::GpuBuffer> Buffer;
		};

		const auto fnRecordReadback = [&](const TShared<render::GpuBuffer>& buffer, const TShared<render::GpuCommandBuffer>& commands)
		{
			Readback readback;
			readback.Commands = commands;
			readback.Buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(kSize));

			const GpuAccessState restingState = GpuBackendUtility::GetRestingState(*buffer, commands->GetQueueType());
			const GpuBufferBarrier copyBarriers[] = { GpuBufferBarrier(buffer, restingState, transferRead), GpuBufferBarrier(readback.Buffer, GpuAccessState(), transferWrite) };
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(copyBarriers, 2)));
			commands->CopyBufferToBuffer(buffer, readback.Buffer, 0, 0, kSize);

			const GpuBufferBarrier restBarriers[] = { GpuBufferBarrier(buffer, transferRead, restingState), GpuBarrierTestUtility::CreateReadbackBarrier(readback.Buffer) };
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(restBarriers, 2)));

			return readback;
		};

		const auto fnCreateReadback = [&](const TShared<render::GpuBuffer>& buffer, const char* name)
		{
			return fnRecordReadback(buffer, pool->Create(render::GpuCommandBufferCreateInformation::Create(name)));
		};

		// Submits @p readback, waits for it, and returns true if it read @p expectedWords
		const auto fnSubmitAndCompare = [&](const Readback& readback, const u32* expectedWords)
		{
			context->SubmitCommandBuffer(readback.Commands);
			device->WaitUntilIdle();

			const render::GpuBufferMappedScope mapping = readback.Buffer->Map(GpuMapOption::Read);
			return mapping.IsValid() && memcmp(mapping.GetMappedMemory(), expectedWords, kSize) == 0;
		};

		// Queues an upload of @p firstValue onwards into @p buffer through a staging buffer of its own
		const auto fnQueueStagingUpload = [&](const TShared<render::GpuBuffer>& buffer, u32 firstValue)
		{
			GpuStagingBuffer staging = transferQueue.CreateStagingWriteBuffer(kSize);
			{
				const render::GpuBufferMappedScope mapping = staging.GetBuffer()->Map(GpuMapOption::Write);
				fnFillWords((u32*)mapping.GetMappedMemory(), firstValue);
			}

			transferQueue.QueueUpload(std::move(staging), buffer, 0, kSize);
		};

		const TShared<render::GpuBuffer> buffer = fnCreateBuffer(GpuBufferMemory::Device);
		const TShared<render::GpuBuffer> scratchBuffer = fnCreateBuffer(GpuBufferMemory::Device);
		B3D_TEST_ASSERT(buffer != nullptr && scratchBuffer != nullptr)
		if(buffer == nullptr || scratchBuffer == nullptr)
			return;

		u32 words[kWordCount];

		// A queued write runs before a command buffer recorded after it
		{
			fnFillWords(words, 0xA0000000);
			render::GpuBufferUtility::Write(buffer, 0, kSize, words);
			B3D_TEST_ASSERT(fnHasQueuedTransfers(*buffer))

			B3D_TEST_ASSERT(fnSubmitAndCompare(fnCreateReadback(buffer, "Queued write"), words))
			B3D_TEST_ASSERT(!fnHasQueuedTransfers(*buffer))
		}

		// A discarding write to a buffer a recorded command buffer uses gives the buffer a new native buffer, so each command buffer reads the
		// contents it was recorded after
		const GpuBufferMemory recreatedMemories[] = { GpuBufferMemory::Device, GpuBufferMemory::Mapped };
		for(GpuBufferMemory memory : recreatedMemories)
		{
			const TShared<render::GpuBuffer> recreatedBuffer = fnCreateBuffer(memory, memory == GpuBufferMemory::Device ? GpuBufferFlag::GpuWrite : GpuBufferFlag::None);
			B3D_TEST_ASSERT(recreatedBuffer != nullptr)
			if(recreatedBuffer == nullptr)
				continue;

			u32 firstWords[kWordCount];
			fnFillWords(firstWords, 0xA1000000 + ((u32)memory << 16));
			render::GpuBufferUtility::Write(recreatedBuffer, 0, kSize, firstWords);
			transferQueue.SubmitQueuedTransfers(*recreatedBuffer);
			device->WaitUntilIdle();

			const Readback firstReadback = fnCreateReadback(recreatedBuffer, "Read before discard");

			u32 secondWords[kWordCount];
			fnFillWords(secondWords, 0xA2000000 + ((u32)memory << 16));
			render::GpuBufferUtility::Write(recreatedBuffer, 0, kSize, secondWords, GpuBufferWriteFlag::Discard);

			const Readback secondReadback = fnCreateReadback(recreatedBuffer, "Read after discard");

			B3D_TEST_ASSERT_MSG(fnSubmitAndCompare(firstReadback, firstWords), StringUtility::Format("Memory {0}: read before discard.", (u32)memory))
			B3D_TEST_ASSERT_MSG(fnSubmitAndCompare(secondReadback, secondWords), StringUtility::Format("Memory {0}: read after discard.", (u32)memory))
		}

		// Queued writes run in order, and a write that covers an earlier queued write replaces it
		{
			fnFillWords(words, 0xA3000000);
			render::GpuBufferUtility::Write(buffer, 0, kSize, words);

			u32 firstPartialWords[16];
			u32 secondPartialWords[16];
			for(u32 wordIndex = 0; wordIndex < 16; wordIndex++)
			{
				firstPartialWords[wordIndex] = 0xA4000000 + wordIndex;
				secondPartialWords[wordIndex] = 0xA5000000 + wordIndex;
			}

			render::GpuBufferUtility::Write(buffer, 16 * sizeof(u32), sizeof(firstPartialWords), firstPartialWords);
			render::GpuBufferUtility::Write(buffer, 24 * sizeof(u32), sizeof(secondPartialWords), secondPartialWords);
			memcpy(words + 16, firstPartialWords, sizeof(firstPartialWords));
			memcpy(words + 24, secondPartialWords, sizeof(secondPartialWords));

			B3D_TEST_ASSERT(fnSubmitAndCompare(fnCreateReadback(buffer, "Ordered writes"), words))

			u32 replacedWords[kWordCount];
			fnFillWords(replacedWords, 0xA6000000);
			render::GpuBufferUtility::Write(buffer, 0, kSize, replacedWords);

			fnFillWords(words, 0xA7000000);
			render::GpuBufferUtility::Write(buffer, 0, kSize, words);

			B3D_TEST_ASSERT(fnSubmitAndCompare(fnCreateReadback(buffer, "Replaced write"), words))
		}

		// A submitted command buffer takes the writes queued before it. A write queued after the submission, while the submit thread lags and
		// hasn't recorded them yet, doesn't join or replace them.
		{
			u32 firstWords[kWordCount];
			u32 secondWords[kWordCount];
			fnFillWords(firstWords, 0xB4000000);
			fnFillWords(secondWords, 0xB5000000);

			SignalEvent submitThreadRelease;
			device->GetSubmitThread().QueueWaitForEvent(submitThreadRelease);

			render::GpuBufferUtility::Write(buffer, 0, kSize, firstWords);
			const Readback firstReadback = fnCreateReadback(buffer, "Reads the first write");
			context->SubmitCommandBuffer(firstReadback.Commands);

			render::GpuBufferUtility::Write(buffer, 0, kSize, secondWords);
			const Readback secondReadback = fnCreateReadback(buffer, "Reads the second write");
			context->SubmitCommandBuffer(secondReadback.Commands);

			submitThreadRelease.Signal();
			device->WaitUntilIdle();

			const auto fnReadbackMatches = [](const Readback& readback, const u32* expectedWords)
			{
				const render::GpuBufferMappedScope mapping = readback.Buffer->Map(GpuMapOption::Read);
				return mapping.IsValid() && memcmp(mapping.GetMappedMemory(), expectedWords, kSize) == 0;
			};

			B3D_TEST_ASSERT(fnReadbackMatches(firstReadback, firstWords))
			B3D_TEST_ASSERT(fnReadbackMatches(secondReadback, secondWords))
		}

		// A write nothing pulls in runs at the end of the frame, and Read() sees writes queued before it
		{
			fnFillWords(words, 0xA8000000);
			render::GpuBufferUtility::Write(buffer, 0, kSize, words);

			device->EndFrame();
			device->WaitUntilIdle();
			B3D_TEST_ASSERT(!fnHasQueuedTransfers(*buffer))
			B3D_TEST_ASSERT(fnSubmitAndCompare(fnCreateReadback(buffer, "End of frame write"), words))

			fnFillWords(words, 0xA9000000);
			render::GpuBufferUtility::Write(buffer, 0, kSize, words);

			u32 readWords[kWordCount] = {};
			render::GpuBufferUtility::Read(buffer, 0, kSize, readWords);
			B3D_TEST_ASSERT(memcmp(readWords, words, kSize) == 0)
			device->WaitUntilIdle();
		}

		// A write to a bindless buffer stays queued until a command buffer uses the buffer or binds a bindless heap
		if(device->GetBindlessHeaps() != nullptr)
		{
			const TShared<render::GpuBuffer> bindlessBuffer = fnCreateBuffer(GpuBufferMemory::Device, GpuBufferFlag::GpuWrite | GpuBufferFlag::Bindless);
			B3D_TEST_ASSERT(bindlessBuffer != nullptr)
			if(bindlessBuffer != nullptr)
			{
				fnFillWords(words, 0xAA000000);
				render::GpuBufferUtility::Write(bindlessBuffer, 0, kSize, words);
				B3D_TEST_ASSERT(transferQueue.HasBindlessTransfers())

				context->SubmitCommandBuffer(pool->Create(render::GpuCommandBufferCreateInformation::Create("Unrelated")));
				device->GetSubmitThread().WaitUntilIdle();
				B3D_TEST_ASSERT(fnHasQueuedTransfers(*bindlessBuffer) && transferQueue.HasBindlessTransfers())

				B3D_TEST_ASSERT(fnSubmitAndCompare(fnCreateReadback(bindlessBuffer, "Bindless write"), words))
				B3D_TEST_ASSERT(!fnHasQueuedTransfers(*bindlessBuffer) && !transferQueue.HasBindlessTransfers())
			}
		}

		// Uploads through other staging buffers over later frames don't reuse the memory of a staging buffer created before them and
		// queued after them
		{
			GpuStagingBuffer heldStaging = transferQueue.CreateStagingWriteBuffer(kSize);
			B3D_TEST_ASSERT(heldStaging.GetBuffer() != nullptr)
			device->EndFrame();

			fnFillWords(words, 0xAB000000);
			{
				const render::GpuBufferMappedScope mapping = heldStaging.GetBuffer()->Map(GpuMapOption::Write);
				memcpy(mapping.GetMappedMemory(), words, kSize);
			}

			for(u32 frameIndex = 0; frameIndex < 4; frameIndex++)
			{
				fnQueueStagingUpload(scratchBuffer, 0xEE000000 + (frameIndex << 16));
				device->EndFrame();
				device->WaitUntilIdle();
			}

			transferQueue.QueueUpload(std::move(heldStaging), buffer, 0, kSize);
			B3D_TEST_ASSERT(fnSubmitAndCompare(fnCreateReadback(buffer, "Held staging"), words))
		}

		// The same holds for a copy recorded into a command buffer that is submitted frames later
		{
			const TShared<render::GpuCommandBuffer> lateCommands = pool->Create(render::GpuCommandBufferCreateInformation::Create("Late upload"));

			fnFillWords(words, 0xAC000000);
			render::GpuBufferUtility::Write(buffer, 0, kSize, words, GpuBufferWriteFlag::Normal, lateCommands);
			B3D_TEST_ASSERT(!fnHasQueuedTransfers(*buffer))

			for(u32 frameIndex = 0; frameIndex < 4; frameIndex++)
			{
				fnQueueStagingUpload(scratchBuffer, 0xEF000000 + (frameIndex << 16));
				device->EndFrame();
				device->WaitUntilIdle();
			}

			B3D_TEST_ASSERT(fnSubmitAndCompare(fnRecordReadback(buffer, lateCommands), words))
		}

		// Read() of a buffer the CPU maps makes the uploads queued to it visible before mapping it
		{
			const TShared<render::GpuBuffer> cachedBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateVertex(sizeof(u32), kWordCount,
				GpuBufferFlag::None, GpuBufferMemory::MappedCached));
			B3D_TEST_ASSERT(cachedBuffer != nullptr)
			if(cachedBuffer != nullptr)
			{
				fnQueueStagingUpload(cachedBuffer, 0xB1000000);
				B3D_TEST_ASSERT(fnHasQueuedTransfers(*cachedBuffer))

				fnFillWords(words, 0xB1000000);
				u32 readWords[kWordCount] = {};
				render::GpuBufferUtility::Read(cachedBuffer, 0, kSize, readWords);
				B3D_TEST_ASSERT(memcmp(readWords, words, kSize) == 0)
				B3D_TEST_ASSERT(!fnHasQueuedTransfers(*cachedBuffer))
				device->WaitUntilIdle();
			}
		}

		// Reads see the uploads queued before them, whichever submission records them. The second buffer's read is queued first, and a
		// command buffer that uses the first buffer may record that buffer's read before the blocking reads below.
		{
			u32 firstWords[kWordCount];
			u32 secondWords[kWordCount];
			fnFillWords(firstWords, 0xB2000000);
			fnFillWords(secondWords, 0xB3000000);
			render::GpuBufferUtility::Write(buffer, 0, kSize, firstWords);
			render::GpuBufferUtility::Write(scratchBuffer, 0, kSize, secondWords);

			const TAsyncOp<TShared<MemoryDataStream>> secondRead = transferQueue.QueueRead(scratchBuffer, 0, kSize);
			const TAsyncOp<TShared<MemoryDataStream>> firstRead = transferQueue.QueueRead(buffer, 0, kSize);
			context->SubmitCommandBuffer(fnCreateReadback(buffer, "Uses the first buffer").Commands);

			u32 readWords[kWordCount] = {};
			render::GpuBufferUtility::Read(scratchBuffer, 0, kSize, readWords);
			B3D_TEST_ASSERT(memcmp(readWords, secondWords, kSize) == 0)

			render::GpuBufferUtility::Read(buffer, 0, kSize, readWords);
			B3D_TEST_ASSERT(memcmp(readWords, firstWords, kSize) == 0)

			device->WaitUntilIdle();
			firstRead.BlockUntilComplete();
			secondRead.BlockUntilComplete();

			const TShared<MemoryDataStream> firstData = firstRead.GetReturnValue();
			const TShared<MemoryDataStream> secondData = secondRead.GetReturnValue();
			B3D_TEST_ASSERT(firstData != nullptr && memcmp(firstData->Data(), firstWords, kSize) == 0)
			B3D_TEST_ASSERT(secondData != nullptr && memcmp(secondData->Data(), secondWords, kSize) == 0)
		}

		// A texture write queued on the transfer queue is visible to Read() and QueueRead()
		{
			static constexpr u32 kTextureSize = 4;
			const TShared<render::Texture> texture = device->CreateTexture(TextureCreateInformation::Create2D(PF_R32U, kTextureSize, kTextureSize));
			B3D_TEST_ASSERT(texture != nullptr)
			if(texture != nullptr)
			{
				const TShared<PixelData> written = PixelData::Create(kTextureSize, kTextureSize, 1, PF_R32U);
				const TShared<PixelData> read = PixelData::Create(kTextureSize, kTextureSize, 1, PF_R32U);
				for(u32 row = 0; row < kTextureSize; row++)
				{
					u32* const rowElements = reinterpret_cast<u32*>(written->GetData() + row * written->GetRowPitch());
					for(u32 column = 0; column < kTextureSize; column++)
						rowElements[column] = 0xAD000000 + row * kTextureSize + column;
				}

				render::TextureUtility::Write(texture, *written);
				B3D_TEST_ASSERT(texture->GetGpuResource()->HasQueuedTransfers())

				render::TextureUtility::Read(texture, *read);

				const auto fnMatchesWritten = [&written](const PixelData& pixelData)
				{
					bool matches = true;
					for(u32 row = 0; row < kTextureSize; row++)
					{
						const u8* const writtenRow = written->GetData() + row * written->GetRowPitch();
						const u8* const readRow = pixelData.GetData() + row * pixelData.GetRowPitch();
						matches &= memcmp(writtenRow, readRow, kTextureSize * sizeof(u32)) == 0;
					}

					return matches;
				};

				B3D_TEST_ASSERT(fnMatchesWritten(*read))

				// The read queued after a second write sees that write
				for(u32 row = 0; row < kTextureSize; row++)
				{
					u32* const rowElements = reinterpret_cast<u32*>(written->GetData() + row * written->GetRowPitch());
					for(u32 column = 0; column < kTextureSize; column++)
						rowElements[column] = 0xAE000000 + row * kTextureSize + column;
				}

				render::TextureUtility::Write(texture, *written);
				const TAsyncOp<TShared<PixelData>> textureRead = transferQueue.QueueRead(texture, 0, 0);
				device->WaitUntilIdle();
				textureRead.BlockUntilComplete();

				const TShared<PixelData> queuedRead = textureRead.GetReturnValue();
				B3D_TEST_ASSERT(queuedRead != nullptr && fnMatchesWritten(*queuedRead))
				device->WaitUntilIdle();
			}
		}
	}, "GpuBackendTestSuite::TestTransferQueue", true);
}

void GpuBackendTestSuite::TestQueueRetirement()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	if(device->GetCapabilities().BackendName == "Null")
		return;

	const TShared<GpuQueue> queue = device->GetQueue(GQT_GRAPHICS, 0);
	GetRenderThread().PostCommand([this, device, queue]
	{
		const TShared<GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
		const TShared<GpuTimelineFence> fence = device->CreateTimelineFence();
		bool completed[4] = {};

		const auto fnSubmit = [&pool, &queue, &fence, &completed](u32 index, u64 signalValue)
		{
			GpuSubmissionInformation submission;
			submission.CommandBuffer = pool->Create(GpuCommandBufferCreateInformation::Create("Queue retirement"));
			submission.CommandBuffer->OnDidComplete.Connect([&completed, index] { completed[index] = true; });
			submission.SyncMask = GpuQueueMask::kNone;

			if(signalValue != 0)
				submission.SignalFences.Add(GpuTimelineFenceAndValue(fence, signalValue));

			queue->SubmitCommandBuffer(submission);
		};

		fnSubmit(0, 0);
		fnSubmit(1, 3);
		fnSubmit(2, 8);

		// Even when the GPU has reached 8, a wait for 2 belongs to the submission that signalled 3.
		fence->Wait(8);
		queue->WaitUntilFence(fence, 2);
		B3D_TEST_ASSERT(completed[0] && completed[1])

		queue->WaitUntilFence(fence, 3);
		queue->WaitUntilFence(fence, 1);

		// Metal dispatches owner callbacks directly from the native completion listener.
		if(device->GetCapabilities().BackendName != "Metal")
			B3D_TEST_ASSERT(!completed[2])

		queue->WaitUntilFence(fence, 7);
		B3D_TEST_ASSERT(completed[2])

		// Waiting for an old value must still skip later submissions after the queue has retired every signal on the fence.
		fnSubmit(3, 10);
		fence->Wait(10);
		queue->WaitUntilFence(fence, 8);
		if(device->GetCapabilities().BackendName != "Metal")
			B3D_TEST_ASSERT(!completed[3])

		queue->WaitUntilFence(fence, 10);
		B3D_TEST_ASSERT(completed[3])
	}, "GpuBackendTestSuite::TestQueueRetirement", true);

	// No frame or idle wait should be needed to run either callback.
	SignalEvent finished;
	bool ownerCompleted = false;
	bool retired = false;
	u64 previousValue = 0;
	device->GetSubmitThread().QueueRecordAndSubmit(GQT_GRAPHICS, "Async retirement", [&ownerCompleted, &previousValue, queue](GpuCommandBuffer& commands)
	{
		previousValue = queue->GetLastCompletedFenceValue();
		commands.OnDidComplete.Connect([&ownerCompleted, &commands]
		{
			ownerCompleted = commands.GetState() == GpuCommandBufferState::Done;
		});
	}, [&ownerCompleted, &previousValue, &retired, &finished, queue]
	{
		retired = ownerCompleted && previousValue != 0 && queue->GetLastCompletedFenceValue() > previousValue;
		finished.Signal();
	});

	finished.Wait();
	B3D_TEST_ASSERT(retired)
}

void GpuBackendTestSuite::TestAsyncUploads()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	const Path path = FileSystem::GetTemporaryFolderPath() + ("b3d-upload-" + UUIDGenerator::GenerateRandom().ToString());
	const TShared<MemoryDataStream> bytes = B3DMakeShared<MemoryDataStream>(8192);

	for(u32 byteIndex = 0; byteIndex < bytes->Size(); ++byteIndex)
		bytes->Data()[byteIndex] = (u8)(byteIndex * 119 + byteIndex / 241);

	{
		const TShared<DataStream> file = FileSystem::CreateAndOpenFile(path);

		B3D_TEST_ASSERT(file != nullptr)
		if(!file)
			return;

		file->Write(bytes->Data(), bytes->Size());
	}

	GetRenderThread().PostCommand([this, device, bytes, path]
	{
		GpuAsyncUploader& uploader = device->GetAsyncUploader();
		const bool bindless = device->GetBindlessHeaps() != nullptr;

		const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, 1024));

		// Exercise deferred initialization with a caller-supplied allocation.
		GpuBufferCreateInformation stagedInformation = GpuBufferCreateInformation::CreateStructuredStorage(4, 1024, GpuBufferFlag::GpuWrite);
		if(bindless)
			stagedInformation.Flags |= GpuBufferFlag::Bindless;

		GpuMemoryManager& memoryManager = device->GetMemoryManager();
		const GpuMemoryRequirements requirements = memoryManager.GetMemoryRequirements(stagedInformation);
		const GpuAllocation allocation = GpuAllocation::CreatePending(memoryManager.GetPersistentAllocator(requirements.MemoryType));

		const TShared<render::GpuBuffer> staged = device->CreateGpuBuffer(stagedInformation, allocation, GpuObjectCreateFlag::DeferredInitialize);

		TextureCreateInformation information = TextureCreateInformation::Create2D(PF_RGBA8, 29, 17);
		information.MipMapCount = 3;
		information.ArraySliceCount = 2;
		if(bindless)
			information.Usage |= TextureUsageFlag::Bindless;

		const TShared<render::Texture> texture = device->CreateTexture(information);

		B3D_TEST_ASSERT(buffer && staged && texture)
		if(!buffer || !staged || !texture)
			return;

		B3D_TEST_ASSERT(!staged->IsInitialized())

		staged->Initialize();

		const u32 bufferIndex = staged->GetBindlessIndex();
		const u32 textureIndex = texture->GetBindlessIndex();
		B3D_TEST_ASSERT(!bindless || bufferIndex != kGpuBindlessInvalidIndex)
		B3D_TEST_ASSERT(!bindless || textureIndex != kGpuBindlessInvalidIndex)

		const u32 faceSize = PixelUtility::GetMipLevelRangeMemorySize(29, 17, 1, PF_RGBA8, 0, 4);
		GpuAsyncUploadBatch batch;
		B3D_TEST_ASSERT(batch.IsEmpty())

		batch.AddBufferUpload(buffer, 0, GpuUploadSource(path, 123, 4096));
		B3D_TEST_ASSERT(!batch.IsEmpty())

		batch.AddBufferUpload(staged, 0, GpuUploadSource(path, 123, 2048));
		batch.AddBufferUpload(staged, 2048, GpuUploadSource(TShared<const void>(bytes, bytes->Data() + 2171), 2048));
		batch.AddTextureUpload(texture, 0, 0, 4, PF_RGBA8, GpuUploadSource(path, 23, faceSize));
		batch.AddTextureUpload(texture, 1, 0, 4, PF_RGBA8, GpuUploadSource(TShared<const void>(bytes, bytes->Data() + 250), faceSize));

		// Leave mip zero undefined. Its layout cannot be used to transition the uploaded levels.
		const TShared<render::Texture> partial = device->CreateTexture(information);
		const u32 tailSize = PixelUtility::GetMipLevelRangeMemorySize(29, 17, 1, PF_RGBA8, 2, 2);

		batch.AddTextureUpload(partial, 1, 2, 2, PF_RGBA8, GpuUploadSource(path, 512, tailSize));

		TextureCreateInformation volumeInformation = TextureCreateInformation::Create2D(PF_RGBA8, 8, 8);
		volumeInformation.Type = TEX_TYPE_3D;
		volumeInformation.Depth = 4;

		const TShared<render::Texture> volume = device->CreateTexture(volumeInformation);

		batch.AddTextureUpload(volume, 0, 0, 1, PF_RG8, GpuUploadSource(path, 256, 8 * 8 * 4 * 2));

		// Reject overlaps even when the later write starts before the first. The uploader owns the last reference.
		TShared<render::GpuBuffer> overlapping = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, 1024));
		const std::weak_ptr<render::GpuBuffer> discarded = overlapping;

		GpuAsyncUploadBatch overlap;
		overlap.AddBufferUpload(overlapping, 1024, GpuUploadSource(path, 0, 2048));
		overlap.AddBufferUpload(overlapping, 0, GpuUploadSource(path, 2048, 2048));

		overlapping.reset();

		bool overlapRejected = false;
		uploader.QueueBatch(std::move(overlap), GpuUploadPriority::Normal, [&overlapRejected](Result result) { overlapRejected = !result.IsSuccessful(); });

		bool compressionRejected = false;
		TShared<render::Texture> compressed;
		if(device->GetCapabilities().HasCapability(RSC_TEXTURE_COMPRESSION_BC))
		{
			TextureCreateInformation compressedInformation = TextureCreateInformation::Create2D(PF_BC1, 16, 16);
			compressedInformation.MipMapCount = 4;

			compressed = device->CreateTexture(compressedInformation);
			const u32 size = PixelUtility::GetMipLevelRangeMemorySize(16, 16, 1, PF_BC1, 0, 5);

			batch.AddTextureUpload(compressed, 0, 0, 5, PF_BC1, GpuUploadSource(path, 1024, size));

			// Compression requires a separate operation. An upload cannot compress pixels in staging memory.
			GpuAsyncUploadBatch invalid;
			invalid.AddTextureUpload(device->CreateTexture(compressedInformation), 0, 0, 1, PF_RGBA8, GpuUploadSource(path, 0, 16 * 16 * 4));

			uploader.QueueBatch(std::move(invalid), GpuUploadPriority::Normal, [&compressionRejected](Result result) { compressionRejected = !result.IsSuccessful(); });
		}

		bool completed = false;
		uploader.QueueBatch(std::move(batch), GpuUploadPriority::Normal, [this, &completed, buffer, staged, texture, bufferIndex, textureIndex](Result result)
		{
			ASSERT_IF_NOT_RENDER_THREAD;

			B3D_TEST_ASSERT(result.IsSuccessful())
			B3D_TEST_ASSERT(!buffer->IsRelocationLocked())
			B3D_TEST_ASSERT(!staged->GetGpuResource()->IsUsed())
			B3D_TEST_ASSERT(!texture->GetGpuResource()->IsUsed())
			B3D_TEST_ASSERT(!staged->IsRelocationLocked())
			B3D_TEST_ASSERT(!texture->IsRelocationLocked())
			B3D_TEST_ASSERT(staged->GetBindlessIndex() == bufferIndex)
			B3D_TEST_ASSERT(texture->GetBindlessIndex() == textureIndex)

			completed = true;
		});

		B3D_TEST_ASSERT(buffer->IsRelocationLocked())
		B3D_TEST_ASSERT(staged->IsRelocationLocked())
		B3D_TEST_ASSERT(texture->IsRelocationLocked())

		const TShared<render::GpuBuffer> failed = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, 1024));

		GpuAsyncUploadBatch truncated;
		truncated.AddBufferUpload(failed, 0, GpuUploadSource(path, bytes->Size() - 16, 4096));

		bool shortReadRejected = false;
		uploader.QueueBatch(std::move(truncated), GpuUploadPriority::High, [&shortReadRejected](Result result) { shortReadRejected = !result.IsSuccessful(); });

		// Truncating this offset to 32 bits would turn a read past EOF into a successful read.
		const TShared<render::GpuBuffer> pastEnd = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, 1024));

		GpuAsyncUploadBatch largeOffset;
		largeOffset.AddBufferUpload(pastEnd, 0, GpuUploadSource(path, (1ull << 32) + 123, 4096));

		bool pastEndRejected = false;
		uploader.QueueBatch(std::move(largeOffset), GpuUploadPriority::Normal, [&pastEndRejected](Result result) { pastEndRejected = !result.IsSuccessful(); });

		uploader.WaitForAllBatches();

		B3D_TEST_ASSERT(completed && shortReadRejected && pastEndRejected)
		B3D_TEST_ASSERT(overlapRejected && discarded.expired())
		B3D_TEST_ASSERT(!compressed || compressionRejected)
		B3D_TEST_ASSERT(!failed->IsRelocationLocked())
		B3D_TEST_ASSERT(!pastEnd->IsRelocationLocked())
		B3D_TEST_ASSERT(!texture->GetGpuResource()->HasQueuedTransfers())

		u8 readback[4096];
		for(const auto& destination : { buffer, staged })
		{
			render::GpuBufferUtility::Read(destination, 0, sizeof(readback), readback);
			B3D_TEST_ASSERT(memcmp(readback, bytes->Data() + 123, sizeof(readback)) == 0)
		}

		// Fill a finer mip and replace just the middle of a buffer. Retry the failed destination in the same batch.
		GpuAsyncUploadBatch update;
		update.AddTextureUpload(partial, 1, 0, 1, PF_RGBA8, GpuUploadSource(path, 256, 29 * 17 * 4));
		update.AddBufferUpload(staged, 1024, GpuUploadSource(path, 256, 512));
		update.AddBufferUpload(failed, 0, GpuUploadSource(path, 123, 4096));

		bool updated = false;
		uploader.QueueBatch(std::move(update), GpuUploadPriority::Normal, [&updated](Result result) { updated = result.IsSuccessful(); });
		uploader.WaitForAllBatches();
		B3D_TEST_ASSERT(updated)

		render::GpuBufferUtility::Read(staged, 0, sizeof(readback), readback);
		B3D_TEST_ASSERT(memcmp(readback, bytes->Data() + 123, 1024) == 0)
		B3D_TEST_ASSERT(memcmp(readback + 1024, bytes->Data() + 256, 512) == 0)
		B3D_TEST_ASSERT(memcmp(readback + 1536, bytes->Data() + 123 + 1536, sizeof(readback) - 1536) == 0)

		// Null copies buffers, but discards every texture copy.
		if(StringView(GpuBackend::Instance().GetBackendName()) == "bsfNullGpuBackend")
			return;

		const TShared<PixelData> volumePixels = PixelData::Create(8, 8, 4, PF_RGBA8);
		render::TextureUtility::Read(volume, *volumePixels);

		for(u32 pixel = 0; pixel < 8 * 8 * 4; ++pixel)
			B3D_TEST_ASSERT(memcmp(volumePixels->GetData() + pixel * 4, bytes->Data() + 256 + pixel * 2, 2) == 0)

		if(compressed)
		{
			u32 offset = 1024;
			for(u32 level = 0; level < 5; ++level)
			{
				const TShared<PixelData> pixels = PixelData::Create(16 >> level, 16 >> level, 1, PF_BC1);
				render::TextureUtility::Read(compressed, *pixels, level, 0);

				B3D_TEST_ASSERT(memcmp(pixels->GetData(), bytes->Data() + offset, pixels->GetSize()) == 0)
				offset += pixels->GetSize();
			}
		}

		const TShared<PixelData> highResolution = PixelData::Create(29, 17, 1, PF_RGBA8);
		render::TextureUtility::Read(partial, *highResolution, 0, 1);
		B3D_TEST_ASSERT(memcmp(highResolution->GetData(), bytes->Data() + 256, highResolution->GetSize()) == 0)

		const TShared<PixelData> lowResolution = PixelData::Create(29 >> 2, 17 >> 2, 1, PF_RGBA8);
		render::TextureUtility::Read(partial, *lowResolution, 2, 1);

		B3D_TEST_ASSERT(memcmp(lowResolution->GetData(), bytes->Data() + 512, lowResolution->GetSize()) == 0)

		for(u32 face = 0; face < 2; ++face)
		{
			u32 offset = face == 0 ? 23 : 250;
			for(u32 level = 0; level < 4; ++level)
			{
				const TShared<PixelData> pixels = PixelData::Create(29 >> level, 17 >> level, 1, PF_RGBA8);
				render::TextureUtility::Read(texture, *pixels, level, face);

				B3D_TEST_ASSERT(memcmp(pixels->GetData(), bytes->Data() + offset, pixels->GetSize()) == 0)
				offset += pixels->GetSize();
			}
		}
	}, "GpuBackendTestSuite::TestAsyncUploads", true);

	B3D_TEST_ASSERT(FileSystem::Remove(path))
}

void GpuBackendTestSuite::TestAsyncFileUploads()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	// One texture alone needs more staging memory than the loader keeps
	static constexpr u32 kLargeWidth = 4096;
	static constexpr u32 kLargeHeight = 4160;
	static constexpr u32 kIntegerCount = kLargeWidth * kLargeHeight + 4096;
	static constexpr u32 kFloatCount = 16 * 16 * 3;
	static constexpr u32 kFloatOffset = kIntegerCount * sizeof(u32);

	const TShared<GpuDevice> device = backend.GetDevice(0);
	const Path path = FileSystem::GetTemporaryFolderPath() + ("b3d-upload-" + UUIDGenerator::GenerateRandom().ToString());

	const TShared<MemoryDataStream> bytes = B3DMakeShared<MemoryDataStream>((kIntegerCount + kFloatCount) * sizeof(u32));
	for(u32 index = 0; index < kIntegerCount; ++index)
		reinterpret_cast<u32*>(bytes->Data())[index] = index * 2654435761u;

	for(u32 index = 0; index < kFloatCount; ++index)
		reinterpret_cast<float*>(bytes->Data() + kFloatOffset)[index] = index * 0.25f - 7.0f;

	{
		const TShared<DataStream> file = FileSystem::CreateAndOpenFile(path);

		B3D_TEST_ASSERT(file != nullptr)
		if(!file)
			return;

		file->Write(bytes->Data(), bytes->Size());
	}

	LoggingScope logScope(*this);
	logScope.ExpectWarning("File doesn't exist");
	logScope.IgnoreError("unsupported Vulkan image format"); // Not every device supports PF_RGB32F
	logScope.IgnoreWarning("Metal doesn't support pixel format"); // Metal never supports PF_RGB32F

	GetRenderThread().PostCommand([this, device, bytes, path]
	{
		struct ExpectedTexture
		{
			TShared<render::Texture> Texture;
			u32 FileOffset;
		};

		GpuAsyncUploader& uploader = device->GetAsyncUploader();
		TArray<ExpectedTexture> textures;
		GpuAsyncUploadBatch batch;

		const auto fnAdd = [&device, &path, &textures, &batch](u32 width, u32 height, u32 fileOffset)
		{
			const TShared<render::Texture> texture = device->CreateTexture(TextureCreateInformation::Create2D(PF_RGBA8, width, height));

			batch.AddTextureUpload(texture, 0, 0, 1, PF_RGBA8, GpuUploadSource(path, fileOffset, width * height * 4));
			textures.Add({ texture, fileOffset });
		};

		// Small uploads, some of which start within a sector of the file
		for(u32 textureIndex = 0; textureIndex < 256; ++textureIndex)
			fnAdd(64, 64, textureIndex * 16384 + (textureIndex % 4) * 12);

		// Rows that some backends pad to nearly twice their size. Their staging memory then exceeds what the loader keeps.
		for(u32 textureIndex = 0; textureIndex < 72; ++textureIndex)
			fnAdd(33, 4000, textureIndex * 528);

		fnAdd(kLargeWidth, kLargeHeight, 4096);

		// As large as the default limit of bytes in flight, starting within a sector of the file
		fnAdd(4096, 4096, 12);

		// Several levels in one upload, whose rows no backend has to pad
		TextureCreateInformation chainInformation = TextureCreateInformation::Create2D(PF_RGBA8, 512, 512);
		chainInformation.MipMapCount = 2;
		chainInformation.ArraySliceCount = 2;
		const TShared<render::Texture> chain = device->CreateTexture(chainInformation);
		batch.AddTextureUpload(chain, 1, 0, 3, PF_RGBA8, GpuUploadSource(path, 4100, PixelUtility::GetMipLevelRangeMemorySize(512, 512, 1, PF_RGBA8, 0, 3)));

		TextureCreateInformation volumeInformation = TextureCreateInformation::Create2D(PF_RGBA8, 64, 32);
		volumeInformation.Type = TEX_TYPE_3D;
		volumeInformation.Depth = 8;
		const TShared<render::Texture> volume = device->CreateTexture(volumeInformation);
		batch.AddTextureUpload(volume, 0, 0, 1, PF_RGBA8, GpuUploadSource(path, 8200, 64 * 32 * 8 * 4));

		// Texels whose size isn't a power of two, or that are converted on devices without support for the format
		const TShared<render::Texture> floatTexture = device->CreateTexture(TextureCreateInformation::Create2D(PF_RGB32F, 16, 16));
		batch.AddTextureUpload(floatTexture, 0, 0, 1, PF_RGB32F, GpuUploadSource(path, kFloatOffset, kFloatCount * sizeof(float)));

		bool completed = false;
		uploader.QueueBatch(std::move(batch), GpuUploadPriority::Normal, [&completed](Result result) { completed = result.IsSuccessful(); });

		const auto fnCreateSmallTexture = [&device] { return device->CreateTexture(TextureCreateInformation::Create2D(PF_RGBA8, 16, 16)); };

		GpuAsyncUploadBatch missing;
		missing.AddTextureUpload(fnCreateSmallTexture(), 0, 0, 1, PF_RGBA8, GpuUploadSource(path, 0, 1024));
		missing.AddTextureUpload(fnCreateSmallTexture(), 0, 0, 1, PF_RGBA8, GpuUploadSource(Path("b3d-missing-upload"), 0, 1024));

		bool missingRejected = false;
		uploader.QueueBatch(std::move(missing), GpuUploadPriority::Normal, [&missingRejected](Result result) { missingRejected = !result.IsSuccessful(); });

		uploader.WaitForAllBatches();
		B3D_TEST_ASSERT(completed)
		B3D_TEST_ASSERT(missingRejected)

		// Background moves use the version to find out that the contents of a texture have changed
		B3D_TEST_ASSERT(textures[0].Texture->GetGpuResource()->GetWriteVersion() != 0)
		B3D_TEST_ASSERT(chain->GetGpuResource()->AsImage()->HasSubresourceBeenWritten(1, 2))

		// A writer needs exclusive access, so it can only open the file once the loader has closed it. Destroy each uploader right away.
		for(u32 iteration = 0; iteration < 16; ++iteration)
		{
			GpuAsyncUploader temporaryUploader(*device, B3DMakeUnique<GpuGenericLoader>(*device));

			GpuAsyncUploadBatch smallBatch;
			for(u32 textureIndex = 0; textureIndex < 4; ++textureIndex)
				smallBatch.AddTextureUpload(fnCreateSmallTexture(), 0, 0, 1, PF_RGBA8, GpuUploadSource(path, textureIndex * 4096, 1024));

			bool isFileClosed = false;
			temporaryUploader.QueueBatch(std::move(smallBatch), GpuUploadPriority::Normal, [&path, &isFileClosed](Result result)
			{
				isFileClosed = result.IsSuccessful() && FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Write) != nullptr;
			});

			temporaryUploader.WaitForAllBatches();
			B3D_TEST_ASSERT(isFileClosed)
		}

		// Uploads must land after writes that were queued before them, whichever loader and GPU queue they use
		for(u32 iteration = 0; iteration < 8; ++iteration)
		{
			static constexpr u32 kOverwrittenByteCount = 32 * 1024 * 1024;
			static constexpr u32 kLoadedByteCount = 1024 * 1024;

			const TShared<render::GpuBuffer> overwritten = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, kOverwrittenByteCount / 4, GpuBufferFlag::GpuWrite));
			render::GpuBufferUtility::Write(overwritten, 0, kOverwrittenByteCount, bytes->Data() + 64);

			TextureCreateInformation overwrittenInformation = TextureCreateInformation::Create2D(PF_RGBA8, 512, 512);
			const TShared<render::Texture> overwrittenTexture = device->CreateTexture(overwrittenInformation);
			const TShared<PixelData> zeroPixels = PixelData::Create(512, 512, 1, PF_RGBA8);
			memset(zeroPixels->GetData(), 0, zeroPixels->GetSize());
			render::TextureUtility::Write(overwrittenTexture, *zeroPixels);

			GpuAsyncUploadBatch orderedBatch;
			orderedBatch.AddBufferUpload(overwritten, kOverwrittenByteCount - kLoadedByteCount, GpuUploadSource(path, 0, kLoadedByteCount));
			orderedBatch.AddTextureUpload(overwrittenTexture, 0, 0, 1, PF_RGBA8, GpuUploadSource(path, 0, kLoadedByteCount));

			bool isLoaded = false;
			uploader.QueueBatch(std::move(orderedBatch), GpuUploadPriority::Normal, [&isLoaded](Result result) { isLoaded = result.IsSuccessful(); });
			uploader.WaitForAllBatches();
			B3D_TEST_ASSERT(isLoaded)

			Vector<u8> loadedBytes(kLoadedByteCount);
			render::GpuBufferUtility::Read(overwritten, kOverwrittenByteCount - kLoadedByteCount, kLoadedByteCount, loadedBytes.data());
			B3D_TEST_ASSERT(memcmp(loadedBytes.data(), bytes->Data(), kLoadedByteCount) == 0)

			if(StringView(GpuBackend::Instance().GetBackendName()) != "bsfNullGpuBackend")
			{
				render::TextureUtility::Read(overwrittenTexture, *zeroPixels);
				B3D_TEST_ASSERT(memcmp(zeroPixels->GetData(), bytes->Data(), kLoadedByteCount) == 0)
			}
		}

		// Same for the device's uploader, which can use another loader
		for(u32 iteration = 0; iteration < 16; ++iteration)
		{
			GpuAsyncUploadBatch smallBatch;
			for(u32 textureIndex = 0; textureIndex < 4; ++textureIndex)
				smallBatch.AddTextureUpload(device->CreateTexture(TextureCreateInformation::Create2D(PF_RGBA8, 64, 64)), 0, 0, 1, PF_RGBA8, GpuUploadSource(path, textureIndex * 16384, 16384));

			bool isFileClosed = false;
			uploader.QueueBatch(std::move(smallBatch), GpuUploadPriority::Normal, [&path, &isFileClosed](Result result)
			{
				isFileClosed = result.IsSuccessful() && FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Write) != nullptr;
			});

			uploader.WaitForAllBatches();
			B3D_TEST_ASSERT(isFileClosed)
		}

		// Null discards texture copies
		if(StringView(GpuBackend::Instance().GetBackendName()) == "bsfNullGpuBackend")
			return;

		u32 mismatchCount = 0;
		for(const ExpectedTexture& expected : textures)
		{
			const TextureProperties& properties = expected.Texture->GetProperties();
			const TShared<PixelData> pixels = PixelData::Create(properties.Width, properties.Height, 1, PF_RGBA8);
			render::TextureUtility::Read(expected.Texture, *pixels);

			if(memcmp(pixels->GetData(), bytes->Data() + expected.FileOffset, pixels->GetSize()) != 0)
				mismatchCount++;
		}

		B3D_TEST_ASSERT(mismatchCount == 0)

		u32 chainOffset = 4100;
		for(u32 mipLevel = 0; mipLevel < 3; ++mipLevel)
		{
			const TShared<PixelData> pixels = PixelData::Create(512 >> mipLevel, 512 >> mipLevel, 1, PF_RGBA8);
			render::TextureUtility::Read(chain, *pixels, mipLevel, 1);
			B3D_TEST_ASSERT(memcmp(pixels->GetData(), bytes->Data() + chainOffset, pixels->GetSize()) == 0)
			chainOffset += pixels->GetSize();
		}

		const TShared<PixelData> volumePixels = PixelData::Create(64, 32, 8, PF_RGBA8);
		render::TextureUtility::Read(volume, *volumePixels);
		B3D_TEST_ASSERT(memcmp(volumePixels->GetData(), bytes->Data() + 8200, volumePixels->GetSize()) == 0)

		const TShared<PixelData> floatPixels = PixelData::Create(16, 16, 1, PF_RGB32F);
		render::TextureUtility::Read(floatTexture, *floatPixels);
		B3D_TEST_ASSERT(memcmp(floatPixels->GetData(), bytes->Data() + kFloatOffset, floatPixels->GetSize()) == 0)

		// Direct writes convert the texels as well
		const TShared<PixelData> writtenFloatPixels = PixelData::Create(16, 16, 1, PF_RGB32F);
		for(u32 index = 0; index < kFloatCount; ++index)
			reinterpret_cast<float*>(writtenFloatPixels->GetData())[index] = 5.0f - index * 0.5f;

		render::TextureUtility::Write(floatTexture, *writtenFloatPixels);
		render::TextureUtility::Read(floatTexture, *floatPixels);
		B3D_TEST_ASSERT(memcmp(floatPixels->GetData(), writtenFloatPixels->GetData(), floatPixels->GetSize()) == 0)
	}, "GpuBackendTestSuite::TestAsyncFileUploads", true);

	B3D_TEST_ASSERT(FileSystem::Remove(path))
}

void GpuBackendTestSuite::TestAsyncUploadLoaders()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	enum class LoaderBehavior { Load, Fail, Refuse };

	/** Refuses, fails or loads every buffer or texture that it is offered. */
	class ScriptedLoader final : public IGpuLoader
	{
	public:
		ScriptedLoader(GpuDevice& device, LoaderBehavior bufferBehavior, LoaderBehavior textureBehavior)
			: mLoader(device), mBufferBehavior(bufferBehavior), mTextureBehavior(textureBehavior)
		{ }

		bool TryLoadBuffer(const GpuUploadSource& source, IGpuBufferResource& destination, u32 destinationOffset, void* mappedMemory, Function<void(Result)> fnDoOnComplete) override
		{
			OfferedCount++;
			if(mBufferBehavior == LoaderBehavior::Load)
				return mLoader.TryLoadBuffer(source, destination, destinationOffset, mappedMemory, std::move(fnDoOnComplete));

			return FailOrRefuse(mBufferBehavior, fnDoOnComplete);
		}

		bool TryLoadTexture(const GpuUploadSource& source, PixelFormat sourceFormat, IGpuImageResource& destination, const GpuTextureSubresourceRange& subresourceRange, TArrayView<const GpuImageCopyInformation> copies, Function<void(Result)> fnDoOnComplete) override
		{
			OfferedCount++;
			if(mTextureBehavior == LoaderBehavior::Load)
				return mLoader.TryLoadTexture(source, sourceFormat, destination, subresourceRange, copies, std::move(fnDoOnComplete));

			return FailOrRefuse(mTextureBehavior, fnDoOnComplete);
		}

		std::atomic<u32> OfferedCount { 0 };

	private:
		static bool FailOrRefuse(LoaderBehavior behavior, const Function<void(Result)>& fnDoOnComplete)
		{
			if(behavior == LoaderBehavior::Refuse)
				return false;

			fnDoOnComplete(Result::Fail("Scripted failure."));
			return true;
		}

		GpuGenericLoader mLoader;
		LoaderBehavior mBufferBehavior;
		LoaderBehavior mTextureBehavior;
	};

	struct LoaderCase
	{
		LoaderBehavior NativeBufferBehavior;
		LoaderBehavior NativeTextureBehavior;
		LoaderBehavior GenericBehavior;
		u32 GenericOfferedCount; /**< Uploads that the generic loader must be offered. A batch has two of buffers and two of textures. */
		bool IsSuccessful;
	};

	const LoaderCase loaderCases[] =
	{
		{ LoaderBehavior::Load, LoaderBehavior::Load, LoaderBehavior::Load, 0, true },
		{ LoaderBehavior::Refuse, LoaderBehavior::Load, LoaderBehavior::Load, 2, true },
		{ LoaderBehavior::Load, LoaderBehavior::Refuse, LoaderBehavior::Load, 2, true },
		{ LoaderBehavior::Refuse, LoaderBehavior::Refuse, LoaderBehavior::Load, 4, true },
		{ LoaderBehavior::Fail, LoaderBehavior::Fail, LoaderBehavior::Load, 0, false },
		{ LoaderBehavior::Refuse, LoaderBehavior::Refuse, LoaderBehavior::Refuse, 4, false },
	};

	const TShared<GpuDevice> device = backend.GetDevice(0);
	const TShared<MemoryDataStream> bytes = B3DMakeShared<MemoryDataStream>(4096);
	for(u32 byteIndex = 0; byteIndex < bytes->Size(); ++byteIndex)
		bytes->Data()[byteIndex] = (u8)(byteIndex * 73 + byteIndex / 251);

	GetRenderThread().PostCommand([this, device, bytes, &loaderCases]
	{
		const bool isNullBackend = StringView(GpuBackend::Instance().GetBackendName()) == "bsfNullGpuBackend";
		const auto fnGetSource = [&bytes](u32 offset, u32 byteCount) { return GpuUploadSource(TShared<const void>(bytes, bytes->Data() + offset), byteCount); };

		for(const LoaderCase& loaderCase : loaderCases)
		{
			TUnique<ScriptedLoader> genericLoader = B3DMakeUnique<ScriptedLoader>(*device, loaderCase.GenericBehavior, loaderCase.GenericBehavior);
			TUnique<ScriptedLoader> nativeLoader = B3DMakeUnique<ScriptedLoader>(*device, loaderCase.NativeBufferBehavior, loaderCase.NativeTextureBehavior);
			const ScriptedLoader& generic = *genericLoader;
			const ScriptedLoader& native = *nativeLoader;
			GpuAsyncUploader uploader(*device, std::move(genericLoader), std::move(nativeLoader));

			const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, 256));

			TextureCreateInformation information = TextureCreateInformation::Create2D(PF_RGBA8, 16, 16);
			information.MipMapCount = 1;
			const TShared<render::Texture> texture = device->CreateTexture(information);

			GpuAsyncUploadBatch batch;
			batch.AddBufferUpload(buffer, 0, fnGetSource(0, 512));
			batch.AddTextureUpload(texture, 0, 0, 1, PF_RGBA8, fnGetSource(1024, 1024));
			batch.AddBufferUpload(buffer, 512, fnGetSource(512, 512));
			batch.AddTextureUpload(texture, 0, 1, 1, PF_RGBA8, fnGetSource(2048, 256));

			u32 completedCount = 0;
			bool isSuccessful = false;
			const auto fnDoOnComplete = [&completedCount, &isSuccessful](Result result)
			{
				completedCount++;
				isSuccessful = result.IsSuccessful();
			};

			// Uploads start one at a time, so a failed one keeps the rest of its batch from starting. Each must also return the bytes it has in
			// flight, or the next batch would never start.
			const u32 previousLimit = gGpuAsyncUploadInFlightMb;
			gGpuAsyncUploadInFlightMb.Set(loaderCase.IsSuccessful ? previousLimit : 0);

			uploader.QueueBatch(std::move(batch), GpuUploadPriority::Normal, fnDoOnComplete);
			uploader.WaitForAllBatches();

			B3D_TEST_ASSERT(completedCount == 1 && isSuccessful == loaderCase.IsSuccessful)
			B3D_TEST_ASSERT(native.OfferedCount == (loaderCase.IsSuccessful ? 4u : 1u))
			B3D_TEST_ASSERT(generic.OfferedCount == (loaderCase.IsSuccessful ? loaderCase.GenericOfferedCount : std::min(loaderCase.GenericOfferedCount, 1u)))

			GpuAsyncUploadBatch nextBatch;
			nextBatch.AddBufferUpload(buffer, 0, fnGetSource(0, 512));
			uploader.QueueBatch(std::move(nextBatch), GpuUploadPriority::Normal, fnDoOnComplete);
			uploader.WaitForAllBatches();
			B3D_TEST_ASSERT(completedCount == 2 && isSuccessful == loaderCase.IsSuccessful)

			gGpuAsyncUploadInFlightMb.Set(previousLimit);
			if(!loaderCase.IsSuccessful)
				continue;

			u8 readback[1024];
			render::GpuBufferUtility::Read(buffer, 0, sizeof(readback), readback);
			B3D_TEST_ASSERT(memcmp(readback, bytes->Data(), sizeof(readback)) == 0)

			// Null discards texture copies
			if(isNullBackend)
				continue;

			for(u32 mipLevel = 0; mipLevel < 2; ++mipLevel)
			{
				const TShared<PixelData> pixels = PixelData::Create(16 >> mipLevel, 16 >> mipLevel, 1, PF_RGBA8);
				render::TextureUtility::Read(texture, *pixels, mipLevel, 0);
				B3D_TEST_ASSERT(memcmp(pixels->GetData(), bytes->Data() + 1024 + mipLevel * 1024, pixels->GetSize()) == 0)
			}
		}
	}, "GpuBackendTestSuite::TestAsyncUploadLoaders", true);
}

void GpuBackendTestSuite::TestAsyncUploadFormats()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	/** Loads textures stored in one format, by writing the pixels it was created with. Refuses everything else. */
	class FormatLoader final : public IGpuLoader
	{
	public:
		FormatLoader(GpuDevice& device, const StreamingDataFormat& format, const GpuUploadSource& pixels)
			: mLoader(device), mFormat(format), mPixels(pixels)
		{ }

		bool TryLoadBuffer(const GpuUploadSource&, IGpuBufferResource&, u32, void*, Function<void(Result)>) override
		{
			OfferedCount++;
			return false;
		}

		bool TryLoadTexture(const GpuUploadSource& source, PixelFormat sourceFormat, IGpuImageResource& destination, const GpuTextureSubresourceRange& subresourceRange, TArrayView<const GpuImageCopyInformation> copies, Function<void(Result)> fnDoOnComplete) override
		{
			OfferedCount++;
			if(source.Format != mFormat)
				return false;

			LoadedByteCount = source.ByteCount;
			return mLoader.TryLoadTexture(mPixels, sourceFormat, destination, subresourceRange, copies, std::move(fnDoOnComplete));
		}

		std::atomic<u32> OfferedCount { 0 };
		std::atomic<u32> LoadedByteCount { 0 };

	private:
		GpuGenericLoader mLoader;
		StreamingDataFormat mFormat;
		GpuUploadSource mPixels;
	};

	const TShared<GpuDevice> device = backend.GetDevice(0);
	const TShared<MemoryDataStream> bytes = B3DMakeShared<MemoryDataStream>(16 * 16 * 4);
	for(u32 byteIndex = 0; byteIndex < bytes->Size(); ++byteIndex)
		bytes->Data()[byteIndex] = (u8)(byteIndex * 73 + byteIndex / 251);

	GetRenderThread().PostCommand([this, device, bytes]
	{
		const StreamingDataFormat format("KnownFormat");
		const u32 byteCount = (u32)bytes->Size();

		TUnique<FormatLoader> nativeLoader = B3DMakeUnique<FormatLoader>(*device, format, GpuUploadSource(TShared<const void>(bytes, bytes->Data()), byteCount));
		const FormatLoader& native = *nativeLoader;
		GpuAsyncUploader uploader(*device, B3DMakeUnique<GpuGenericLoader>(*device), std::move(nativeLoader));

		const auto fnTryUpload = [&uploader](GpuAsyncUploadBatch batch)
		{
			bool isSuccessful = false;
			uploader.QueueBatch(std::move(batch), GpuUploadPriority::Normal, [&isSuccessful](Result result) { isSuccessful = result.IsSuccessful(); });
			uploader.WaitForAllBatches();
			return isSuccessful;
		};

		// Only the loader knows how many bytes the format needs, and it doesn't read the file here
		const auto fnTryUploadTexture = [&](const TShared<render::Texture>& texture, const StreamingDataFormat& sourceFormat)
		{
			GpuAsyncUploadBatch batch;
			batch.AddTextureUpload(texture, 0, 0, 1, PF_RGBA8, GpuUploadSource(Path("known-format.bin"), 0, 7, sourceFormat));
			return fnTryUpload(std::move(batch));
		};

		const TShared<render::Texture> texture = device->CreateTexture(TextureCreateInformation::Create2D(PF_RGBA8, 16, 16));
		B3D_TEST_ASSERT(fnTryUploadTexture(texture, format))
		B3D_TEST_ASSERT(native.OfferedCount == 1 && native.LoadedByteCount == 7)

		// Null discards texture copies
		if(StringView(GpuBackend::Instance().GetBackendName()) != "bsfNullGpuBackend")
		{
			const TShared<PixelData> pixels = PixelData::Create(16, 16, 1, PF_RGBA8);
			render::TextureUtility::Read(texture, *pixels, 0, 0);
			B3D_TEST_ASSERT(memcmp(pixels->GetData(), bytes->Data(), byteCount) == 0)
		}

		// Both loaders refuse a format they don't know
		B3D_TEST_ASSERT(!fnTryUploadTexture(texture, StreamingDataFormat("UnknownFormat")))
		B3D_TEST_ASSERT(native.OfferedCount == 2)

		// The generic loader fails tightly packed levels of the wrong size
		B3D_TEST_ASSERT(!fnTryUploadTexture(texture, StreamingDataFormat()))
		B3D_TEST_ASSERT(native.OfferedCount == 3)

		// Loaders get the format of buffers as well. This one only knows textures.
		GpuAsyncUploadBatch bufferBatch;
		bufferBatch.AddBufferUpload(device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, 256)), 0, GpuUploadSource(Path("known-format.bin"), 0, 8, format));
		B3D_TEST_ASSERT(!fnTryUpload(std::move(bufferBatch)))
		B3D_TEST_ASSERT(native.OfferedCount == 4)
	}, "GpuBackendTestSuite::TestAsyncUploadFormats", true);
}

void GpuBackendTestSuite::TestAsyncUploadPriority()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	// Hold the first upload open while two more are queued. With a zero budget, every upload must run alone.
	class ControlledLoader final : public IGpuLoader
	{
	public:
		bool TryLoadBuffer(const GpuUploadSource& source, IGpuBufferResource&, u32, void* mappedMemory, Function<void(Result)> fnDoOnComplete) override
		{
			Order.Add(source.FileOffset);
			UsedMapping = mappedMemory != nullptr;

			if(source.FileOffset == 1)
			{
				FnCompleteFirst = std::move(fnDoOnComplete);
				Started.Signal();
			}
			else
				fnDoOnComplete(Result::Success());

			return true;
		}

		bool TryLoadTexture(const GpuUploadSource&, PixelFormat, IGpuImageResource&, const GpuTextureSubresourceRange&, TArrayView<const GpuImageCopyInformation>, Function<void(Result)>) override
		{
			return false;
		}

		SignalEvent Started;
		Function<void(Result)> FnCompleteFirst;
		bool UsedMapping = false;
		TInlineArray<u64, 4> Order;
	};

	const TShared<GpuDevice> device = backend.GetDevice(0);

	GetRenderThread().PostCommand([this, device]
	{
		auto loader = B3DMakeUnique<ControlledLoader>();
		ControlledLoader& control = *loader;
		GpuAsyncUploader uploader(*device, std::move(loader));

		const u32 previousLimit = gGpuAsyncUploadInFlightMb;
		gGpuAsyncUploadInFlightMb.Set(0);

		u32 completed = 0;
		const auto fnQueue = [&device, &uploader, &completed](u32 number, GpuUploadPriority priority)
		{
			const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, 16));
			GpuAsyncUploadBatch batch;

			batch.AddBufferUpload(buffer, 0, GpuUploadSource(Path("test"), number, 64));

			uploader.QueueBatch(std::move(batch), priority, [&completed](Result result) { if(result.IsSuccessful()) ++completed; });
		};

		fnQueue(1, GpuUploadPriority::Normal);
		control.Started.Wait();

		fnQueue(2, GpuUploadPriority::Normal);
		fnQueue(3, GpuUploadPriority::High);

		control.FnCompleteFirst(Result::Success());
		uploader.WaitForAllBatches();

		B3D_TEST_ASSERT(completed == 3)
		B3D_TEST_ASSERT(control.Order.Size() == 3 && control.Order[0] == 1 && control.Order[1] == 3 && control.Order[2] == 2)

		// Simulate a relocation copy that has left the transfer queue but hasn't finished writing a mapped buffer.
		const TShared<render::GpuBuffer> destination = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, 16));
		if(destination->IsMappable())
		{
			IGpuResource& resource = *destination->GetGpuResource();
			const GpuQueueId graphics(GQT_GRAPHICS, 0);
			resource.NotifyBound();
			resource.NotifyUsed(graphics, GpuAccessFlag::Write);

			GpuAsyncUploadBatch batch;
			batch.AddBufferUpload(destination, 0, GpuUploadSource(Path("test"), 4, 64));
			uploader.QueueBatch(std::move(batch), GpuUploadPriority::Normal, [this](Result result) { B3D_TEST_ASSERT(result.IsSuccessful()) });

			uploader.WaitForAllBatches();
			B3D_TEST_ASSERT(!control.UsedMapping)
			resource.NotifyDone(graphics, GpuAccessFlag::Write);
		}

		// Destruction must report every batch, including any still waiting for the byte budget.
		u32 callbacks = 0;
		{
			GpuAsyncUploader draining(*device, B3DMakeUnique<GpuGenericLoader>(*device));

			const TShared<MemoryDataStream> bytes = B3DMakeShared<MemoryDataStream>(64);
			memset(bytes->Data(), 0, bytes->Size());

			for(u32 batchIndex = 0; batchIndex < 4; ++batchIndex)
			{
				const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, 16));
				GpuAsyncUploadBatch batch;

				batch.AddBufferUpload(buffer, 0, GpuUploadSource(TShared<const void>(bytes, bytes->Data()), 64));

				draining.QueueBatch(std::move(batch), GpuUploadPriority::Normal, [&callbacks](Result) { ++callbacks; });
			}
		}

		B3D_TEST_ASSERT(callbacks == 4)

		gGpuAsyncUploadInFlightMb.Set(previousLimit);
	}, "GpuBackendTestSuite::TestAsyncUploadPriority", true);
}

void GpuBackendTestSuite::TestCrossQueueTransfers()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	if(device->GetQueueCount(GQT_COMPUTE) == 0)
		return;

	GetRenderThread().PostCommand([this, &device]()
	{
		// Large enough that a copy on one queue still runs when a submission on another queue that doesn't wait for it starts
		static constexpr u32 kWordCount = 1024 * 1024;
		static constexpr u32 kSize = kWordCount * sizeof(u32);

		GpuTransferQueue& transferQueue = device->GetTransferQueue();
		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<render::GpuCommandBufferPool> computePool = GpuBarrierTestUtility::CreateCommandBufferPool(*device, GQT_COMPUTE);
		const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);

		const auto fnCreateBuffer = [&device]()
		{
			return device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kWordCount, GpuBufferFlag::GpuWrite,
				GpuBufferMemory::Device));
		};

		const auto fnCreateWords = [](u32 firstValue)
		{
			TArray<u32> words(kWordCount);
			for(u32 wordIndex = 0; wordIndex < kWordCount; wordIndex++)
				words[wordIndex] = firstValue + wordIndex;

			return words;
		};

		// Waits for all work, then returns true if @p buffer holds @p expectedWords
		const auto fnHoldsWords = [&device](const TShared<render::GpuBuffer>& buffer, const TArray<u32>& expectedWords)
		{
			device->WaitUntilIdle();

			TArray<u32> readWords(kWordCount);
			render::GpuBufferUtility::Read(buffer, 0, kSize, readWords.Data());
			return memcmp(readWords.Data(), expectedWords.Data(), kSize) == 0;
		};

		// Submits a copy of @p source to @p destination on the compute queue. The submission waits for no queue itself, so only the waits for
		// earlier accesses to what it copies order it after earlier work.
		const auto fnSubmitComputeCopy = [&](const TShared<render::GpuBuffer>& source, const TShared<render::GpuBuffer>& destination, const char* name)
		{
			const TShared<render::GpuCommandBuffer> commands = computePool->Create(render::GpuCommandBufferCreateInformation::Create(name));
			const GpuAccessState sourceRestingState = GpuBackendUtility::GetRestingState(*source, GQT_COMPUTE);
			const GpuAccessState destinationRestingState = GpuBackendUtility::GetRestingState(*destination, GQT_COMPUTE);

			const GpuBufferBarrier copyBarriers[] = { GpuBufferBarrier(source, sourceRestingState, transferRead),
				GpuBufferBarrier(destination, destinationRestingState, transferWrite) };
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(copyBarriers, 2)));
			commands->CopyBufferToBuffer(source, destination, 0, 0, kSize);

			const GpuBufferBarrier restBarriers[] = { GpuBufferBarrier(source, transferRead, sourceRestingState),
				GpuBufferBarrier(destination, transferWrite, destinationRestingState) };
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(restBarriers, 2)));

			context->SubmitCommandBuffer(commands, GpuQueueMask::kNone);
		};

		// Writes @p words to @p buffer and submits the copy on the graphics queue
		const auto fnSubmitUpload = [&](const TShared<render::GpuBuffer>& buffer, const TArray<u32>& words)
		{
			render::GpuBufferUtility::Write(buffer, 0, kSize, words.Data());
			transferQueue.SubmitQueuedTransfers(*buffer);
		};

		const TShared<render::GpuBuffer> source = fnCreateBuffer();
		const TShared<render::GpuBuffer> buffer = fnCreateBuffer();
		const TShared<render::GpuBuffer> copy = fnCreateBuffer();
		B3D_TEST_ASSERT(source != nullptr && buffer != nullptr && copy != nullptr)
		if(source == nullptr || buffer == nullptr || copy == nullptr)
			return;

		const TArray<u32> sourceWords = fnCreateWords(0xC0000000);
		fnSubmitUpload(source, sourceWords);
		device->WaitUntilIdle();

		// An upload runs after an earlier compute write of what it writes
		const TArray<u32> firstWords = fnCreateWords(0xC1000000);
		{
			// The submit thread holds every submission of a case until all of them are queued, so the GPU receives them back to back
			SignalEvent submitThreadRelease;
			device->GetSubmitThread().QueueWaitForEvent(submitThreadRelease);
			fnSubmitComputeCopy(source, buffer, "Compute write");
			fnSubmitUpload(buffer, firstWords);
			submitThreadRelease.Signal();

			B3D_TEST_ASSERT(fnHoldsWords(buffer, firstWords))
		}

		// An upload runs after an earlier compute read of what it writes
		{
			SignalEvent submitThreadRelease;
			device->GetSubmitThread().QueueWaitForEvent(submitThreadRelease);
			fnSubmitComputeCopy(buffer, copy, "Compute read");

			const TArray<u32> secondWords = fnCreateWords(0xC2000000);
			fnSubmitUpload(buffer, secondWords);
			submitThreadRelease.Signal();

			B3D_TEST_ASSERT(fnHoldsWords(copy, firstWords))
			B3D_TEST_ASSERT(fnHoldsWords(buffer, secondWords))
		}

		// A compute read runs after an upload an earlier graphics submission took
		{
			SignalEvent submitThreadRelease;
			device->GetSubmitThread().QueueWaitForEvent(submitThreadRelease);

			const TArray<u32> thirdWords = fnCreateWords(0xC3000000);
			fnSubmitUpload(buffer, thirdWords);
			fnSubmitComputeCopy(buffer, copy, "Compute read after upload");
			submitThreadRelease.Signal();

			B3D_TEST_ASSERT(fnHoldsWords(copy, thirdWords))
		}

		// An upload to one mip level runs while compute reads another, and an upload to the mip level compute reads runs after the read
		{
			static constexpr u32 kTextureSize = 64;

			TextureCreateInformation textureInformation = TextureCreateInformation::Create2D(PF_R32U, kTextureSize, kTextureSize);
			textureInformation.MipMapCount = 1;

			const TShared<render::Texture> texture = device->CreateTexture(textureInformation);
			B3D_TEST_ASSERT(texture != nullptr)
			if(texture == nullptr)
				return;

			// Returns pixel data of @p mipLevel with @p firstValue in its first pixel, incrementing along rows
			const auto fnCreateMipData = [](u32 mipLevel, u32 firstValue)
			{
				const u32 mipSize = kTextureSize >> mipLevel;
				const TShared<PixelData> pixelData = PixelData::Create(mipSize, mipSize, 1, PF_R32U);
				for(u32 row = 0; row < mipSize; row++)
				{
					u32* const rowElements = reinterpret_cast<u32*>(pixelData->GetData() + row * pixelData->GetRowPitch());
					for(u32 column = 0; column < mipSize; column++)
						rowElements[column] = firstValue + row * mipSize + column;
				}

				return pixelData;
			};

			// Waits for all work, then returns true if @p mipLevel of the texture holds @p expected
			const auto fnMipHolds = [&](u32 mipLevel, const PixelData& expected)
			{
				device->WaitUntilIdle();

				const TShared<PixelData> read = PixelData::Create(expected.GetWidth(), expected.GetHeight(), 1, PF_R32U);
				render::TextureUtility::Read(texture, *read, mipLevel);

				bool matches = true;
				for(u32 row = 0; row < expected.GetHeight(); row++)
					matches &= memcmp(expected.GetData() + row * expected.GetRowPitch(), read->GetData() + row * read->GetRowPitch(), expected.GetWidth() * sizeof(u32)) == 0;

				return matches;
			};

			const TShared<PixelData> firstMip0 = fnCreateMipData(0, 0xD0000000);
			render::TextureUtility::Write(texture, *firstMip0, 0);
			render::TextureUtility::Write(texture, *fnCreateMipData(1, 0xD1000000), 1);
			transferQueue.SubmitQueuedTransfers(*texture);
			device->WaitUntilIdle();

			const ImageSubresourcePitch pitch = texture->GetStagingBufferPitchForSubresource(0, 0);
			const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(pitch.RowPitch * pitch.SliceHeight * sizeof(u32)));

			SignalEvent submitThreadRelease;
			device->GetSubmitThread().QueueWaitForEvent(submitThreadRelease);

			const TShared<render::GpuCommandBuffer> commands = computePool->Create(render::GpuCommandBufferCreateInformation::Create("Compute mip read"));
			const GpuTextureSubresourceRange mip0(0, 1, 0, 1, GpuTextureAspectFlag::Color);
			const GpuAccessState textureRestingState = GpuBackendUtility::GetRestingState(*texture, GQT_COMPUTE);
			const GpuAccessState textureTransferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read, GpuImageLayout::TransferSource);

			commands->IssueBarriers(GpuTextureBarrier(texture, textureRestingState, textureTransferRead, mip0));
			commands->IssueBarriers(GpuBufferBarrier(readback, GpuAccessState(), transferWrite));
			commands->CopyTextureToBuffer(texture, readback, 0, 0);
			commands->IssueBarriers(GpuTextureBarrier(texture, textureTransferRead, textureRestingState, mip0));
			commands->IssueBarriers(GpuBarrierTestUtility::CreateReadbackBarrier(readback));
			context->SubmitCommandBuffer(commands, GpuQueueMask::kNone);

			const TShared<PixelData> secondMip0 = fnCreateMipData(0, 0xD2000000);
			const TShared<PixelData> secondMip1 = fnCreateMipData(1, 0xD3000000);
			render::TextureUtility::Write(texture, *secondMip1, 1);
			render::TextureUtility::Write(texture, *secondMip0, 0);
			transferQueue.SubmitQueuedTransfers(*texture);
			submitThreadRelease.Signal();
			device->WaitUntilIdle();

			bool readbackMatches = false;
			{
				const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
				if(mapping.IsValid())
				{
					readbackMatches = true;
					const u8* const readbackData = static_cast<const u8*>(mapping.GetMappedMemory());
					for(u32 row = 0; row < kTextureSize; row++)
					{
						readbackMatches &= memcmp(readbackData + row * pitch.RowPitch * sizeof(u32), firstMip0->GetData() + row * firstMip0->GetRowPitch(),
							kTextureSize * sizeof(u32)) == 0;
					}
				}
			}

			B3D_TEST_ASSERT(readbackMatches)
			B3D_TEST_ASSERT(fnMipHolds(0, *secondMip0))
			B3D_TEST_ASSERT(fnMipHolds(1, *secondMip1))
		}
	}, "GpuBackendTestSuite::TestCrossQueueTransfers", true);
}

void GpuBackendTestSuite::TestFramebufferAttachmentUsage()
{
	TrackedTestImage colorImage(4, 2, GpuTextureAspectFlag::Color);
	TrackedTestImage depthStencilImage(2, 1, GpuTextureAspectFlag::Depth | GpuTextureAspectFlag::Stencil);
	AttachmentTestFramebuffer framebuffer(640, 480, 2);

	const GpuTextureSubresourceRange colorRange(1, 1, 2, 2, GpuTextureAspectFlag::Color);
	const GpuTextureSubresourceRange depthStencilRange(0, 1, 1, 1, GpuTextureAspectFlag::Depth | GpuTextureAspectFlag::Stencil);
	framebuffer.AddColorAttachment(colorImage, colorRange, 3, GpuImageLayout::TransferSource);
	framebuffer.AddDepthStencilAttachment(depthStencilImage, depthStencilRange, GpuImageLayout::General);

	B3D_TEST_ASSERT(framebuffer.GetWidth() == 640)
	B3D_TEST_ASSERT(framebuffer.GetHeight() == 480)
	B3D_TEST_ASSERT(framebuffer.GetLayerCount() == 2)
	B3D_TEST_ASSERT(framebuffer.GetAttachmentCount() == 3)
	B3D_TEST_ASSERT(framebuffer.GetColorAttachmentCount() == 1)
	B3D_TEST_ASSERT(framebuffer.FindAttachment(RT_COLOR0) == nullptr)
	B3D_TEST_ASSERT(framebuffer.FindAttachment(RT_COLOR3)->GetIndex() == 3)
	B3D_TEST_ASSERT(framebuffer.FindAttachment(RT_DEPTH)->GetIndex() == 0)
	B3D_TEST_ASSERT(framebuffer.FindAttachment(RT_STENCIL)->GetIndex() == 0)
	B3D_TEST_ASSERT(framebuffer.FindAttachment(RT_DEPTH)->Range.AspectMask == GpuTextureAspectFlag::Depth)
	B3D_TEST_ASSERT(framebuffer.FindAttachment(RT_STENCIL)->Range.AspectMask == GpuTextureAspectFlag::Stencil)

	const RenderSurfaceMask readOnlyMask = RT_COLOR3 | RT_DEPTH;
	const GpuRenderPassAttachmentUsageArray attachmentUsages = framebuffer.BuildRenderPassAttachmentUsages(readOnlyMask);

	B3D_TEST_ASSERT(attachmentUsages.Size() == 3)
	B3D_TEST_ASSERT(attachmentUsages[0].Surface == RT_COLOR3)
	B3D_TEST_ASSERT(attachmentUsages[0].Access == GpuAccessFlag::Read)
	B3D_TEST_ASSERT(attachmentUsages[0].Layout == GpuImageLayout::General)
	B3D_TEST_ASSERT(attachmentUsages[0].FinalLayout == GpuImageLayout::TransferSource)
	B3D_TEST_ASSERT(attachmentUsages[1].Surface == RT_DEPTH)
	B3D_TEST_ASSERT(attachmentUsages[1].Access == GpuAccessFlag::Read)
	B3D_TEST_ASSERT(attachmentUsages[1].Layout == GpuImageLayout::DepthReadOnlyStencilAttachment)
	B3D_TEST_ASSERT(attachmentUsages[2].Surface == RT_STENCIL)
	B3D_TEST_ASSERT(attachmentUsages[2].Access == (GpuAccessFlag::Read | GpuAccessFlag::Write))
	B3D_TEST_ASSERT(attachmentUsages[2].Layout == GpuImageLayout::DepthReadOnlyStencilAttachment)
	B3D_TEST_ASSERT(attachmentUsages[2].FinalLayout == GpuImageLayout::General)
}

void GpuBackendTestSuite::TestResourceUseTracking()
{
	GpuResourceTracker tracker;

	// Repeated uses of a buffer bind it once and accumulate their access
	TrackedTestBuffer buffer;
	tracker.TrackBufferUsage(&buffer, GpuAccessFlag::Write);
	tracker.TrackBufferUsage(&buffer, GpuAccessFlag::Read);

	const GpuBufferTrackingState* const bufferState = tracker.FindBufferTrackingState(&buffer);
	B3D_TEST_ASSERT(bufferState != nullptr)
	B3D_TEST_ASSERT(bufferState->UseHandle.Flags == (GpuAccessFlag::Read | GpuAccessFlag::Write))
	B3D_TEST_ASSERT(buffer.GetBoundCount() == 1)

	// Image uses bind the image once, and every subresource they cover
	TrackedTestImage image(2, 2, GpuTextureAspectFlag::Color);
	tracker.TrackImageUsage(&image, GpuTextureSubresourceRange(1, 1, 0, 2, GpuTextureAspectFlag::Color), GpuAccessFlag::Write);
	tracker.TrackImageUsage(&image, image.GetRange(), GpuAccessFlag::Read);

	const GpuResourceUseHandle* const imageUseHandle = tracker.FindImageUseHandle(&image);
	B3D_TEST_ASSERT(imageUseHandle != nullptr)
	B3D_TEST_ASSERT(imageUseHandle->Flags == (GpuAccessFlag::Read | GpuAccessFlag::Write))
	B3D_TEST_ASSERT(image.GetBoundCount() == 1)
	B3D_TEST_ASSERT(image.GetFullRangeSubresource()->GetBoundCount() == 1)
	B3D_TEST_ASSERT(image.GetSubresource(0, 1, GpuTextureAspectFlag::Color)->GetBoundCount() == 1)
	B3D_TEST_ASSERT(image.GetSubresource(0, 0, GpuTextureAspectFlag::Color)->GetBoundCount() == 0)

	// A write without a command buffer counts for the image and the mip levels it covers, and each changes the version
	{
		TrackedTestImage mappedImage(1, 2, GpuTextureAspectFlag::Color);
		B3D_TEST_ASSERT(!mappedImage.HasBeenWritten() && !mappedImage.HasSubresourceBeenWritten(0, 1))

		mappedImage.NotifySubresourceWrittenOutsideCommandBuffers(0, 1);
		B3D_TEST_ASSERT(mappedImage.HasBeenWritten() && mappedImage.HasSubresourceBeenWritten(0, 1))
		B3D_TEST_ASSERT(!mappedImage.HasSubresourceBeenWritten(0, 0))

		const u32 writeVersion = mappedImage.GetWriteVersion();
		mappedImage.NotifyWrittenOutsideCommandBuffers();
		B3D_TEST_ASSERT(mappedImage.HasSubresourceBeenWritten(0, 0))
		B3D_TEST_ASSERT(mappedImage.GetWriteVersion() != writeVersion)
	}

	// Shaders read a read-only attachment of the render pass in the attachment's layout
	TrackedTestImage attachmentImage(1, 1, GpuTextureAspectFlag::Color);
	GpuRenderPassAttachmentUsage attachmentUsage;
	attachmentUsage.Image = &attachmentImage;
	attachmentUsage.Range = attachmentImage.GetRange();
	attachmentUsage.Surface = RT_COLOR0;
	attachmentUsage.Access = GpuAccessFlag::Read;
	attachmentUsage.Layout = GpuImageLayout::General;

	TInlineArray<GpuRenderPassAttachmentUsage, 1> attachments;
	attachments.Add(attachmentUsage);
	tracker.BeginRenderPass(attachments);

	B3D_TEST_ASSERT(GpuBackendUtility::ResolveShaderImageLayout(tracker.GetRenderPassAttachments(), &attachmentImage, attachmentImage.GetRange(), GpuImageLayout::ShaderReadOnly) == GpuImageLayout::General)
	B3D_TEST_ASSERT(tracker.TrackShaderImageUsage(&attachmentImage, attachmentImage.GetRange(), GpuAccessFlag::Read))

	// Writes to a sampled attachment are rejected while the render pass is active
	{
		LoggingScope logs(*this);
		logs.ExpectError("Framebuffer attachments sampled during a render pass must be marked read-only.");
		B3D_TEST_ASSERT(!tracker.TrackShaderImageUsage(&attachmentImage, attachmentImage.GetRange(), GpuAccessFlag::Read | GpuAccessFlag::Write))
	}

	tracker.EndRenderPass();
	B3D_TEST_ASSERT(attachmentImage.GetBoundCount() == 1)

	tracker.NotifyUnbound();
	tracker.Clear();
	B3D_TEST_ASSERT(buffer.GetBoundCount() == 0)
	B3D_TEST_ASSERT(image.GetBoundCount() == 0)
	B3D_TEST_ASSERT(image.GetFullRangeSubresource()->GetBoundCount() == 0)
	B3D_TEST_ASSERT(attachmentImage.GetBoundCount() == 0)
	B3D_TEST_ASSERT(tracker.FindBufferTrackingState(&buffer) == nullptr)
	B3D_TEST_ASSERT(tracker.FindImageUseHandle(&image) == nullptr)

	// A submission records what it accesses, and waits for the earlier accesses on other queues that it must follow
	{
		const GpuQueueId graphics(GQT_GRAPHICS, 0);
		const GpuQueueId compute(GQT_COMPUTE, 0);

		TrackedTestBuffer submittedBuffer;
		TrackedTestImage submittedImage(1, 2, GpuTextureAspectFlag::Color);
		const GpuTextureSubresourceRange mip0(0, 1, 0, 1, GpuTextureAspectFlag::Color);
		const GpuTextureSubresourceRange mip1(1, 1, 0, 1, GpuTextureAspectFlag::Color);

		// Submits a command buffer that accesses the buffer and returns its wait on @p otherQueue
		const auto fnSubmitBuffer = [this, &submittedBuffer](GpuQueueId queue, u64 fenceValue, GpuAccessFlags access, GpuQueueId otherQueue)
		{
			GpuResourceTracker submissionTracker;
			submissionTracker.TrackBufferUsage(&submittedBuffer, access);
			submissionTracker.NotifyUsed(queue);
			const GpuQueueFenceValues waits = submissionTracker.NotifySubmitted(queue, fenceValue).QueueWaits;
			B3D_TEST_ASSERT(waits[queue.Id] == 0)

			submissionTracker.NotifyDone(queue);
			return waits[otherQueue.Id];
		};

		// Same as fnSubmitBuffer, for an access to @p range of the image
		const auto fnSubmitImage = [this, &submittedImage](GpuQueueId queue, u64 fenceValue, const GpuTextureSubresourceRange& range, GpuAccessFlags access, GpuQueueId otherQueue)
		{
			GpuResourceTracker submissionTracker;
			submissionTracker.TrackImageUsage(&submittedImage, range, access);
			submissionTracker.NotifyUsed(queue);
			const GpuQueueFenceValues waits = submissionTracker.NotifySubmitted(queue, fenceValue).QueueWaits;
			B3D_TEST_ASSERT(waits[queue.Id] == 0)

			submissionTracker.NotifyDone(queue);
			return waits[otherQueue.Id];
		};

		// Retire each submission before the next one. Other queues still need the writer's fence for memory visibility.
		B3D_TEST_ASSERT(fnSubmitBuffer(compute, 3, GpuAccessFlag::Write, graphics) == 0)
		B3D_TEST_ASSERT(fnSubmitBuffer(graphics, 5, GpuAccessFlag::Read, compute) == 3)
		B3D_TEST_ASSERT(fnSubmitBuffer(compute, 4, GpuAccessFlag::Read, graphics) == 0)
		B3D_TEST_ASSERT(fnSubmitBuffer(graphics, 6, GpuAccessFlag::Write, compute) == 4)
		B3D_TEST_ASSERT(submittedBuffer.GetRequiredQueueWaits(GpuAccessFlag::Read)[graphics.Id] == 6)
		B3D_TEST_ASSERT(submittedBuffer.GetRequiredQueueWaits(GpuAccessFlag::Write)[compute.Id] == 4)

		// Accesses to different subresources don't wait for each other, a partial access waits for whole-image accesses, and a whole-image
		// access with accesses to any part
		B3D_TEST_ASSERT(fnSubmitImage(compute, 7, mip1, GpuAccessFlag::Write, graphics) == 0)
		B3D_TEST_ASSERT(fnSubmitImage(graphics, 8, mip0, GpuAccessFlag::Read, compute) == 0)
		B3D_TEST_ASSERT(fnSubmitImage(graphics, 9, submittedImage.GetRange(), GpuAccessFlag::Read, compute) == 7)
		B3D_TEST_ASSERT(fnSubmitImage(compute, 10, mip0, GpuAccessFlag::Read, graphics) == 0)
		B3D_TEST_ASSERT(fnSubmitImage(compute, 11, submittedImage.GetRange(), GpuAccessFlag::Write, graphics) == 9)
		B3D_TEST_ASSERT(fnSubmitImage(graphics, 12, mip1, GpuAccessFlag::Read, compute) == 11)

		// The subresource holds partial accesses, the full-range subresource whole-image accesses, and the image accesses to any part
		B3D_TEST_ASSERT(submittedImage.GetSubresource(0, 1, GpuTextureAspectFlag::Color)->GetRequiredQueueWaits(GpuAccessFlag::Read)[compute.Id] == 7)
		B3D_TEST_ASSERT(submittedImage.GetFullRangeSubresource()->GetRequiredQueueWaits(GpuAccessFlag::Read)[compute.Id] == 11)
		B3D_TEST_ASSERT(submittedImage.GetFullRangeSubresource()->GetRequiredQueueWaits(GpuAccessFlag::Write)[graphics.Id] == 9)
		B3D_TEST_ASSERT(submittedImage.GetRequiredQueueWaits(GpuAccessFlag::Write)[graphics.Id] == 12)
		B3D_TEST_ASSERT(submittedImage.GetRequiredQueueWaits(GpuAccessFlag::Read)[compute.Id] == 11)
	}
}

void GpuBackendTestSuite::TestBarriers()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	// Shaders are resources, which are created outside of the render thread
	const TShared<GpuDevice> device = backend.GetDevice(0);
	const TShared<GpuComputePipelineState> pipeline = CreateTestDispatchPipeline(*device);
	GetRenderThread().PostCommand([this, &device, &pipeline]()
	{
		static constexpr u32 kSize = 16;
		static constexpr u32 kPattern = 0x5A000000;
		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write, GpuImageLayout::TransferDestination);
		const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read, GpuImageLayout::TransferSource);
		const GpuAccessState hostRead(GpuStageFlag::Host, GpuAccessFlag::Read);
		static constexpr u32 bufferBytes = kSize * kSize * sizeof(u32);

		// Render targets are exclusive to one queue family on Vulkan, while sampleable-only textures are shared between them
		TextureCreateInformation exclusiveInformation;
		exclusiveInformation.Name = "Barrier exclusive texture";
		exclusiveInformation.Width = kSize;
		exclusiveInformation.Height = kSize;
		exclusiveInformation.Format = PF_RGBA8;
		exclusiveInformation.Usage = TextureUsageFlag::RenderTarget;

		TextureCreateInformation sharedInformation = exclusiveInformation;
		sharedInformation.Name = "Barrier shared texture";
		sharedInformation.Usage = TextureUsageFlag::Default;

		const ImageSubresourcePitch pitch = device->CreateTexture(exclusiveInformation)->GetStagingBufferPitchForSubresource(0, 0);
		const u32 stagingElementCount = pitch.RowPitch * pitch.SliceHeight;

		const TShared<render::GpuBuffer> upload = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingWrite(stagingElementCount * sizeof(u32)));
		{
			const render::GpuBufferMappedScope mapping = upload->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			u32* elements = static_cast<u32*>(mapping.GetMappedMemory());
			for(u32 elementIndex = 0; elementIndex < stagingElementCount; elementIndex++)
				elements[elementIndex] = kPattern | elementIndex;
		}

		// A buffer and two textures written by copies, and a readback for each
		struct CaseResources
		{
			TShared<render::GpuBuffer> Buffer;
			TShared<render::Texture> Textures[2];
			TShared<render::GpuBuffer> Readbacks[3];
		};

		auto fnCreateResources = [&device, &exclusiveInformation, &sharedInformation, stagingElementCount]()
		{
			CaseResources resources;
			resources.Buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kSize * kSize));
			resources.Textures[0] = device->CreateTexture(exclusiveInformation);
			resources.Textures[1] = device->CreateTexture(sharedInformation);
			for(TShared<render::GpuBuffer>& readback : resources.Readbacks)
				readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(stagingElementCount * sizeof(u32)));

			return resources;
		};

		// The barriers between the writes of a case and its reads
		struct CaseBarriers
		{
			CaseBarriers(const CaseResources& resources, const GpuAccessState& source, const GpuAccessState& destination)
				: Buffer(resources.Buffer, source, destination),
				Textures{ GpuTextureBarrier(resources.Textures[0], source, destination), GpuTextureBarrier(resources.Textures[1], source, destination) }
			{ }

			GpuBarriers Get() const { return GpuBarriers(TArrayView<const GpuBufferBarrier>(&Buffer, 1), TArrayView<const GpuTextureBarrier>(Textures, 2)); }

			GpuBufferBarrier Buffer;
			GpuTextureBarrier Textures[2];
		};

		// Writes the buffer and the textures with copies, discarding their contents. The new textures start at rest.
		auto fnWrite = [&upload, &transferWrite](render::GpuCommandBuffer& commands, const CaseResources& resources)
		{
			CaseBarriers barriers(resources, GpuAccessState(), transferWrite);
			for(GpuTextureBarrier& barrier : barriers.Textures)
			{
				barrier.Source = GpuBackendUtility::GetRestingState(*barrier.Object, commands.GetQueueType());
				barrier.Source.Layout = GpuImageLayout::Undefined;
			}

			commands.IssueBarriers(barriers.Get());
			commands.CopyBufferToBuffer(upload, resources.Buffer, 0, 0, bufferBytes);
			for(const TShared<render::Texture>& texture : resources.Textures)
				commands.CopyBufferToTexture(upload, texture, 0, 0, 0);
		};

		// Copies the buffer and the textures into the readbacks, and makes the copies visible to the host
		auto fnRead = [&transferWrite, &hostRead](render::GpuCommandBuffer& commands, const CaseResources& resources)
		{
			const auto fnIssueReadbackBarriers = [&commands, &resources](const GpuAccessState& source, const GpuAccessState& destination)
			{
				const GpuBufferBarrier barriers[] = { GpuBufferBarrier(resources.Readbacks[0], source, destination),
					GpuBufferBarrier(resources.Readbacks[1], source, destination), GpuBufferBarrier(resources.Readbacks[2], source, destination) };
				commands.IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(barriers, 3)));
			};

			fnIssueReadbackBarriers(GpuAccessState(), transferWrite);
			commands.CopyBufferToBuffer(resources.Buffer, resources.Readbacks[0], 0, 0, bufferBytes);
			commands.CopyTextureToBuffer(resources.Textures[0], resources.Readbacks[1], 0, 0, 0);
			commands.CopyTextureToBuffer(resources.Textures[1], resources.Readbacks[2], 0, 0, 0);
			fnIssueReadbackBarriers(transferWrite, hostRead);
		};

		// Checks that a readback holds the pattern, in the buffer layout or in the texture staging layout
		auto fnCheckReadback = [this, &pitch](const TShared<render::GpuBuffer>& readback, bool isTexture, const String& caseName)
		{
			const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			const u32* elements = static_cast<const u32*>(mapping.GetMappedMemory());
			bool matches = true;
			for(u32 row = 0; row < kSize; row++)
			{
				for(u32 column = 0; column < kSize; column++)
				{
					const u32 elementIndex = isTexture ? row * pitch.RowPitch + column : row * kSize + column;
					matches &= elements[elementIndex] == (kPattern | elementIndex);
				}
			}

			B3D_TEST_ASSERT_MSG(matches, caseName + ": the readback does not hold the written values.")
		};

		auto fnCheck = [&fnCheckReadback](const CaseResources& resources, const String& caseName)
		{
			fnCheckReadback(resources.Readbacks[0], false, caseName);
			fnCheckReadback(resources.Readbacks[1], true, caseName);
			fnCheckReadback(resources.Readbacks[2], true, caseName);
		};

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<GpuCommandBufferPool> graphicsPool = GpuBarrierTestUtility::CreateCommandBufferPool(*device, GQT_GRAPHICS);

		// Each command buffer validates its barriers on its own, which must not report errors for any of them. The validators keep the
		// last bound parameter sets alive, so they must be destroyed before the context that allocated them.
#if B3D_BUILD_TYPE_DEVELOPMENT
		Vector<TUnique<GpuBarrierValidator>> validators;
#endif
		auto fnCreateCommands = [&](const TShared<GpuCommandBufferPool>& pool, const char* name)
		{
			const TShared<GpuCommandBuffer> commands = pool->Create(GpuCommandBufferCreateInformation::Create(name));
#if B3D_BUILD_TYPE_DEVELOPMENT
			validators.push_back(B3DMakeUnique<GpuBarrierValidator>());
			commands->SetValidator(validators.back().get());
#endif
			return commands;
		};

		// Full barriers
		{
			const CaseResources resources = fnCreateResources();
			const TShared<GpuCommandBuffer> commands = fnCreateCommands(graphicsPool, "Explicit full barriers");
			fnWrite(*commands, resources);
			commands->IssueBarriers(CaseBarriers(resources, transferWrite, transferRead).Get());
			fnRead(*commands, resources);
			context->SubmitCommandBuffer(commands, GpuQueueMask::kNone);
			device->WaitUntilIdle();
			fnCheck(resources, "Full barriers");
		}

		// Split barrier within one command buffer, with unrelated work between the halves
		{
			const CaseResources resources = fnCreateResources();
			const CaseBarriers barriers(resources, transferWrite, transferRead);
			const TShared<GpuSplitBarrier> split = device->CreateSplitBarrier();
			const TShared<render::GpuBuffer> unrelated = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kSize * kSize));

			const TShared<GpuCommandBuffer> commands = fnCreateCommands(graphicsPool, "Explicit split barriers");
			fnWrite(*commands, resources);
			commands->ReleaseBarriers(barriers.Get(), split);
			commands->IssueBarriers(GpuBufferBarrier(unrelated, GpuAccessState(), transferWrite));
			commands->CopyBufferToBuffer(upload, unrelated, 0, 0, bufferBytes);
			commands->AcquireBarriers(barriers.Get(), split);
			fnRead(*commands, resources);
			context->SubmitCommandBuffer(commands, GpuQueueMask::kNone);
			device->WaitUntilIdle();
			fnCheck(resources, "Split barriers within a command buffer");
		}

		// Split barriers whose halves are on different command buffers, recorded in either order. With @p readQueue on a queue of
		// another type than @p writeQueue, the split barrier transfers the resources between the queues.
		auto fnTestSplitAcrossCommandBuffers = [&](const TShared<GpuCommandBufferPool>& writePool, GpuQueueType writeQueue, GpuQueueType readQueue, bool acquireFirst, const String& caseName)
		{
			const CaseResources resources = fnCreateResources();
			const CaseBarriers barriers(resources, transferWrite, transferRead);
			const TShared<GpuSplitBarrier> split = writeQueue == readQueue ? device->CreateSplitBarrier() : device->CreateSplitBarrier(writeQueue, readQueue);

			const TShared<GpuCommandBuffer> readCommands = fnCreateCommands(graphicsPool, "Explicit split barrier acquire");
			if(acquireFirst)
				readCommands->AcquireBarriers(barriers.Get(), split);

			const TShared<GpuCommandBuffer> writeCommands = fnCreateCommands(writePool, "Explicit split barrier release");
			fnWrite(*writeCommands, resources);
			writeCommands->ReleaseBarriers(barriers.Get(), split);

			if(!acquireFirst)
				readCommands->AcquireBarriers(barriers.Get(), split);

			fnRead(*readCommands, resources);

			context->SubmitCommandBuffer(writeCommands, GpuQueueMask::kNone);
			context->SubmitCommandBuffer(readCommands, writeQueue == readQueue ? GpuQueueMask::kNone : GpuQueueMask(GpuQueueId(writeQueue, 0)));
			device->WaitUntilIdle();
			fnCheck(resources, caseName);
		};

		// Both command buffers record at once, which some backends only allow for command buffers from different pools
		const TShared<GpuCommandBufferPool> writePool = GpuBarrierTestUtility::CreateCommandBufferPool(*device, GQT_GRAPHICS);
		fnTestSplitAcrossCommandBuffers(writePool, GQT_GRAPHICS, GQT_GRAPHICS, false, "Split barriers across command buffers");
		fnTestSplitAcrossCommandBuffers(writePool, GQT_GRAPHICS, GQT_GRAPHICS, true, "Split barriers across command buffers, acquire recorded first");

		// Every supported device has a compute queue
		B3D_TEST_ASSERT(device->GetQueueCount(GQT_COMPUTE) > 0)
		const TShared<GpuCommandBufferPool> computePool = GpuBarrierTestUtility::CreateCommandBufferPool(*device, GQT_COMPUTE);
		fnTestSplitAcrossCommandBuffers(computePool, GQT_COMPUTE, GQT_GRAPHICS, false, "Split barriers across queues");
		fnTestSplitAcrossCommandBuffers(computePool, GQT_COMPUTE, GQT_GRAPHICS, true, "Split barriers across queues, acquire recorded first");

		// Compute shader writes to a storage buffer and a storage texture, on backends that compile shaders on the host
		if(pipeline != nullptr)
		{
			TextureCreateInformation storageInformation = exclusiveInformation;
			storageInformation.Name = "Barrier storage texture";
			storageInformation.Format = PF_R32U;
			storageInformation.Usage = TextureUsageFlag::AllowUnorderedAccessOnTheGPU;

			const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kSize * kSize, GpuBufferFlag::GpuWrite));
			const TShared<render::Texture> texture = device->CreateTexture(storageInformation);
			const ImageSubresourcePitch storagePitch = texture->GetStagingBufferPitchForSubresource(0, 0);
			const TShared<render::GpuBuffer> bufferReadback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(bufferBytes));
			const TShared<render::GpuBuffer> textureReadback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(storagePitch.RowPitch * storagePitch.SliceHeight * sizeof(u32)));

			const TShared<render::GpuParameterSet> parameters = context->GetParameterSetPool().Create(pipeline->GetParameterLayout()->GetSet(0), 0);
			parameters->SetStorageBuffer("OutputBuffer", buffer);
			parameters->SetStorageTexture("OutputTexture", texture, TextureSurface());

			const TShared<GpuCommandBuffer> commands = fnCreateCommands(graphicsPool, "Barriers around a dispatch");
			const auto fnIssueBarriers = [&](const GpuAccessState& source, const GpuAccessState& textureSource, const GpuAccessState& destination, const GpuAccessState& readbackSource, const GpuAccessState& readbackDestination)
			{
				const GpuBufferBarrier bufferBarriers[] = { GpuBufferBarrier(buffer, source, destination),
					GpuBufferBarrier(bufferReadback, readbackSource, readbackDestination), GpuBufferBarrier(textureReadback, readbackSource, readbackDestination) };
				const GpuTextureBarrier textureBarrier(texture, textureSource, destination);
				commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(bufferBarriers, 3), TArrayView<const GpuTextureBarrier>(&textureBarrier, 1)));
			};

			// The new texture starts at rest, and the dispatch overwrites it
			const GpuAccessState discardedRest = GpuBarrierTestUtility::GetDiscardedRestingState(*texture);

			const GpuAccessState computeReadWrite(GpuStageFlag::ComputeShaderNonUniform, GpuAccessFlag::Read | GpuAccessFlag::Write, GpuImageLayout::General);
			fnIssueBarriers(GpuAccessState(), discardedRest, computeReadWrite, GpuAccessState(), transferWrite);
			commands->SetGpuComputePipelineState(pipeline);
			commands->SetGpuParameterSet(parameters);
			commands->DispatchCompute(1, 1, 1);
			fnIssueBarriers(computeReadWrite, computeReadWrite, transferRead, transferWrite, transferWrite);
			commands->CopyBufferToBuffer(buffer, bufferReadback, 0, 0, bufferBytes);
			commands->CopyTextureToBuffer(texture, textureReadback, 0, 0, 0);
			fnIssueBarriers(transferRead, transferRead, transferRead, transferWrite, hostRead);
			context->SubmitCommandBuffer(commands, GpuQueueMask::kNone);
			device->WaitUntilIdle();

			fnCheckReadback(bufferReadback, false, "Dispatch");

			const render::GpuBufferMappedScope mapping = textureReadback->Map(GpuMapOption::Read);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(mapping.IsValid())
			{
				const u32* elements = static_cast<const u32*>(mapping.GetMappedMemory());
				bool matches = true;
				for(u32 row = 0; row < kSize; row++)
				{
					for(u32 column = 0; column < kSize; column++)
						matches &= elements[row * storagePitch.RowPitch + column] == (kPattern | (row * kSize + column));
				}

				B3D_TEST_ASSERT_MSG(matches, "Dispatch: the storage texture readback does not hold the written values.")
			}
		}
		else
			B3D_TEST_ASSERT(String(GpuBackend::Instance().GetBackendName()) != "bsfVulkanGpuBackend")
	}, "GpuBackendTestSuite::TestBarriers", true);
}

void GpuBackendTestSuite::TestSplitBarrierExecution()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	// Shaders are resources, which are created outside of the render thread
	const TShared<GpuDevice> device = backend.GetDevice(0);
	const TShared<GpuComputePipelineState> pipeline = CreateTestSlowWritePipeline(*device);
	if(pipeline == nullptr)
		return;

	GetRenderThread().PostCommand([this, &device, &pipeline]()
	{
		static constexpr u32 kThreadCount = 64 * 1024;
		static constexpr u32 kPattern = 0x5A000000;
		static constexpr u32 kBufferBytes = kThreadCount * 2 * sizeof(u32);
		const GpuAccessState computeReadWrite(GpuStageFlag::ComputeShaderNonUniform, GpuAccessFlag::Read | GpuAccessFlag::Write);
		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);
		const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
		const GpuAccessState hostRead(GpuStageFlag::Host, GpuAccessFlag::Read);

		const TShared<GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
		const TShared<GpuCommandBufferPool> otherPool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);

		const TShared<render::GpuBuffer> unrelatedSource = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), 256));
		const TShared<render::GpuBuffer> unrelatedDestination = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), 256));

		// The dispatch writes the buffer, the split barrier orders the write before the copy into the readback, and unrelated work
		// is recorded between the halves. With @p separateCommandBuffers the acquire and the copy are on a second command buffer.
		auto fnTest = [&](bool separateCommandBuffers, const String& caseName)
		{
			const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kThreadCount * 2, GpuBufferFlag::GpuWrite));
			const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(kBufferBytes));
			const TShared<GpuSplitBarrier> split = device->CreateSplitBarrier();

			const TShared<render::GpuParameterSet> parameters = context->GetParameterSetPool().Create(pipeline->GetParameterLayout()->GetSet(0), 0);
			parameters->SetStorageBuffer("OutputBuffer", buffer);

			const TShared<GpuCommandBuffer> writeCommands = pool->Create(GpuCommandBufferCreateInformation::Create("Split barrier slow write"));
			const TShared<GpuCommandBuffer> readCommands = separateCommandBuffers ? otherPool->Create(GpuCommandBufferCreateInformation::Create("Split barrier read")) : writeCommands;

			const GpuBufferBarrier writeBarriers[] = { GpuBufferBarrier(buffer, GpuAccessState(), computeReadWrite), GpuBufferBarrier(readback, GpuAccessState(), transferWrite),
				GpuBufferBarrier(unrelatedSource, GpuAccessState(), transferRead), GpuBufferBarrier(unrelatedDestination, GpuAccessState(), transferWrite) };
			writeCommands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(writeBarriers, 4)));
			writeCommands->SetGpuComputePipelineState(pipeline);
			writeCommands->SetGpuParameterSet(parameters);
			writeCommands->DispatchCompute(kThreadCount / 64, 1, 1);

			const GpuBufferBarrier splitBarrier(buffer, computeReadWrite, transferRead);
			const GpuBarriers splitBarriers(TArrayView<const GpuBufferBarrier>(&splitBarrier, 1));
			writeCommands->ReleaseBarriers(splitBarriers, split);
			writeCommands->CopyBufferToBuffer(unrelatedSource, unrelatedDestination, 0, 0, 256 * sizeof(u32));

			readCommands->AcquireBarriers(splitBarriers, split);
			readCommands->CopyBufferToBuffer(buffer, readback, 0, 0, kBufferBytes);

			const GpuBufferBarrier readbackBarrier(readback, transferWrite, hostRead);
			readCommands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(&readbackBarrier, 1)));

			context->SubmitCommandBuffer(writeCommands, GpuQueueMask::kNone);
			if(separateCommandBuffers)
				context->SubmitCommandBuffer(readCommands, GpuQueueMask::kNone);

			device->WaitUntilIdle();

			const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			const u32* elements = static_cast<const u32*>(mapping.GetMappedMemory());
			bool matches = true;
			for(u32 threadIndex = 0; threadIndex < kThreadCount; threadIndex++)
				matches &= elements[threadIndex * 2] == (kPattern | threadIndex);

			B3D_TEST_ASSERT_MSG(matches, caseName + ": the readback does not hold the values the dispatch wrote.")
		};

		fnTest(false, "Split barrier within a command buffer");
		fnTest(true, "Split barrier across command buffers");
	}, "GpuBackendTestSuite::TestSplitBarrierExecution", true);
}

void GpuBackendTestSuite::TestLongRecording()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	// Shaders are resources, which are created outside of the render thread
	const TShared<GpuDevice> device = backend.GetDevice(0);
	const TShared<GpuComputePipelineState> pipeline = CreateTestIndexedWritePipeline(*device);
	if(pipeline == nullptr)
		return;

	GetRenderThread().PostCommand([this, &device, &pipeline]()
	{
		static constexpr u32 kDispatchCount = 32 * 1024;
		static constexpr u32 kDispatchesPerParameterSet = 512;
		static constexpr u32 kTextureSize = 64;
		static constexpr u32 kPattern = 0x5A000000;
		static constexpr u32 kBiases[] = { 0x10000000, 0x20000000 };
		const GpuAccessState computeWrite(GpuStageFlag::ComputeShaderNonUniform, GpuAccessFlag::Write);
		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write, GpuImageLayout::TransferDestination);
		const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read, GpuImageLayout::TransferSource);
		const GpuAccessState hostRead(GpuStageFlag::Host, GpuAccessFlag::Read);

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);

		// One bias per parameter set
		const TShared<render::GpuBuffer> biases = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateUniform(sizeof(u32), GpuBufferMemory::Mapped, 2));
		const u32 biasStride = biases->GetSuballocationSize();
		{
			const render::GpuBufferMappedScope mapping = biases->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			for(u32 biasIndex = 0; biasIndex < 2; biasIndex++)
				*reinterpret_cast<u32*>(static_cast<u8*>(mapping.GetMappedMemory()) + biasIndex * biasStride) = kBiases[biasIndex];
		}

		// Sampleable-only textures are shared between the queue families on Vulkan
		TextureCreateInformation textureInformation;
		textureInformation.Name = "Long recording texture";
		textureInformation.Width = kTextureSize;
		textureInformation.Height = kTextureSize;
		textureInformation.Format = PF_R32U;

		const ImageSubresourcePitch pitch = device->CreateTexture(textureInformation)->GetStagingBufferPitchForSubresource(0, 0);
		const u32 stagingElementCount = pitch.RowPitch * pitch.SliceHeight;
		const TShared<render::GpuBuffer> upload = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingWrite(stagingElementCount * sizeof(u32)));
		{
			const render::GpuBufferMappedScope mapping = upload->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			u32* elements = static_cast<u32*>(mapping.GetMappedMemory());
			for(u32 elementIndex = 0; elementIndex < stagingElementCount; elementIndex++)
				elements[elementIndex] = kPattern | elementIndex;
		}

		auto fnTest = [&](GpuQueueType queueType, const String& caseName)
		{
			const TShared<render::GpuBuffer> output = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kDispatchCount, GpuBufferFlag::GpuWrite));
			const TShared<render::GpuBuffer> outputReadback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(kDispatchCount * sizeof(u32)));
			const TShared<render::Texture> source = device->CreateTexture(textureInformation);
			const TShared<render::Texture> destination = device->CreateTexture(textureInformation);
			const TShared<render::GpuBuffer> textureReadback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(stagingElementCount * sizeof(u32)));

			TShared<render::GpuParameterSet> parameterSets[2];
			for(u32 setIndex = 0; setIndex < 2; setIndex++)
			{
				parameterSets[setIndex] = context->GetParameterSetPool().Create(pipeline->GetParameterLayout()->GetSet(0), 0);
				parameterSets[setIndex]->SetUniformBuffer("Parameters", biases, 0, setIndex * biasStride);
				parameterSets[setIndex]->SetStorageBuffer("OutputBuffer", output);
			}

			const TShared<GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device, queueType);
			const TShared<GpuCommandBuffer> commands = pool->Create(GpuCommandBufferCreateInformation::Create("Long recording"));

			// The new textures start at rest, and their contents are overwritten
			const GpuBufferBarrier writeBufferBarrier(output, GpuAccessState(), computeWrite);
			const GpuTextureBarrier writeTextureBarriers[] = { GpuTextureBarrier(source, GpuBarrierTestUtility::GetDiscardedRestingState(*source, queueType), transferWrite),
				GpuTextureBarrier(destination, GpuBarrierTestUtility::GetDiscardedRestingState(*destination, queueType), transferWrite) };
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(&writeBufferBarrier, 1), TArrayView<const GpuTextureBarrier>(writeTextureBarriers, 2)));
			commands->CopyBufferToTexture(upload, source, 0, 0, 0);
			commands->IssueBarriers(GpuTextureBarrier(source, transferWrite, transferRead));

			// The dispatches write different elements, and the copies different texels, so neither need barriers between them
			commands->SetGpuComputePipelineState(pipeline);
			for(u32 dispatchIndex = 0; dispatchIndex < kDispatchCount; dispatchIndex++)
			{
				if(dispatchIndex % kDispatchesPerParameterSet == 0)
					commands->SetGpuParameterSet(parameterSets[(dispatchIndex / kDispatchesPerParameterSet) % 2]);

				commands->SetPushConstants(0, sizeof(dispatchIndex), &dispatchIndex);
				commands->DispatchCompute(1);
			}

			// Mirrors the source horizontally, one texel per copy
			for(u32 row = 0; row < kTextureSize; row++)
			{
				for(u32 column = 0; column < kTextureSize; column++)
				{
					TextureCopyInformation copyInformation;
					copyInformation.SourceVolume = PixelVolume(column, row, 0, column + 1, row + 1, 1);
					copyInformation.DestinationPosition = Vector3I(kTextureSize - 1 - column, row, 0);
					commands->CopyTexture(source, destination, copyInformation);
				}
			}

			const GpuBufferBarrier readBufferBarriers[] = { GpuBufferBarrier(output, computeWrite, transferRead), GpuBufferBarrier(outputReadback, GpuAccessState(), transferWrite),
				GpuBufferBarrier(textureReadback, GpuAccessState(), transferWrite) };
			const GpuTextureBarrier readTextureBarrier(destination, transferWrite, transferRead);
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(readBufferBarriers, 3), TArrayView<const GpuTextureBarrier>(&readTextureBarrier, 1)));
			commands->CopyBufferToBuffer(output, outputReadback, 0, 0, kDispatchCount * sizeof(u32));
			commands->CopyTextureToBuffer(destination, textureReadback, 0, 0);

			const GpuBufferBarrier readbackBarriers[] = { GpuBufferBarrier(outputReadback, transferWrite, hostRead), GpuBufferBarrier(textureReadback, transferWrite, hostRead) };
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(readbackBarriers, 2)));

			context->SubmitCommandBuffer(commands, GpuQueueMask::kNone);
			device->WaitUntilIdle();

			{
				const render::GpuBufferMappedScope mapping = outputReadback->Map(GpuMapOption::Read);
				B3D_TEST_ASSERT(mapping.IsValid())
				if(!mapping.IsValid())
					return;

				const u32* elements = static_cast<const u32*>(mapping.GetMappedMemory());
				bool matches = true;
				for(u32 dispatchIndex = 0; dispatchIndex < kDispatchCount; dispatchIndex++)
					matches &= elements[dispatchIndex] == kBiases[(dispatchIndex / kDispatchesPerParameterSet) % 2] + dispatchIndex;

				B3D_TEST_ASSERT_MSG(matches, caseName + ": the dispatches did not write the expected values.")
			}

			const render::GpuBufferMappedScope mapping = textureReadback->Map(GpuMapOption::Read);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			const u32* elements = static_cast<const u32*>(mapping.GetMappedMemory());
			bool matches = true;
			for(u32 row = 0; row < kTextureSize; row++)
			{
				for(u32 column = 0; column < kTextureSize; column++)
					matches &= elements[row * pitch.RowPitch + column] == (kPattern | (row * pitch.RowPitch + kTextureSize - 1 - column));
			}

			B3D_TEST_ASSERT_MSG(matches, caseName + ": the texture copies did not write the expected texels.")
		};

		fnTest(GQT_GRAPHICS, "Graphics queue");
		fnTest(GQT_COMPUTE, "Compute queue");
	}, "GpuBackendTestSuite::TestLongRecording", true);
}

void GpuBackendTestSuite::TestCommandBufferReuseAfterReset()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	// Shaders are resources, which are created outside of the render thread
	const TShared<GpuDevice> device = backend.GetDevice(0);
	const TShared<GpuComputePipelineState> pipeline = CreateTestIndexedWritePipeline(*device);
	if(pipeline == nullptr)
		return;

	GetRenderThread().PostCommand([this, &device, &pipeline]()
	{
		static constexpr u32 kBias = 0x5A000000;
		static constexpr u32 kOutputIndex = 3;
		static constexpr u32 kOutputCount = 4;
		const GpuAccessState computeWrite(GpuStageFlag::ComputeShaderNonUniform, GpuAccessFlag::Write);
		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);
		const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
		const GpuAccessState hostRead(GpuStageFlag::Host, GpuAccessFlag::Read);

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);

		const TShared<render::GpuBuffer> bias = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateUniform(sizeof(u32), GpuBufferMemory::Mapped));
		{
			const render::GpuBufferMappedScope mapping = bias->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			*static_cast<u32*>(mapping.GetMappedMemory()) = kBias;
		}

		const TShared<render::GpuBuffer> output = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kOutputCount, GpuBufferFlag::GpuWrite));
		const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(kOutputCount * sizeof(u32)));

		const TShared<render::GpuParameterSet> parameters = context->GetParameterSetPool().Create(pipeline->GetParameterLayout()->GetSet(0), 0);
		parameters->SetUniformBuffer("Parameters", bias, 0, 0);
		parameters->SetStorageBuffer("OutputBuffer", output);

		// Writes kBias + kOutputIndex into element kOutputIndex of the output
		const auto fnRecordDispatch = [&](GpuCommandBuffer& commands)
		{
			commands.IssueBarriers(GpuBufferBarrier(output, GpuAccessState(), computeWrite));
			commands.SetGpuComputePipelineState(pipeline);
			commands.SetGpuParameterSet(parameters);
			commands.SetPushConstants(0, sizeof(kOutputIndex), &kOutputIndex);
			commands.DispatchCompute(1);
		};

		// The first recording binds the pipeline, and is reset without being submitted
		const TShared<GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
		const TShared<GpuCommandBuffer> discardedCommands = pool->Create(GpuCommandBufferCreateInformation::Create("Discarded recording"));
		fnRecordDispatch(*discardedCommands);
		discardedCommands->End();
		pool->Reset();

		// Vulkan hands out the same command buffer again. Nothing is bound in its new recording.
		const TShared<GpuCommandBuffer> commands = pool->FindOrCreate(GpuCommandBufferCreateInformation::Create("Reused recording"));
		fnRecordDispatch(*commands);

		const GpuBufferBarrier readBarriers[] = { GpuBufferBarrier(output, computeWrite, transferRead), GpuBufferBarrier(readback, GpuAccessState(), transferWrite) };
		commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(readBarriers, 2)));
		commands->CopyBufferToBuffer(output, readback, 0, 0, kOutputCount * sizeof(u32));
		commands->IssueBarriers(GpuBufferBarrier(readback, transferWrite, hostRead));

		context->SubmitCommandBuffer(commands);
		device->WaitUntilIdle();

		const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
		B3D_TEST_ASSERT(mapping.IsValid())
		if(!mapping.IsValid())
			return;

		const u32 written = static_cast<const u32*>(mapping.GetMappedMemory())[kOutputIndex];
		B3D_TEST_ASSERT_MSG(written == kBias + kOutputIndex, StringUtility::Format("The reused command buffer wrote {0}.", written))
	}, "GpuBackendTestSuite::TestCommandBufferReuseAfterReset", true);
}

void GpuBackendTestSuite::TestBarrierAcrossPasses()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	// Shaders are resources, which are created outside of the render thread
	const TShared<GpuDevice> device = backend.GetDevice(0);
	const TShared<GpuComputePipelineState> pipeline = CreateTestSlowWritePipeline(*device);
	if(pipeline == nullptr)
		return;

	GetRenderThread().PostCommand([this, &device, &pipeline]()
	{
		static constexpr u32 kThreadCount = 64 * 1024;
		static constexpr u32 kPattern = 0x5A000000;
		static constexpr u32 kBufferBytes = kThreadCount * 2 * sizeof(u32);
		const GpuAccessState computeReadWrite(GpuStageFlag::ComputeShaderNonUniform, GpuAccessFlag::Read | GpuAccessFlag::Write);
		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);
		const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
		const GpuAccessState hostRead(GpuStageFlag::Host, GpuAccessFlag::Read);
		const GpuAccessState colorAttachment(GpuStageFlag::ColorAttachment, GpuAccessFlag::Read | GpuAccessFlag::Write, GpuImageLayout::ColorAttachment);

		const TShared<GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);

		TextureCreateInformation targetInformation;
		targetInformation.Name = "BarrierAcrossPassesTarget";
		targetInformation.Width = 16;
		targetInformation.Height = 16;
		targetInformation.Format = PF_RGBA8;
		targetInformation.Usage = TextureUsageFlag::RenderTarget;

		// The dispatch writes the buffer, and the barrier ordering the write before the copy is issued right after it. With
		// @p separateCommandBuffers the copy is on a second command buffer, otherwise it follows a render pass.
		auto fnTest = [&](bool separateCommandBuffers, const String& caseName)
		{
			const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kThreadCount * 2, GpuBufferFlag::GpuWrite));
			const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(kBufferBytes));

			const TShared<render::GpuParameterSet> parameters = context->GetParameterSetPool().Create(pipeline->GetParameterLayout()->GetSet(0), 0);
			parameters->SetStorageBuffer("OutputBuffer", buffer);

			const TShared<GpuCommandBuffer> writeCommands = pool->Create(GpuCommandBufferCreateInformation::Create("Barrier across passes write"));
			const TShared<GpuCommandBuffer> readCommands = separateCommandBuffers ? pool->Create(GpuCommandBufferCreateInformation::Create("Barrier across passes read")) : writeCommands;

			const GpuBufferBarrier writeBarriers[] = { GpuBufferBarrier(buffer, GpuAccessState(), computeReadWrite), GpuBufferBarrier(readback, GpuAccessState(), transferWrite) };
			writeCommands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(writeBarriers, 2)));
			writeCommands->SetGpuComputePipelineState(pipeline);
			writeCommands->SetGpuParameterSet(parameters);
			writeCommands->DispatchCompute(kThreadCount / 64, 1, 1);
			writeCommands->IssueBarriers(GpuBufferBarrier(buffer, computeReadWrite, transferRead));

			if(!separateCommandBuffers)
			{
				render::RenderTextureCreateInformation renderTextureInformation;
				renderTextureInformation.ColorSurfaces[0].Texture = device->CreateTexture(targetInformation);

				RenderPassCreateInformation pass(render::RenderTexture::Create(renderTextureInformation));
				pass.ClearMask = RT_COLOR0;

				// The new texture starts at rest, and the clear discards its contents
				const GpuAccessState discardedRest = GpuBarrierTestUtility::GetDiscardedRestingState(*renderTextureInformation.ColorSurfaces[0].Texture);

				writeCommands->IssueBarriers(GpuTextureBarrier(renderTextureInformation.ColorSurfaces[0].Texture, discardedRest, colorAttachment));
				writeCommands->BeginRenderPass(pass);
				writeCommands->EndRenderPass();
			}

			readCommands->CopyBufferToBuffer(buffer, readback, 0, 0, kBufferBytes);
			readCommands->IssueBarriers(GpuBufferBarrier(readback, transferWrite, hostRead));

			context->SubmitCommandBuffer(writeCommands, GpuQueueMask::kNone);
			if(separateCommandBuffers)
				context->SubmitCommandBuffer(readCommands, GpuQueueMask::kNone);

			device->WaitUntilIdle();

			const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			const u32* elements = static_cast<const u32*>(mapping.GetMappedMemory());
			bool matches = true;
			for(u32 threadIndex = 0; threadIndex < kThreadCount; threadIndex++)
				matches &= elements[threadIndex * 2] == (kPattern | threadIndex);

			B3D_TEST_ASSERT_MSG(matches, caseName + ": the readback does not hold the values the dispatch wrote.")
		};

		fnTest(false, "Copy after a render pass");
		fnTest(true, "Copy in a later command buffer");
	}, "GpuBackendTestSuite::TestBarrierAcrossPasses", true);
}

#if B3D_BUILD_TYPE_DEVELOPMENT
void GpuBackendTestSuite::TestBarrierValidation()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	// Each case uses its own resource, named after the case, so the errors do not cascade and each one identifies its case
	const String undeclaredStages = "The resource was accessed in stages that its last barrier does not declare.";
	// The D3D12 debug layer tracks layouts natively and fails to close a command list with a misdeclared layout
	const bool recordsMisdeclaredLayouts = String(backend.GetBackendName()) != "bsfD3D12GpuBackend";

	LoggingScope logs(*this);
	if(recordsMisdeclaredLayouts)
		logs.ExpectError("The source layout of a barrier differs from the destination layout of the previous barrier of the resource. Image: 'SourceLayout'.");

	logs.ExpectError("The source of a barrier is missing stages that accessed the resource since the previous barrier. Buffer: 'MissingStages'.");
	logs.ExpectError("The source of a barrier is missing the writes of the resource since the previous barrier. Buffer: 'MissingWrites'.");
	logs.ExpectError("The resource was accessed with reads or writes that its last barrier does not declare. Buffer: 'UndeclaredWrite'.");
	logs.ExpectError("The resource was accessed between the release and the acquire of a split barrier. Buffer: 'AccessBetweenHalves'.");
	logs.ExpectError("A barrier was recorded between the release and the acquire of a split barrier of the same resource. Buffer: 'BarrierBetweenHalves'.");
	logs.ExpectError("An alias acquire must precede every other use of the resource. Buffer: 'LateAliasAcquire'.");
	logs.ExpectError("The release and the acquire of a split barrier must be given the same barriers, in the same order.");
	logs.ExpectError("The image was accessed in a different layout than its last barrier declares. Image: 'RenderPassLayout'.");
	logs.ExpectError("The release of a split barrier was recorded on a queue type other than the one the split barrier was created for.");
	for(const char* name : { "Buffer: 'CopyBufferToBuffer'.", "Image: 'CopyBufferToTexture'.", "Image: 'CopyTextureToBuffer'.", "Image: 'CopyTexture'.", "Image: 'BlitTexture'.", "Image: 'RenderPass'." })
		logs.ExpectError(undeclaredStages + " " + name);

	// Backends that track layouts natively, such as the Vulkan validation layers, also report the misdeclared layouts
	logs.IgnoreError("VUID-VkImageMemoryBarrier-oldLayout-01197");
	logs.IgnoreError("VUID-vkCmdBeginRenderPass-initialLayout-00900");
	logs.IgnoreError("does not support the required access (D3D12_BARRIER_ACCESS_RENDER_TARGET)");

	// The D3D12 debug layer reports accesses and barriers between the halves of split barriers on resources that get barriers of their own
	logs.IgnoreError("possibly pending an incomplete split barrier");
	logs.IgnoreError("is pending a previous split barrier");
	logs.IgnoreError("is not paired with a matching begin-only barrier");

	// The host stage maps to no D3D12 synchronization, so the D3D12 debug layer reports commands after barriers that declare only host access
	logs.IgnoreError("cannot be accessed after a previous barrier specifies D3D12_BARRIER_SYNC_NONE as SyncAfter");

	// Vulkan synchronization validation reports the clear of the render pass whose attachment is declared for another stage
	logs.IgnoreError("vkCmdBeginRenderPass(): WRITE_AFTER_WRITE hazard detected");

	const TShared<GpuDevice> device = backend.GetDevice(0);
	const TShared<GpuComputePipelineState> pipeline = CreateTestDispatchPipeline(*device);
	if(pipeline != nullptr)
		logs.ExpectError(undeclaredStages + " Buffer: 'DispatchCompute'.");

	GetRenderThread().PostCommand([&device, &pipeline, recordsMisdeclaredLayouts]()
	{
		static constexpr u32 kSize = 16;
		const GpuAccessFlags readWrite = GpuAccessFlag::Read | GpuAccessFlag::Write;
		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write, GpuImageLayout::TransferDestination);
		const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read, GpuImageLayout::TransferSource);
		const GpuAccessState colorAttachment(GpuStageFlag::ColorAttachment, readWrite, GpuImageLayout::ColorAttachment);

		// The misdeclared cases also access resources outside their resting states, which would report errors of their own
		const bool validateRestingStates = gGpuValidateRestingStates;
		gGpuValidateRestingStates.Set(false);

		// Declares accesses in other stages than the ones the commands access in
		const GpuAccessState host(GpuStageFlag::Host, readWrite);

		const auto fnCreateBuffer = [&device](const char* name)
		{
			const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kSize * kSize));
			buffer->SetName(name);
			return buffer;
		};

		const auto fnCreateTexture = [&device](const char* name)
		{
			TextureCreateInformation information;
			information.Name = name;
			information.Width = kSize;
			information.Height = kSize;
			information.Format = PF_RGBA8;
			information.Usage = TextureUsageFlag::RenderTarget;
			return device->CreateTexture(information);
		};

		const auto fnCreateTarget = [](const TShared<render::Texture>& texture)
		{
			render::RenderTextureCreateInformation information;
			information.ColorSurfaces[0].Texture = texture;
			return render::RenderTexture::Create(information);
		};

		// Parameter sets come from the context, which outlives the command buffer that keeps them bound
		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);

		const TShared<GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
		GpuBarrierValidator validator;
		const TShared<GpuCommandBuffer> commandBuffer = pool->Create(GpuCommandBufferCreateInformation::Create("Barrier validation"));
		commandBuffer->SetValidator(&validator);

		const TShared<render::GpuBuffer> source = fnCreateBuffer("Source");
		const TShared<render::Texture> sourceTexture = fnCreateTexture("SourceTexture");
		const ImageSubresourcePitch pitch = sourceTexture->GetStagingBufferPitchForSubresource(0, 0);
		const u32 stagingSize = pitch.RowPitch * pitch.SliceHeight * 4;
		const TShared<render::GpuBuffer> upload = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingWrite(stagingSize));
		commandBuffer->IssueBarriers(GpuBufferBarrier(source, GpuAccessState(), transferRead));
		commandBuffer->IssueBarriers(GpuBufferBarrier(upload, GpuAccessState(), transferRead));
		commandBuffer->IssueBarriers(GpuTextureBarrier(sourceTexture, GpuAccessState(), transferRead));
		const auto fnCopy = [&commandBuffer, &source](const TShared<render::GpuBuffer>& destination) { commandBuffer->CopyBufferToBuffer(source, destination, 0, 0, sizeof(u32)); };

		// Each case reads back into its own buffer, as copies into one buffer would need barriers between them. The validator identifies
		// resources by address, so every buffer must outlive the recording.
		Vector<TShared<render::GpuBuffer>> readbacks;
		const auto fnCreateReadback = [&device, &readbacks, stagingSize]()
		{
			readbacks.push_back(device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(stagingSize)));
			return readbacks.back();
		};

		// The source layout must be the declared layout
		if(recordsMisdeclaredLayouts)
		{
			const TShared<render::Texture> sourceLayout = fnCreateTexture("SourceLayout");
			commandBuffer->IssueBarriers(GpuTextureBarrier(sourceLayout, GpuAccessState(), transferWrite));
			commandBuffer->IssueBarriers(GpuTextureBarrier(sourceLayout, transferRead, colorAttachment));
		}

		// The source must include the stages and the writes since the previous barrier
		const TShared<render::GpuBuffer> missingStages = fnCreateBuffer("MissingStages");
		fnCopy(missingStages);
		commandBuffer->IssueBarriers(GpuBufferBarrier(missingStages, GpuAccessState(GpuStageFlag::VertexShaderNonUniform, GpuAccessFlag::Write), transferRead));

		const TShared<render::GpuBuffer> missingWrites = fnCreateBuffer("MissingWrites");
		fnCopy(missingWrites);
		commandBuffer->IssueBarriers(GpuBufferBarrier(missingWrites, transferRead, transferRead));

		// Accesses must be declared by the last barrier
		const TShared<render::GpuBuffer> undeclaredWrite = fnCreateBuffer("UndeclaredWrite");
		commandBuffer->IssueBarriers(GpuBufferBarrier(undeclaredWrite, GpuAccessState(), transferRead));
		fnCopy(undeclaredWrite);

		// The resource must not be accessed, or given another barrier, between the halves of a split barrier
		const TShared<render::GpuBuffer> accessBetweenHalves = fnCreateBuffer("AccessBetweenHalves");
		const TShared<GpuSplitBarrier> accessedSplit = device->CreateSplitBarrier();
		const GpuBufferBarrier accessedBarrier(accessBetweenHalves, transferWrite, transferRead);
		commandBuffer->ReleaseBarriers(accessedBarrier, accessedSplit);
		commandBuffer->CopyBufferToBuffer(accessBetweenHalves, fnCreateReadback(), 0, 0, sizeof(u32));
		commandBuffer->AcquireBarriers(accessedBarrier, accessedSplit);

		const TShared<render::GpuBuffer> barrierBetweenHalves = fnCreateBuffer("BarrierBetweenHalves");
		const TShared<GpuSplitBarrier> interruptedSplit = device->CreateSplitBarrier();
		const GpuBufferBarrier interruptedBarrier(barrierBetweenHalves, transferWrite, transferRead);
		commandBuffer->ReleaseBarriers(interruptedBarrier, interruptedSplit);
		commandBuffer->IssueBarriers(GpuBufferBarrier(barrierBetweenHalves, transferWrite, transferRead));
		commandBuffer->AcquireBarriers(interruptedBarrier, interruptedSplit);

		// An alias acquire must be the first use of the resource
		const TShared<render::GpuBuffer> lateAliasAcquire = fnCreateBuffer("LateAliasAcquire");
		fnCopy(lateAliasAcquire);
		commandBuffer->IssueBarriers(GpuBufferBarrier(lateAliasAcquire, GpuAccessState(), transferWrite, GpuBarrierFlag::AliasAcquire));

		// Both halves of a split barrier must be given the same barriers
		const TShared<render::GpuBuffer> mismatchedHalves = fnCreateBuffer("MismatchedHalves");
		const TShared<GpuSplitBarrier> mismatchedSplit = device->CreateSplitBarrier();
		commandBuffer->ReleaseBarriers(GpuBufferBarrier(mismatchedHalves, transferWrite, transferRead), mismatchedSplit);
		commandBuffer->AcquireBarriers(GpuBufferBarrier(mismatchedHalves, transferWrite, GpuAccessState(GpuStageFlag::Host, GpuAccessFlag::Read)), mismatchedSplit);

		// Each half must be recorded on the queue type the split barrier was created for. Nothing is recorded otherwise.
		const TShared<GpuSplitBarrier> otherQueueSplit = device->CreateSplitBarrier(GQT_COMPUTE, GQT_GRAPHICS);
		commandBuffer->ReleaseBarriers(GpuBufferBarrier(fnCreateBuffer("OtherQueue"), transferWrite, transferRead), otherQueueSplit);

		// Each command validates its accesses
		const TShared<render::GpuBuffer> copyBufferToBuffer = fnCreateBuffer("CopyBufferToBuffer");
		commandBuffer->IssueBarriers(GpuBufferBarrier(copyBufferToBuffer, GpuAccessState(), host));
		commandBuffer->CopyBufferToBuffer(copyBufferToBuffer, fnCreateReadback(), 0, 0, sizeof(u32));

		const TShared<render::Texture> copyBufferToTexture = fnCreateTexture("CopyBufferToTexture");
		commandBuffer->IssueBarriers(GpuTextureBarrier(copyBufferToTexture, GpuAccessState(), host));
		commandBuffer->CopyBufferToTexture(upload, copyBufferToTexture, 0, 0, 0);

		const TShared<render::Texture> copyTextureToBuffer = fnCreateTexture("CopyTextureToBuffer");
		commandBuffer->IssueBarriers(GpuTextureBarrier(copyTextureToBuffer, GpuAccessState(), host));
		commandBuffer->CopyTextureToBuffer(copyTextureToBuffer, fnCreateReadback(), 0, 0);

		const TShared<render::Texture> copyTexture = fnCreateTexture("CopyTexture");
		commandBuffer->IssueBarriers(GpuTextureBarrier(copyTexture, GpuAccessState(), host));
		commandBuffer->CopyTexture(sourceTexture, copyTexture);

		const TShared<render::Texture> blitTexture = fnCreateTexture("BlitTexture");
		commandBuffer->IssueBarriers(GpuTextureBarrier(blitTexture, GpuAccessState(), host));
		commandBuffer->BlitTexture(sourceTexture, blitTexture);

		// Attachments must be declared for the attachment stages, in the attachment layout
		const TShared<render::Texture> renderPass = fnCreateTexture("RenderPass");
		commandBuffer->IssueBarriers(GpuTextureBarrier(renderPass, GpuAccessState(), GpuAccessState(GpuStageFlag::FragmentShaderNonUniform, readWrite, GpuImageLayout::ColorAttachment)));
		commandBuffer->BeginRenderPass(RenderPassCreateInformation(fnCreateTarget(renderPass)));
		commandBuffer->EndRenderPass();

		const TShared<render::Texture> renderPassLayout = fnCreateTexture("RenderPassLayout");
		commandBuffer->IssueBarriers(GpuTextureBarrier(renderPassLayout, GpuAccessState(), GpuAccessState(GpuStageFlag::ColorAttachment, readWrite, GpuImageLayout::TransferDestination)));
		commandBuffer->BeginRenderPass(RenderPassCreateInformation(fnCreateTarget(renderPassLayout)));
		commandBuffer->EndRenderPass();

		// Dispatches validate the resources of their bound parameter sets
		if(pipeline != nullptr)
		{
			const GpuAccessState computeReadWrite(GpuStageFlag::ComputeShaderNonUniform, readWrite, GpuImageLayout::General);

			const TShared<render::GpuBuffer> dispatchCompute = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kSize * kSize, GpuBufferFlag::GpuWrite));
			dispatchCompute->SetName("DispatchCompute");
			commandBuffer->IssueBarriers(GpuBufferBarrier(dispatchCompute, GpuAccessState(), host));

			TextureCreateInformation storageInformation;
			storageInformation.Name = "DispatchComputeTexture";
			storageInformation.Width = kSize;
			storageInformation.Height = kSize;
			storageInformation.Format = PF_R32U;
			storageInformation.Usage = TextureUsageFlag::AllowUnorderedAccessOnTheGPU;
			const TShared<render::Texture> storageTexture = device->CreateTexture(storageInformation);
			commandBuffer->IssueBarriers(GpuTextureBarrier(storageTexture, GpuAccessState(), computeReadWrite));

			const TShared<render::GpuParameterSet> parameters = context->GetParameterSetPool().Create(pipeline->GetParameterLayout()->GetSet(0), 0);
			parameters->SetStorageBuffer("OutputBuffer", dispatchCompute);
			parameters->SetStorageTexture("OutputTexture", storageTexture, TextureSurface());

			commandBuffer->SetGpuComputePipelineState(pipeline);
			commandBuffer->SetGpuParameterSet(parameters);
			commandBuffer->DispatchCompute(1, 1, 1);
		}

		// Correctly declared accesses report nothing
		const TShared<render::Texture> declared = fnCreateTexture("Declared");
		commandBuffer->IssueBarriers(GpuTextureBarrier(declared, GpuAccessState(), transferWrite));
		commandBuffer->CopyTexture(sourceTexture, declared);
		commandBuffer->IssueBarriers(GpuTextureBarrier(declared, transferWrite, colorAttachment));
		commandBuffer->BeginRenderPass(RenderPassCreateInformation(fnCreateTarget(declared)));
		commandBuffer->EndRenderPass();
		commandBuffer->IssueBarriers(GpuTextureBarrier(declared, colorAttachment, transferRead));
		commandBuffer->CopyTextureToBuffer(declared, fnCreateReadback(), 0, 0);

		// The command buffer is never submitted
		commandBuffer->End();
		pool->Reset();
		gGpuValidateRestingStates.Set(validateRestingStates);

		// Backends may only report their validation messages when the device next goes idle, which must happen within the logging scope
		device->WaitUntilIdle();
	}, "GpuBackendTestSuite::TestBarrierValidation", true);
}
#endif

#if B3D_BUILD_TYPE_DEVELOPMENT
void GpuBackendTestSuite::TestDrawAccessValidation()
{
	GpuDrawAccessValidator validator;
	int firstResource = 0;
	int secondResource = 0;
	const GpuAccessFlags accesses[] = { GpuAccessFlag::Read, GpuAccessFlag::Write, GpuAccessFlag::Read | GpuAccessFlag::Write };
	for(GpuAccessFlags firstAccess : accesses)
	{
		for(GpuAccessFlags secondAccess : accesses)
		{
			validator.BeginRenderPass();
			validator.ClearBindings();
			validator.AddResource(&firstResource, firstAccess);
			B3D_TEST_ASSERT(validator.ValidateDraw());
			validator.ClearBindings();
			validator.AddResource(&firstResource, secondAccess);
			B3D_TEST_ASSERT(validator.ValidateDraw() == !(firstAccess | secondAccess).IsSet(GpuAccessFlag::Write));
		}
	}

	validator.BeginRenderPass();
	validator.ClearBindings();
	validator.AddResource(&firstResource, GpuAccessFlag::Read);
	for(u32 drawIndex = 0; drawIndex < 100; drawIndex++)
		B3D_TEST_ASSERT(validator.ValidateDraw());

	// Binding without a draw does not contribute an access.
	validator.ClearBindings();
	validator.AddResource(&secondResource, GpuAccessFlag::Write);
	validator.ClearBindings();
	validator.AddResource(&secondResource, GpuAccessFlag::Read);
	B3D_TEST_ASSERT(validator.ValidateDraw());

	validator.BeginRenderPass();
	validator.ClearBindings();
	validator.AddResource(&firstResource, GpuAccessFlag::Read);
	validator.AddResource(&firstResource, GpuAccessFlag::Write);
	B3D_TEST_ASSERT(validator.ValidateDraw());
	B3D_TEST_ASSERT(!validator.ValidateDraw());

	// Rejected draws must not publish accesses to otherwise independent resources.
	validator.ClearBindings();
	validator.AddResource(&firstResource, GpuAccessFlag::Read);
	validator.AddResource(&secondResource, GpuAccessFlag::Write);
	B3D_TEST_ASSERT(!validator.ValidateDraw());
	validator.ClearBindings();
	validator.AddResource(&secondResource, GpuAccessFlag::Write);
	B3D_TEST_ASSERT(validator.ValidateDraw());
	validator.BeginRenderPass();
	B3D_TEST_ASSERT(validator.ValidateDraw());
}

#endif

namespace
{
	/** Sets the transient resource configuration variables, and restores their earlier values when destroyed. */
	class TransientConfigurationScope
	{
	public:
		TransientConfigurationScope(u32 heapMinimumSize, u32 idleFrames, u32 maxCachedTextures)
			: mHeapMinimumSize(gGpuTransientHeapMinimumSize), mIdleFrames(gGpuTransientIdleFrames), mMaxCachedTextures(gGpuTransientMaxCachedTextures)
		{
			gGpuTransientHeapMinimumSize.Set(heapMinimumSize);
			gGpuTransientIdleFrames.Set(idleFrames);
			gGpuTransientMaxCachedTextures.Set(maxCachedTextures);
		}

		~TransientConfigurationScope()
		{
			gGpuTransientHeapMinimumSize.Set(mHeapMinimumSize);
			gGpuTransientIdleFrames.Set(mIdleFrames);
			gGpuTransientMaxCachedTextures.Set(mMaxCachedTextures);
		}

	private:
		u32 mHeapMinimumSize;
		u32 mIdleFrames;
		u32 mMaxCachedTextures;
	};

	/** Returns the number of heaps in all of the device's transient heap pools, and their total size. */
	GpuTransientHeapPoolStatistics GetTransientHeapStatistics(const GpuDevice& device)
	{
		GpuTransientHeapPoolStatistics output;
		for(const IGpuTransientHeapPool* pool : device.GetMemoryManager().GetTransientHeapPools())
		{
			const GpuTransientHeapPoolStatistics statistics = pool->GetStatistics();
			output.HeapCount += statistics.HeapCount;
			output.Capacity += statistics.Capacity;
		}

		return output;
	}

	/** Returns the source an explicit alias acquire needs to cover the accesses @p acquire orders after. */
	GpuAccessState GetAliasAcquireSource(const render::GpuAliasAcquire& acquire)
	{
		GpuAccessFlags access;
		if(acquire.Source.ReadStages != GpuStageFlag::None)
			access |= GpuAccessFlag::Read;

		if(acquire.Source.WriteStages != GpuStageFlag::None)
			access |= GpuAccessFlag::Write;

		return GpuAccessState(acquire.Source.GetStages(), access);
	}

	/** Returns an explicit alias acquire of @p buffer, placed with @p acquire, into @p destination. */
	GpuBufferBarrier CreateAliasAcquire(const TShared<render::GpuBuffer>& buffer, const render::GpuAliasAcquire& acquire, const GpuAccessState& destination)
	{
		return GpuBufferBarrier(buffer, GetAliasAcquireSource(acquire), destination, GpuBarrierFlag::AliasAcquire);
	}

	/** Returns an explicit alias acquire of @p texture, placed with @p acquire, into @p destination. */
	GpuTextureBarrier CreateAliasAcquire(const TShared<render::Texture>& texture, const render::GpuAliasAcquire& acquire, const GpuAccessState& destination)
	{
		return GpuTextureBarrier(texture, GetAliasAcquireSource(acquire), destination, GpuTextureSubresourceRange::AllSubresources(), GpuBarrierFlag::AliasAcquire);
	}
} // namespace

void GpuBackendTestSuite::TestTransientResourceAllocator()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	GetRenderThread().PostCommand([this, &device]()
	{
		static constexpr u32 kHeapSizeMegabytes = 4;
		const TransientConfigurationScope configurationScope(kHeapSizeMegabytes, 2, 2);

		GpuSubmissionTimeline timeline;
		timeline.AddSubmission(GpuQueueId(GQT_GRAPHICS, 0), GpuQueueMask::kNone);

		GpuTransientResourceAllocator allocator(*device);

		TextureCreateInformation textureInformation;
		textureInformation.Name = "Transient texture";
		textureInformation.Width = 64;
		textureInformation.Height = 64;
		textureInformation.Format = PF_RGBA8;
		textureInformation.Usage = TextureUsageFlag::RenderTarget;

		const TArrayView<const GpuTransientLastUse> noUses;

		// The same allocations in the same order reuse the textures cached by the previous frame. A texture is placed at most once per
		// scope, so the second allocation creates a new texture at the memory the first one released.
		bool isAliased = false;
		TShared<render::Texture> cachedTextures[2];
		for(u32 frame = 0; frame < 2; frame++)
		{
			GpuTransientScope& scope = allocator.BeginScope(timeline);
			for(u32 textureIndex = 0; textureIndex < 2; textureIndex++)
			{
				const GpuTransientTexture texture = scope.AllocateTexture(textureInformation, 0);
				B3D_TEST_ASSERT(texture.Texture != nullptr)
				if(texture.Texture == nullptr)
					continue;

				if(frame == 0)
				{
					cachedTextures[textureIndex] = texture.Texture;
					isAliased = texture.Texture->HasFixedLocation();
				}
				else
					B3D_TEST_ASSERT(!isAliased || texture.Texture == cachedTextures[textureIndex])

				scope.Release(*texture.Texture, noUses);
			}

			allocator.EndScope();
			device->EndFrame();

			const GpuTransientStatistics statistics = allocator.GetStatistics();
			B3D_TEST_ASSERT(statistics.PlacementCount == 2)
			if(isAliased)
			{
				B3D_TEST_ASSERT(statistics.CacheHits == (frame == 0 ? 0u : 2u))
				B3D_TEST_ASSERT(statistics.CacheMisses == (frame == 0 ? 2u : 0u))
				B3D_TEST_ASSERT(statistics.CachedTextures == 2)
			}
		}

		B3D_TEST_ASSERT(cachedTextures[0] != cachedTextures[1])

		// Textures are placed in transient memory whenever the device has a pool for their memory type
		GpuMemoryManager& memoryManager = device->GetMemoryManager();
		const GpuMemoryType textureMemoryType = memoryManager.GetMemoryRequirements(textureInformation).MemoryType;
		B3D_TEST_ASSERT(isAliased == (memoryManager.GetTransientHeapPool(textureMemoryType) != nullptr))

		if(isAliased)
		{
			// A cached texture whose memory is in use is not reused, so the second and third allocations create new textures. The end of the
			// scope then releases the least recently used textures beyond the cache size.
			TShared<render::Texture> liveTextures[3];
			{
				GpuTransientScope& scope = allocator.BeginScope(timeline);
				for(u32 textureIndex = 0; textureIndex < 3; textureIndex++)
				{
					liveTextures[textureIndex] = scope.AllocateTexture(textureInformation, 0).Texture;
					B3D_TEST_ASSERT(liveTextures[textureIndex] != nullptr)
				}

				B3D_TEST_ASSERT(liveTextures[0] == cachedTextures[0])
				for(const TShared<render::Texture>& texture : liveTextures)
				{
					if(texture != nullptr)
						scope.Release(*texture, noUses);
				}

				allocator.EndScope();

				const GpuTransientStatistics statistics = allocator.GetStatistics();
				B3D_TEST_ASSERT(statistics.PlacementCount == 3)
				B3D_TEST_ASSERT(statistics.CacheHits == 1)
				B3D_TEST_ASSERT(statistics.CacheMisses == 2)
				B3D_TEST_ASSERT(statistics.CachedTextures == 2)
			}

			// The textures created last remain cached
			{
				GpuTransientScope& scope = allocator.BeginScope(timeline);
				const GpuTransientTexture first = scope.AllocateTexture(textureInformation, 0);
				const GpuTransientTexture second = scope.AllocateTexture(textureInformation, 0);
				B3D_TEST_ASSERT(first.Texture == liveTextures[1] && second.Texture == liveTextures[2])

				if(first.Texture != nullptr)
					scope.Release(*first.Texture, noUses);

				if(second.Texture != nullptr)
					scope.Release(*second.Texture, noUses);

				allocator.EndScope();
				B3D_TEST_ASSERT(allocator.GetStatistics().CacheHits == 2)
			}

			// A scope releases the cached textures that went unused for the idle frames. A heap without references is released once it went
			// unused for the idle frames.
			device->EndFrame();
			allocator.BeginScope(timeline);
			allocator.EndScope();
			B3D_TEST_ASSERT(allocator.GetStatistics().CachedTextures == 2)

			device->EndFrame();
			allocator.BeginScope(timeline);
			allocator.EndScope();
			B3D_TEST_ASSERT(allocator.GetStatistics().CachedTextures == 0)

			// The renderer's context releases the transient resources of the renderer's start-up frame graphs as its frames advance,
			// which they do not in this test
			GpuWorkContext& rendererContext = render::GetRenderer()->GetGpuContext();
			rendererContext.AdvanceFrame();

			for(u32 frameIndex = 0; frameIndex <= gGpuTransientIdleFrames; frameIndex++)
				device->EndFrame();

			GpuTransientHeapPoolStatistics heapStatistics = GetTransientHeapStatistics(*device);
			B3D_TEST_ASSERT(heapStatistics.HeapCount == 0 && heapStatistics.Capacity == 0)

			// Scopes of two contexts open at the same time each see the heaps as free, so their textures share the heap one of them creates
			{
				const TShared<GpuWorkContext> firstContext = GpuWorkContext::Create(*device);
				const TShared<GpuWorkContext> secondContext = GpuWorkContext::Create(*device);
				GpuTransientResourceAllocator& firstAllocator = firstContext->GetTransientResourceAllocator();
				GpuTransientResourceAllocator& secondAllocator = secondContext->GetTransientResourceAllocator();

				GpuTransientScope& firstScope = firstAllocator.BeginScope(timeline);
				GpuTransientScope& secondScope = secondAllocator.BeginScope(timeline);
				const GpuTransientTexture firstTexture = firstScope.AllocateTexture(textureInformation, 0);
				const GpuTransientTexture secondTexture = secondScope.AllocateTexture(textureInformation, 0);
				B3D_TEST_ASSERT(firstTexture.Texture != nullptr && secondTexture.Texture != nullptr && firstTexture.Texture != secondTexture.Texture)

				heapStatistics = GetTransientHeapStatistics(*device);
				B3D_TEST_ASSERT(heapStatistics.HeapCount == 1 && heapStatistics.Capacity == (u64)kHeapSizeMegabytes * 1024 * 1024)

				if(firstTexture.Texture != nullptr)
					firstScope.Release(*firstTexture.Texture, noUses);

				if(secondTexture.Texture != nullptr)
					secondScope.Release(*secondTexture.Texture, noUses);

				firstAllocator.EndScope();
				secondAllocator.EndScope();
			}

			device->EndFrame();
		}

		// Validation: a resource not released before the end of its scope is reported
		{
			GpuTransientScope& scope = allocator.BeginScope(timeline);
			const GpuTransientTexture texture = scope.AllocateTexture(textureInformation, 0);
			B3D_TEST_ASSERT(texture.Texture != nullptr)
			{
				LoggingScope logs(*this);
				logs.ExpectError("A transient resource was not released before the end of the scope that placed it.");
				allocator.EndScope();
			}

			device->EndFrame();
		}

		// Buffers in mapped memory cannot be transient, even if the GPU only reads them
		{
			GpuTransientScope& scope = allocator.BeginScope(timeline);
			{
				LoggingScope logs(*this);
				logs.ExpectError("Transient buffers must be in GPU memory (GpuBufferMemory::Device), and can't be staging buffers.");

				const GpuBufferCreateInformation cpuWrittenInformation = GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), 64, GpuBufferFlag::None,
					GpuBufferMemory::Mapped);
				B3D_TEST_ASSERT(scope.AllocateBuffer(cpuWrittenInformation, 0).Buffer == nullptr)
			}

			allocator.EndScope();
			device->EndFrame();
		}

		// Validation: resources accessed by the CPU, and textures first used on a transfer queue, cannot be transient
		{
			GpuSubmissionTimeline transferTimeline;
			transferTimeline.AddSubmission(GpuQueueId(GQT_TRANSFER, 0), GpuQueueMask::kNone);

			TextureCreateInformation cpuTextureInformation = textureInformation;
			cpuTextureInformation.Name = "Transient CPU texture";
			cpuTextureInformation.Usage = TextureUsageFlag::StoreOnCPUWithGPUAccess;

			GpuTransientScope& scope = allocator.BeginScope(transferTimeline);
			{
				LoggingScope logs(*this);
				logs.ExpectError("The first use of transient texture 'Transient texture' cannot be on a transfer queue.");
				logs.ExpectError("Transient texture 'Transient CPU texture' must only be accessed by the GPU.");
				logs.ExpectError("Transient buffers must be in GPU memory (GpuBufferMemory::Device), and can't be staging buffers.");

				B3D_TEST_ASSERT(scope.AllocateTexture(textureInformation, 0).Texture == nullptr)
				B3D_TEST_ASSERT(scope.AllocateTexture(cpuTextureInformation, 0).Texture == nullptr)
				B3D_TEST_ASSERT(scope.AllocateBuffer(GpuBufferCreateInformation::CreateStagingWrite(1024), 0).Buffer == nullptr)
			}

			allocator.EndScope();
			device->EndFrame();
		}

		// With transient resources disabled, textures are created in persistent memory and never cached
		{
			gGpuTransientResources.Set(false);
			const u32 cachedTextureCount = allocator.GetStatistics().CachedTextures;

			GpuTransientScope& scope = allocator.BeginScope(timeline);
			const GpuTransientTexture texture = scope.AllocateTexture(textureInformation, 0);
			B3D_TEST_ASSERT(texture.Texture != nullptr)
			if(texture.Texture != nullptr)
			{
				B3D_TEST_ASSERT(!texture.Texture->HasFixedLocation())
				scope.Release(*texture.Texture, noUses);
			}

			allocator.EndScope();
			device->EndFrame();
			gGpuTransientResources.Set(true);

			const GpuTransientStatistics statistics = allocator.GetStatistics();
			B3D_TEST_ASSERT(statistics.PlacementCount == 1)
			B3D_TEST_ASSERT(statistics.CacheHits == 0)
			B3D_TEST_ASSERT(statistics.CacheMisses == 0)

			// The scope may have released textures that went unused for the idle frames
			B3D_TEST_ASSERT(statistics.CachedTextures <= cachedTextureCount)
		}
	}, "GpuBackendTestSuite::TestTransientResourceAllocator", true);
}

void GpuBackendTestSuite::TestTransientResourceExecution()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	GetRenderThread().PostCommand([this, &device]()
	{
		static constexpr u32 kSize = 64;
		const GpuQueueId graphics(GQT_GRAPHICS, 0);
		const GpuQueueId compute(GQT_COMPUTE, 0);
		B3D_TEST_ASSERT(device->GetQueueCount(GQT_COMPUTE) > 0)

		TextureCreateInformation textureInformation;
		textureInformation.Name = "Transient storage texture";
		textureInformation.Width = kSize;
		textureInformation.Height = kSize;
		textureInformation.Format = PF_RGBA8;
		textureInformation.Usage = TextureUsageFlag::AllowUnorderedAccessOnTheGPU;

		const GpuBufferCreateInformation bufferInformation = GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kSize * kSize);
		const u32 bufferBytes = kSize * kSize * sizeof(u32);

		// Staging buffers hold one pattern per resource. Their size covers a texture's staging pitch.
		const TShared<render::Texture> pitchTexture = device->CreateTexture(textureInformation);
		const ImageSubresourcePitch pitch = pitchTexture->GetStagingBufferPitchForSubresource(0, 0);
		const u32 stagingElementCount = pitch.RowPitch * pitch.SliceHeight;

		// Each pattern stores the pattern index in the high bits, and the element index in the low bits
		auto fnPatternValue = [](u32 pattern, u32 elementIndex) { return (pattern << 24) | elementIndex; };

		constexpr u32 kResourceCount = 4;
		TShared<render::GpuBuffer> uploads[kResourceCount];
		TShared<render::GpuBuffer> readbacks[kResourceCount];
		for(u32 resourceIndex = 0; resourceIndex < kResourceCount; resourceIndex++)
		{
			uploads[resourceIndex] = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingWrite(stagingElementCount * sizeof(u32)));
			readbacks[resourceIndex] = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(stagingElementCount * sizeof(u32)));

			const render::GpuBufferMappedScope mapping = uploads[resourceIndex]->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			u32* elements = static_cast<u32*>(mapping.GetMappedMemory());
			for(u32 elementIndex = 0; elementIndex < stagingElementCount; elementIndex++)
				elements[elementIndex] = fnPatternValue(resourceIndex + 1, elementIndex);
		}

		// Checks that the readback of a resource holds the resource's pattern in every element
		auto fnCheckReadback = [this, &readbacks, &pitch, &fnPatternValue](u32 resourceIndex, bool isTexture)
		{
			const render::GpuBufferMappedScope mapping = readbacks[resourceIndex]->Map(GpuMapOption::Read);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			const u32* elements = static_cast<const u32*>(mapping.GetMappedMemory());
			bool matches = true;
			for(u32 row = 0; row < kSize; row++)
			{
				for(u32 column = 0; column < kSize; column++)
				{
					const u32 elementIndex = isTexture ? row * pitch.RowPitch + column : row * kSize + column;
					matches &= elements[elementIndex] == fnPatternValue(resourceIndex + 1, elementIndex);
				}
			}

			B3D_TEST_ASSERT(matches)
		};

		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write, GpuImageLayout::TransferDestination);
		const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read, GpuImageLayout::TransferSource);
		const GpuAccessState hostRead(GpuStageFlag::Host, GpuAccessFlag::Read);

		// Returns the source of the alias acquire that starts a new lifetime of a resource. Earlier work on the queue may still access memory
		// that no earlier resource of the scope used.
		auto fnGetAcquireSource = [](const render::GpuCommandBuffer& commands, const GpuAliasAcquire& acquire)
		{
			GpuAccessState source = GetAliasAcquireSource(acquire);
			if(acquire.HasUnknownSourceAccess)
			{
				source.Stages |= GpuBackendUtility::GetQueueStageFlags(commands.GetQueueType()) & ~GpuStageFlags(GpuStageFlag::Host | GpuStageFlag::AllShaderAccelerationStructure);
				source.Access |= GpuAccessFlag::Write;
			}

			return source;
		};

		// Starts a new lifetime of a buffer, writes it with the resource's pattern and copies it to the resource's readback
		auto fnWriteAndReadBuffer = [&](render::GpuCommandBuffer& commands, const GpuTransientBuffer& buffer, u32 resourceIndex)
		{
			const GpuBufferBarrier acquireBarriers[] = { GpuBufferBarrier(buffer.Buffer, fnGetAcquireSource(commands, buffer.Acquire), transferWrite, GpuBarrierFlag::AliasAcquire),
				GpuBufferBarrier(readbacks[resourceIndex], GpuAccessState(), transferWrite) };
			commands.IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(acquireBarriers, 2)));
			commands.CopyBufferToBuffer(uploads[resourceIndex], buffer.Buffer, 0, 0, bufferBytes);
			commands.IssueBarriers(GpuBufferBarrier(buffer.Buffer, transferWrite, transferRead));
			commands.CopyBufferToBuffer(buffer.Buffer, readbacks[resourceIndex], 0, 0, bufferBytes);
			commands.IssueBarriers(GpuBufferBarrier(readbacks[resourceIndex], transferWrite, hostRead));
		};

		// The same for a texture
		auto fnWriteAndReadTexture = [&](render::GpuCommandBuffer& commands, const GpuTransientTexture& texture, u32 resourceIndex)
		{
			commands.IssueBarriers(GpuTextureBarrier(texture.Texture, fnGetAcquireSource(commands, texture.Acquire), transferWrite, GpuTextureSubresourceRange::AllSubresources(),
				GpuBarrierFlag::AliasAcquire));
			commands.IssueBarriers(GpuBufferBarrier(readbacks[resourceIndex], GpuAccessState(), transferWrite));
			commands.CopyBufferToTexture(uploads[resourceIndex], texture.Texture, 0, 0, 0);
			commands.IssueBarriers(GpuTextureBarrier(texture.Texture, transferWrite, transferRead));
			commands.CopyTextureToBuffer(texture.Texture, readbacks[resourceIndex], 0, 0);
			commands.IssueBarriers(GpuBufferBarrier(readbacks[resourceIndex], transferWrite, hostRead));
		};

		GpuAccessScope transferAccess;
		transferAccess.Add(GpuStageFlag::Transfer, GpuAccessFlag::Read | GpuAccessFlag::Write);

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<render::GpuCommandBufferPool> graphicsPool = GpuBarrierTestUtility::CreateCommandBufferPool(*device, GQT_GRAPHICS);
		const TShared<render::GpuCommandBufferPool> producerPool = GpuBarrierTestUtility::CreateCommandBufferPool(*device, GQT_COMPUTE);

		// The producer scope uses the compute queue first, then the graphics queue after a wait for the compute queue. The consumer scope
		// uses the graphics queue only.
		GpuSubmissionTimeline producerTimeline;
		producerTimeline.AddSubmission(compute, GpuQueueMask::kNone);
		producerTimeline.AddSubmission(graphics, GpuQueueMask(compute));

		GpuSubmissionTimeline consumerTimeline;
		consumerTimeline.AddSubmission(graphics, GpuQueueMask::kNone);

		const TransientConfigurationScope configurationScope(4, gGpuTransientIdleFrames, gGpuTransientMaxCachedTextures);
		GpuTransientResourceAllocator& allocator = context->GetTransientResourceAllocator();

		for(u32 frame = 0; frame < 2; frame++)
		{
			// The second buffer and the texture are placed over the memory released by the resources before them
			GpuTransientScope& producerScope = allocator.BeginScope(producerTimeline);
			const GpuTransientLastUse producerLastUse(0, transferAccess);
			const GpuTransientLastUse graphicsLastUse(1, transferAccess);

			const GpuTransientBuffer first = producerScope.AllocateBuffer(bufferInformation, 0);
			if(first.Buffer != nullptr)
				producerScope.Release(*first.Buffer, TArrayView<const GpuTransientLastUse>(&producerLastUse, 1));

			const GpuTransientBuffer second = producerScope.AllocateBuffer(bufferInformation, 1);
			if(second.Buffer != nullptr)
				producerScope.Release(*second.Buffer, TArrayView<const GpuTransientLastUse>(&graphicsLastUse, 1));

			const GpuTransientTexture texture = producerScope.AllocateTexture(textureInformation, 1);
			if(texture.Texture != nullptr)
				producerScope.Release(*texture.Texture, TArrayView<const GpuTransientLastUse>(&graphicsLastUse, 1));

			const bool isAllocated = first.Buffer != nullptr && second.Buffer != nullptr && texture.Texture != nullptr;
			B3D_TEST_ASSERT(isAllocated)
			if(!isAllocated)
			{
				allocator.EndScope();
				return;
			}

			// The allocator adds flags to the description, so the memory type comes from the buffer's own information
			GpuMemoryManager& memoryManager = device->GetMemoryManager();
			IGpuTransientHeapPool* bufferPool = memoryManager.GetTransientHeapPool(memoryManager.GetMemoryRequirements(GpuBufferCreateInformation(first.Buffer->GetInformation())).MemoryType);
			IGpuTransientHeapPool* texturePool = memoryManager.GetTransientHeapPool(memoryManager.GetMemoryRequirements(textureInformation).MemoryType);

			const bool isBufferAliased = first.Buffer->HasFixedLocation();
			B3D_TEST_ASSERT(isBufferAliased == (bufferPool != nullptr))
			B3D_TEST_ASSERT(first.Buffer != second.Buffer)

			// Accesses on the compute queue are ordered by the queue wait, so they are not part of the acquire's source
			if(isBufferAliased)
				B3D_TEST_ASSERT(second.Acquire.Source.GetStages() == GpuStageFlag::None)

			// A texture in the same pool as the buffers is placed over the second buffer, after its transfers on the same queue
			if(isBufferAliased && bufferPool == texturePool)
				B3D_TEST_ASSERT(texture.Acquire.Source.GetStages() == GpuStageFlag::Transfer)

			const TShared<render::GpuCommandBuffer> producerCommands = producerPool->Create(GpuCommandBufferCreateInformation::Create("Transient producer"));
			fnWriteAndReadBuffer(*producerCommands, first, 0);
			context->SubmitCommandBuffer(producerCommands, GpuQueueMask::kNone);

			const TShared<render::GpuCommandBuffer> graphicsCommands = graphicsPool->Create(GpuCommandBufferCreateInformation::Create("Transient producer on graphics"));
			fnWriteAndReadBuffer(*graphicsCommands, second, 1);
			fnWriteAndReadTexture(*graphicsCommands, texture, 2);
			context->SubmitCommandBuffer(graphicsCommands, GpuQueueMask(compute));
			allocator.EndScope();

			// Aliasing keeps the peak memory use of the scope below the total size of its allocations. The second frame reuses every cached
			// resource.
			GpuTransientStatistics statistics = allocator.GetStatistics();
			B3D_TEST_ASSERT(statistics.PlacementCount == 3)
			if(isBufferAliased)
				B3D_TEST_ASSERT(statistics.LastScope.PeakUsed < statistics.LastScope.RequestedBytes)

			if(frame == 1)
				B3D_TEST_ASSERT(statistics.CacheMisses == 0)

			// The consumer scope reuses the memory of the producer scope, and with it the first buffer's cached resource
			GpuTransientScope& consumerScope = allocator.BeginScope(consumerTimeline);
			const GpuTransientLastUse consumerLastUse(0, transferAccess);
			const GpuTransientBuffer consumer = consumerScope.AllocateBuffer(bufferInformation, 0);
			B3D_TEST_ASSERT(consumer.Buffer != nullptr)
			if(consumer.Buffer == nullptr)
			{
				allocator.EndScope();
				return;
			}

			consumerScope.Release(*consumer.Buffer, TArrayView<const GpuTransientLastUse>(&consumerLastUse, 1));
			B3D_TEST_ASSERT(!isBufferAliased || consumer.Buffer == first.Buffer)

			const TShared<render::GpuCommandBuffer> consumerCommands = graphicsPool->Create(GpuCommandBufferCreateInformation::Create("Transient consumer"));
			fnWriteAndReadBuffer(*consumerCommands, consumer, 3);
			context->SubmitCommandBuffer(consumerCommands, GpuQueueMask::kNone);
			allocator.EndScope();

			statistics = allocator.GetStatistics();
			B3D_TEST_ASSERT(statistics.PlacementCount == 1)
			B3D_TEST_ASSERT(statistics.CacheHits == (isBufferAliased ? 1u : 0u))

			device->WaitUntilIdle();
			device->EndFrame();

			fnCheckReadback(0, false);
			fnCheckReadback(1, false);
			fnCheckReadback(2, true);
			fnCheckReadback(3, false);
		}
	}, "GpuBackendTestSuite::TestTransientResourceExecution", true);
}

void GpuBackendTestSuite::TestTransientResourcePlacement()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	GetRenderThread().PostCommand([this, &device]()
	{
		const TransientConfigurationScope configurationScope(4, 2, 2);

		GpuSubmissionTimeline timeline;
		timeline.AddSubmission(GpuQueueId(GQT_GRAPHICS, 0), GpuQueueMask::kNone);

		GpuTransientResourceAllocator allocator(*device);

		TextureCreateInformation textureInformation;
		textureInformation.Name = "Placed texture";
		textureInformation.Width = 64;
		textureInformation.Height = 64;
		textureInformation.Format = PF_RGBA8;
		textureInformation.Usage = TextureUsageFlag::RenderTarget;

		const TArrayView<const GpuTransientLastUse> noUses;
		GpuMemoryManager& memoryManager = device->GetMemoryManager();
		const bool isAliased = memoryManager.GetTransientHeapPool(memoryManager.GetMemoryRequirements(textureInformation).MemoryType) != nullptr;

		// Unplaced textures have no memory. Placement creates the native resource of a new texture.
		TShared<render::Texture> textures[2];
		{
			for(TShared<render::Texture>& texture : textures)
			{
				texture = allocator.GetOrCreateTexture(textureInformation);
				B3D_TEST_ASSERT(texture != nullptr)
				if(texture == nullptr)
					return;

#if B3D_BUILD_TYPE_DEVELOPMENT
				B3D_TEST_ASSERT(texture->IsUnplaced())
#endif
			}

			B3D_TEST_ASSERT(textures[0] != textures[1])

			GpuTransientScope& scope = allocator.BeginScope(timeline);
			for(const TShared<render::Texture>& texture : textures)
			{
				const GpuTransientPlacement placement = scope.PlaceTexture(*texture, 0);
				B3D_TEST_ASSERT(!placement.Recreated)
				B3D_TEST_ASSERT(texture->HasFixedLocation() == isAliased)

#if B3D_BUILD_TYPE_DEVELOPMENT
				B3D_TEST_ASSERT(!texture->IsUnplaced())
#endif

				scope.Release(*texture, noUses);
			}

			allocator.EndScope();
			device->EndFrame();

			const GpuTransientStatistics statistics = allocator.GetStatistics();
			B3D_TEST_ASSERT(statistics.PlacementCount == 2)
			B3D_TEST_ASSERT(statistics.CacheMisses == (isAliased ? 2u : 0u))
			B3D_TEST_ASSERT(statistics.CachedTextures == (isAliased ? 2u : 0u))
		}

		// Validation: only unplaced textures can be placed, and their first use cannot be on a transfer queue
		{
			GpuSubmissionTimeline transferTimeline;
			transferTimeline.AddSubmission(GpuQueueId(GQT_TRANSFER, 0), GpuQueueMask::kNone);

			const TShared<render::Texture> texture = allocator.GetOrCreateTexture(textureInformation);
			B3D_TEST_ASSERT(texture != nullptr)

			LoggingScope logs(*this);
			logs.ExpectError("Only an unplaced transient resource can be placed.");
			logs.ExpectError("The first use of transient texture 'Placed texture' cannot be on a transfer queue.");

			GpuTransientScope& scope = allocator.BeginScope(timeline);
			scope.PlaceTexture(*device->CreateTexture(textureInformation), 0);
			allocator.EndScope();

			// The texture remains unplaced
			GpuTransientScope& transferScope = allocator.BeginScope(transferTimeline);
			if(texture != nullptr)
				transferScope.PlaceTexture(*texture, 0);

			allocator.EndScope();
			if(texture != nullptr)
				allocator.Return(*texture);

			device->EndFrame();
		}

		if(!isAliased)
			return;

		// The same requests in the same order return the same textures, which keep their memory
		{
			const TShared<render::Texture> first = allocator.GetOrCreateTexture(textureInformation);
			const TShared<render::Texture> second = allocator.GetOrCreateTexture(textureInformation);
			B3D_TEST_ASSERT(first == textures[0] && second == textures[1])

			GpuTransientScope& scope = allocator.BeginScope(timeline);
			for(const TShared<render::Texture>& texture : textures)
			{
				B3D_TEST_ASSERT(!scope.PlaceTexture(*texture, 0).Recreated)
				scope.Release(*texture, noUses);
			}

			allocator.EndScope();
			device->EndFrame();

			const GpuTransientStatistics statistics = allocator.GetStatistics();
			B3D_TEST_ASSERT(statistics.CacheHits == 2)
			B3D_TEST_ASSERT(statistics.CacheMisses == 0)
			B3D_TEST_ASSERT(statistics.Relocations == 0)
		}

		// Both textures were cached at the memory the first one released. While the first one holds it, the second one is recreated
		// at other memory.
		{
			for(const TShared<render::Texture>& texture : textures)
				B3D_TEST_ASSERT(allocator.GetOrCreateTexture(textureInformation) == texture)

			GpuTransientScope& scope = allocator.BeginScope(timeline);
			B3D_TEST_ASSERT(!scope.PlaceTexture(*textures[0], 0).Recreated)
			B3D_TEST_ASSERT(scope.PlaceTexture(*textures[1], 0).Recreated)
			B3D_TEST_ASSERT(textures[1]->HasFixedLocation())

			for(const TShared<render::Texture>& texture : textures)
				scope.Release(*texture, noUses);

			allocator.EndScope();
			device->EndFrame();

			const GpuTransientStatistics statistics = allocator.GetStatistics();
			B3D_TEST_ASSERT(statistics.CacheHits == 1)
			B3D_TEST_ASSERT(statistics.Relocations == 1)
			B3D_TEST_ASSERT(statistics.CacheMisses == 0)
			B3D_TEST_ASSERT(statistics.CachedTextures == 2)
		}

		// A held texture is neither returned again nor evicted, even though it was cached first. Eviction beyond the cache size
		// releases the oldest of the others.
		TShared<render::Texture> survivor;
		{
			const TShared<render::Texture> held = allocator.GetOrCreateTexture(textureInformation);
			B3D_TEST_ASSERT(held == textures[0])

			TShared<render::Texture> placed[3];
			for(TShared<render::Texture>& texture : placed)
			{
				texture = allocator.GetOrCreateTexture(textureInformation);
				B3D_TEST_ASSERT(texture != nullptr && texture != held)
				if(texture == nullptr)
					return;
			}

			B3D_TEST_ASSERT(placed[0] == textures[1])

			GpuTransientScope& scope = allocator.BeginScope(timeline);
			for(const TShared<render::Texture>& texture : placed)
			{
				scope.PlaceTexture(*texture, 0);
				scope.Release(*texture, noUses);
			}

			allocator.EndScope();
			device->EndFrame();
			B3D_TEST_ASSERT(allocator.GetStatistics().CachedTextures == 2)

			// The held texture and the last placed one remain
			allocator.Return(*held);
			B3D_TEST_ASSERT(allocator.GetOrCreateTexture(textureInformation) == held)
			B3D_TEST_ASSERT(allocator.GetOrCreateTexture(textureInformation) == placed[2])
			allocator.Return(*held);
			allocator.Return(*placed[2]);
			survivor = placed[2];
		}

		// A detached texture leaves the cache, and keeps its native resource until it is moved off transient memory
		{
			const TShared<render::Texture> detached = allocator.GetOrCreateTexture(textureInformation);
			B3D_TEST_ASSERT(detached == textures[0])
			allocator.Detach(*detached);
			B3D_TEST_ASSERT(allocator.GetStatistics().CachedTextures == 1)
			B3D_TEST_ASSERT(detached->HasFixedLocation())

#if B3D_BUILD_TYPE_DEVELOPMENT
			B3D_TEST_ASSERT(!detached->IsUnplaced())
#endif

			const GpuMemoryType memoryType = memoryManager.GetMemoryRequirements(textureInformation).MemoryType;
			detached->SetAllocation(GpuAllocation::CreatePending(memoryManager.GetPersistentAllocator(memoryType)), GpuObjectCreateFlag::None);
			B3D_TEST_ASSERT(!detached->HasFixedLocation())

			const TShared<render::Texture> next = allocator.GetOrCreateTexture(textureInformation);
			B3D_TEST_ASSERT(next == survivor)
			allocator.Return(*next);

			// A texture created anew has nothing in the cache to remove
			const TShared<render::Texture> held = allocator.GetOrCreateTexture(textureInformation);
			const TShared<render::Texture> created = allocator.GetOrCreateTexture(textureInformation);
			B3D_TEST_ASSERT(created != nullptr && created != held && created != detached)
			if(created != nullptr)
				allocator.Detach(*created);

			allocator.Return(*held);
			B3D_TEST_ASSERT(allocator.GetStatistics().CachedTextures == 1)
		}

		device->WaitUntilIdle();
	}, "GpuBackendTestSuite::TestTransientResourcePlacement", true);
}

#if B3D_BUILD_TYPE_DEVELOPMENT
void GpuBackendTestSuite::TestBarrierResourceValidation()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	// Shaders are resources, which are created outside of the render thread
	const TShared<GpuDevice> device = backend.GetDevice(0);
	const TShared<GpuComputePipelineState> pipeline = CreateTestDispatchPipeline(*device);

	// The D3D12 debug layer tracks layouts natively and fails to close a command list that copies into a texture in another layout
	const bool recordsMisdeclaredLayouts = String(backend.GetBackendName()) != "bsfD3D12GpuBackend";

	GetRenderThread().PostCommand([this, &device, &pipeline, recordsMisdeclaredLayouts]()
	{
		static constexpr u32 kSize = 16;
		const GpuAccessFlags readWrite = GpuAccessFlag::Read | GpuAccessFlag::Write;
		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write, GpuImageLayout::TransferDestination);
		const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read, GpuImageLayout::TransferSource);
		const GpuAccessState computeReadWrite(GpuStageFlag::ComputeShaderNonUniform, readWrite, GpuImageLayout::General);

		// Declares accesses in other stages than the ones the commands access in
		const GpuAccessState host(GpuStageFlag::Host, readWrite);

		const GpuBufferCreateInformation bufferInformation = GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kSize * kSize,
			GpuBufferFlag::GpuWrite);

		TextureCreateInformation textureInformation;
		textureInformation.Width = kSize;
		textureInformation.Height = kSize;
		textureInformation.Format = PF_R32U;
		textureInformation.Usage = TextureUsageFlag::AllowUnorderedAccessOnTheGPU;

		const auto fnCreateBuffer = [&device, &bufferInformation](const char* name)
		{
			const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(bufferInformation);
			buffer->SetName(name);
			return buffer;
		};

		const auto fnCreateTexture = [&device, &textureInformation](const char* name)
		{
			TextureCreateInformation information = textureInformation;
			information.Name = name;
			return device->CreateTexture(information);
		};

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);

		// The command buffers share one validator, as a frame graph's do, so resource states carry over from one to the next
		GpuBarrierValidator validator;
		const TShared<GpuCommandBuffer> commandBuffer = pool->Create(GpuCommandBufferCreateInformation::Create("Barrier resource validation"));
		commandBuffer->SetValidator(&validator);

		GpuSubmissionTimeline timeline;
		timeline.AddSubmission(GpuQueueId(GQT_GRAPHICS, 0), GpuQueueMask::kNone);

		GpuTransientResourceAllocator allocator(*device);
		const TArrayView<const GpuTransientLastUse> noUses;

		GpuAccessScope transferAccess;
		transferAccess.Add(GpuStageFlag::Transfer, GpuAccessFlag::Write);
		const GpuTransientLastUse transferLastUse(0, transferAccess);

		// A cached texture returned again keeps its native resource, but has no memory until it is placed
		TShared<render::Texture> unplaced;
		GpuMemoryManager& memoryManager = device->GetMemoryManager();
		if(memoryManager.GetTransientHeapPool(memoryManager.GetMemoryRequirements(textureInformation).MemoryType) != nullptr)
		{
			TextureCreateInformation unplacedInformation = textureInformation;
			unplacedInformation.Name = "Unplaced";

			GpuTransientScope& scope = allocator.BeginScope(timeline);
			const GpuTransientTexture cached = scope.AllocateTexture(unplacedInformation, 0);
			if(cached.Texture != nullptr)
				scope.Release(*cached.Texture, noUses);

			allocator.EndScope();

			unplaced = allocator.GetOrCreateTexture(unplacedInformation);
			B3D_TEST_ASSERT(unplaced != nullptr && unplaced == cached.Texture)
		}

		// Three buffers on the same memory, each placed over the previous one
		GpuTransientScope& scope = allocator.BeginScope(timeline);
		const GpuTransientBuffer superseded = scope.AllocateBuffer(bufferInformation, 0);
		if(superseded.Buffer != nullptr)
			scope.Release(*superseded.Buffer, TArrayView<const GpuTransientLastUse>(&transferLastUse, 1));

		const GpuTransientBuffer acquired = scope.AllocateBuffer(bufferInformation, 0);
		if(acquired.Buffer != nullptr)
			scope.Release(*acquired.Buffer, TArrayView<const GpuTransientLastUse>(&transferLastUse, 1));

		const GpuTransientBuffer misacquired = scope.AllocateBuffer(bufferInformation, 0);
		if(misacquired.Buffer != nullptr)
			scope.Release(*misacquired.Buffer, noUses);

		B3D_TEST_ASSERT(superseded.Buffer != nullptr && acquired.Buffer != nullptr && misacquired.Buffer != nullptr)
		const bool hasAliasedBuffers = superseded.Buffer != nullptr && acquired.Buffer != nullptr && misacquired.Buffer != nullptr &&
			superseded.Buffer->HasFixedLocation() && superseded.Buffer->GetGpuResource() != nullptr;

		if(hasAliasedBuffers)
		{
			superseded.Buffer->SetName("Superseded");
			acquired.Buffer->SetName("Acquired");
			misacquired.Buffer->SetName("AliasAcquireSource");
			B3D_TEST_ASSERT(acquired.Acquire.Source.WriteStages == GpuStageFlag::Transfer)
			B3D_TEST_ASSERT(misacquired.Acquire.Source.WriteStages == GpuStageFlag::Transfer)

			validator.DeclareAliasAcquire(*superseded.Buffer, superseded.Acquire);
			validator.DeclareAliasAcquire(*acquired.Buffer, acquired.Acquire);
			validator.DeclareAliasAcquire(*misacquired.Buffer, misacquired.Acquire);
		}

		// Two resources on the same memory, outside of the allocator. The successor supersedes the predecessor.
		const TShared<render::GpuBuffer> predecessor = fnCreateBuffer("TogetherPredecessor");
		const TShared<render::GpuBuffer> successor = fnCreateBuffer("TogetherSuccessor");
		IGpuResource* const successorPredecessors[] = { predecessor->GetGpuResource() };
		GpuAliasAcquire successorAcquire;
		successorAcquire.Predecessors = TArrayView<IGpuResource* const>(successorPredecessors, 1);
		validator.DeclareAliasAcquire(*successor, successorAcquire);

		const TShared<render::GpuBuffer> beforeAliasAcquire = fnCreateBuffer("BeforeAliasAcquire");
		validator.DeclareAliasAcquire(*beforeAliasAcquire, GpuAliasAcquire());

		LoggingScope logs(*this);
		if(hasAliasedBuffers)
		{
			logs.ExpectError("The resource was used after an alias acquire of another resource took over its memory. Buffer: 'Superseded'.");
			logs.ExpectError("The source of an alias acquire is missing stages or writes of the source of its GpuAliasAcquire. Buffer: 'AliasAcquireSource'.");

			// Vulkan synchronization validation reports the copy into the superseded buffer
			logs.IgnoreError("[Superseded], which was previously written by another vkCmdCopyBuffer command");
		}

		logs.ExpectError("A barrier of an earlier resource on the memory is issued together with the alias acquire that supersedes it. Resource: 'TogetherSuccessor'.");
		logs.ExpectError("The resource was used before its alias acquire. Buffer: 'BeforeAliasAcquire'.");

		if(unplaced != nullptr)
			logs.ExpectError("The resource was used while it is unplaced, without memory from its transient resource allocator. Place it first. Image: 'Unplaced'.");

		logs.ExpectError("The source of a barrier is missing stages that accessed the resource since the previous barrier. Buffer: 'CarriedState'.");
		logs.ExpectError("The resource was accessed in stages its resting state does not allow, without a barrier. Buffer: 'RestingBuffer'.");
		if(recordsMisdeclaredLayouts)
			logs.ExpectError("The resource was accessed in stages its resting state does not allow, without a barrier. Image: 'RestingTexture'.");

		if(pipeline != nullptr)
		{
			const String hazard = "The resource was accessed by a draw, dispatch or build after another one wrote it, without a barrier in between.";
			logs.ExpectError(hazard + " Buffer: 'InPassHazard'.");
			logs.ExpectError(hazard + " Image: 'InPassHazardTexture'.");
		}

		const TShared<render::GpuBuffer> source = fnCreateBuffer("Source");
		commandBuffer->IssueBarriers(GpuBufferBarrier(source, GpuAccessState(), transferRead));

		// An alias acquire ends the lifetime of the earlier resources on the memory, and must cover the accesses they were released with
		if(hasAliasedBuffers)
		{
			commandBuffer->IssueBarriers(CreateAliasAcquire(superseded.Buffer, superseded.Acquire, transferWrite));
			commandBuffer->CopyBufferToBuffer(source, superseded.Buffer, 0, 0, sizeof(u32));
			commandBuffer->IssueBarriers(CreateAliasAcquire(acquired.Buffer, acquired.Acquire, transferWrite));
			commandBuffer->CopyBufferToBuffer(source, acquired.Buffer, 0, 0, sizeof(u32));
			commandBuffer->CopyBufferToBuffer(source, superseded.Buffer, 0, 0, sizeof(u32));

			commandBuffer->IssueBarriers(GpuBufferBarrier(misacquired.Buffer, GpuAccessState(), transferWrite, GpuBarrierFlag::AliasAcquire));
		}

		// The barriers of one call are not ordered against each other, so an alias acquire must not share a call with a barrier of a
		// resource it supersedes
		{
			const GpuBufferBarrier barriers[] = { GpuBufferBarrier(predecessor, GpuAccessState(), transferWrite),
				GpuBufferBarrier(successor, GpuAccessState(), transferWrite, GpuBarrierFlag::AliasAcquire) };
			commandBuffer->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(barriers, 2)));
		}

		// A resource with a declared alias acquire must not be used before it
		commandBuffer->CopyBufferToBuffer(source, beforeAliasAcquire, 0, 0, sizeof(u32));

		// An unplaced texture must be placed before its first use
		if(unplaced != nullptr)
			commandBuffer->IssueBarriers(GpuTextureBarrier(unplaced, GpuAccessState(), transferWrite));

		// With resting state validation, resources that no barrier covers must be accessed within their resting state. The
		// validator identifies resources by address, so every resource must outlive the recording.
		const TShared<render::GpuBuffer> restingBuffer = fnCreateBuffer("RestingBuffer");
		const TShared<render::Texture> restingTexture = fnCreateTexture("RestingTexture");
		const ImageSubresourcePitch pitch = restingTexture->GetStagingBufferPitchForSubresource(0, 0);
		const TShared<render::GpuBuffer> upload = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingWrite(pitch.RowPitch * pitch.SliceHeight * sizeof(u32)));
		upload->SetName("Upload");
		commandBuffer->IssueBarriers(GpuBufferBarrier(upload, GpuAccessState(), transferRead));

		const bool validateRestingStates = gGpuValidateRestingStates;
		gGpuValidateRestingStates.Set(true);

		commandBuffer->CopyBufferToBuffer(source, restingBuffer, 0, 0, sizeof(u32));
		if(recordsMisdeclaredLayouts)
			commandBuffer->CopyBufferToTexture(upload, restingTexture, 0, 0, 0);

		gGpuValidateRestingStates.Set(validateRestingStates);

		// A dispatch must not access what an earlier dispatch wrote without a barrier in between
		if(pipeline != nullptr)
		{
			const TShared<render::GpuBuffer> hazardBuffer = fnCreateBuffer("InPassHazard");
			const TShared<render::Texture> hazardTexture = fnCreateTexture("InPassHazardTexture");
			const auto fnIssueBarriers = [&commandBuffer, &hazardBuffer, &hazardTexture](const GpuAccessState& source, const GpuAccessState& textureSource, const GpuAccessState& destination)
			{
				const GpuBufferBarrier bufferBarrier(hazardBuffer, source, destination);
				const GpuTextureBarrier textureBarrier(hazardTexture, textureSource, destination);
				commandBuffer->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(&bufferBarrier, 1), TArrayView<const GpuTextureBarrier>(&textureBarrier, 1)));
			};

			// The new texture starts at rest, and the dispatches overwrite it
			const GpuAccessState discardedRest = GpuBarrierTestUtility::GetDiscardedRestingState(*hazardTexture);

			const TShared<render::GpuParameterSet> parameters = context->GetParameterSetPool().Create(pipeline->GetParameterLayout()->GetSet(0), 0);
			parameters->SetStorageBuffer("OutputBuffer", hazardBuffer);
			parameters->SetStorageTexture("OutputTexture", hazardTexture, TextureSurface());

			fnIssueBarriers(GpuAccessState(), discardedRest, computeReadWrite);
			commandBuffer->SetGpuComputePipelineState(pipeline);
			commandBuffer->SetGpuParameterSet(parameters);
			commandBuffer->DispatchCompute(1, 1, 1);
			commandBuffer->DispatchCompute(1, 1, 1);

			// A barrier orders the next dispatch after the earlier writes
			fnIssueBarriers(computeReadWrite, computeReadWrite, computeReadWrite);
			commandBuffer->DispatchCompute(1, 1, 1);
		}

		// A barrier on the next command buffer must cover the accesses on the previous one
		const TShared<render::GpuBuffer> carried = fnCreateBuffer("CarriedState");
		commandBuffer->IssueBarriers(GpuBufferBarrier(carried, GpuAccessState(), transferWrite));
		commandBuffer->CopyBufferToBuffer(source, carried, 0, 0, sizeof(u32));
		commandBuffer->End();

		const TShared<GpuCommandBuffer> nextCommandBuffer = pool->Create(GpuCommandBufferCreateInformation::Create("Barrier resource validation, continued"));
		nextCommandBuffer->SetValidator(&validator);
		nextCommandBuffer->IssueBarriers(GpuBufferBarrier(carried, host, transferRead));
		nextCommandBuffer->End();

		// The command buffers are never submitted
		if(unplaced != nullptr)
			allocator.Return(*unplaced);

		allocator.EndScope();
		pool->Reset();

		// Backends may only report their validation messages when the device next goes idle, which must happen within the logging scope
		device->WaitUntilIdle();
	}, "GpuBackendTestSuite::TestBarrierResourceValidation", true);
}
#endif

void GpuBackendTestSuite::TestTransientAliasing()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	// Shaders are resources, which are created outside of the render thread
	const TShared<GpuDevice> device = backend.GetDevice(0);
	const TShared<GpuComputePipelineState> pipeline = CreateTestDispatchPipeline(*device);
	GetRenderThread().PostCommand([this, &device, &pipeline]()
	{
		static constexpr u32 kSize = 16;
		static constexpr u32 kDispatchPattern = 0x5A000000;
		static constexpr u32 kBufferBytes = kSize * kSize * sizeof(u32);
		const GpuAccessFlags readWrite = GpuAccessFlag::Read | GpuAccessFlag::Write;
		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write, GpuImageLayout::TransferDestination);
		const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read, GpuImageLayout::TransferSource);
		const GpuAccessState hostRead(GpuStageFlag::Host, GpuAccessFlag::Read);
		const GpuAccessState computeReadWrite(GpuStageFlag::ComputeShaderNonUniform, readWrite, GpuImageLayout::General);

		const GpuBufferCreateInformation bufferInformation = GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kSize * kSize,
			GpuBufferFlag::GpuWrite);

		TextureCreateInformation textureInformation;
		textureInformation.Name = "Transient aliased texture";
		textureInformation.Width = kSize;
		textureInformation.Height = kSize;
		textureInformation.Format = PF_R32U;
		textureInformation.Usage = TextureUsageFlag::AllowUnorderedAccessOnTheGPU;

		const ImageSubresourcePitch pitch = device->CreateTexture(textureInformation)->GetStagingBufferPitchForSubresource(0, 0);
		const u32 stagingElementCount = pitch.RowPitch * pitch.SliceHeight;

		// Each resource gets its own pattern, with the resource index in the high bits and the element index in the low bits
		static constexpr u32 kResourceCount = 4;
		TShared<render::GpuBuffer> uploads[kResourceCount];
		TShared<render::GpuBuffer> readbacks[kResourceCount];
		for(u32 resourceIndex = 0; resourceIndex < kResourceCount; resourceIndex++)
		{
			uploads[resourceIndex] = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingWrite(stagingElementCount * sizeof(u32)));
			readbacks[resourceIndex] = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(stagingElementCount * sizeof(u32)));

			const render::GpuBufferMappedScope mapping = uploads[resourceIndex]->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			u32* elements = static_cast<u32*>(mapping.GetMappedMemory());
			for(u32 elementIndex = 0; elementIndex < stagingElementCount; elementIndex++)
				elements[elementIndex] = ((resourceIndex + 1) << 24) | elementIndex;
		}

		// Checks that a readback holds @p pattern in the high bits of every element. The low bits hold the element index of a copy,
		// or the thread index of a dispatch.
		auto fnCheckReadback = [this, &pitch](const TShared<render::GpuBuffer>& readback, bool isTexture, u32 pattern, bool isDispatch, const String& caseName)
		{
			const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			const u32* elements = static_cast<const u32*>(mapping.GetMappedMemory());
			bool matches = true;
			for(u32 row = 0; row < kSize; row++)
			{
				for(u32 column = 0; column < kSize; column++)
				{
					const u32 elementIndex = isTexture ? row * pitch.RowPitch + column : row * kSize + column;
					matches &= elements[elementIndex] == (pattern | (isDispatch ? row * kSize + column : elementIndex));
				}
			}

			B3D_TEST_ASSERT_MSG(matches, caseName + ": the readback does not hold the written values.")
		};

		const auto fnIssueReadbackBarriers = [&readbacks](render::GpuCommandBuffer& commands, const GpuAccessState& source, const GpuAccessState& destination)
		{
			GpuBufferBarrier barriers[] = { GpuBufferBarrier(readbacks[0], source, destination), GpuBufferBarrier(readbacks[1], source, destination),
				GpuBufferBarrier(readbacks[2], source, destination), GpuBufferBarrier(readbacks[3], source, destination) };
			commands.IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(barriers, kResourceCount)));
		};

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);

		GpuSubmissionTimeline timeline;
		timeline.AddSubmission(GpuQueueId(GQT_GRAPHICS, 0), GpuQueueMask::kNone);

		GpuTransientResourceAllocator allocator(*device);
		const TArrayView<const GpuTransientLastUse> noUses;

		GpuAccessScope transferAccess;
		transferAccess.Add(GpuStageFlag::Transfer, readWrite);

		// Two buffers, then two textures, each placed over the memory the one before it released. Passes count the releases.
		GpuTransientScope& scope = allocator.BeginScope(timeline);
		const GpuTransientLastUse lastUses[] = { GpuTransientLastUse(0, transferAccess, 1), GpuTransientLastUse(0, transferAccess, 2),
			GpuTransientLastUse(0, transferAccess, 3), GpuTransientLastUse(0, transferAccess, 4) };

		const GpuTransientBuffer firstBuffer = scope.AllocateBuffer(bufferInformation, 0);
		if(firstBuffer.Buffer != nullptr)
			scope.Release(*firstBuffer.Buffer, TArrayView<const GpuTransientLastUse>(&lastUses[0], 1));

		const GpuTransientBuffer secondBuffer = scope.AllocateBuffer(bufferInformation, 0);
		if(secondBuffer.Buffer != nullptr)
			scope.Release(*secondBuffer.Buffer, TArrayView<const GpuTransientLastUse>(&lastUses[1], 1));

		const GpuTransientTexture firstTexture = scope.AllocateTexture(textureInformation, 0);
		if(firstTexture.Texture != nullptr)
			scope.Release(*firstTexture.Texture, TArrayView<const GpuTransientLastUse>(&lastUses[2], 1));

		const GpuTransientTexture secondTexture = scope.AllocateTexture(textureInformation, 0);
		if(secondTexture.Texture != nullptr)
			scope.Release(*secondTexture.Texture, TArrayView<const GpuTransientLastUse>(&lastUses[3], 1));

		const bool isAllocated = firstBuffer.Buffer != nullptr && secondBuffer.Buffer != nullptr && firstTexture.Texture != nullptr && secondTexture.Texture != nullptr;
		B3D_TEST_ASSERT(isAllocated)
		if(!isAllocated)
		{
			allocator.EndScope();
			return;
		}

		// The second resource of each pair orders its first use after the transfers of the first one
		const bool isBufferAliased = firstBuffer.Buffer->HasFixedLocation();
		const bool isTextureAliased = firstTexture.Texture->HasFixedLocation();
		if(isBufferAliased)
		{
			B3D_TEST_ASSERT(secondBuffer.Acquire.Source.GetStages() == GpuStageFlag::Transfer)
			B3D_TEST_ASSERT(secondBuffer.LatestPredecessorPassIndex == 1u)
		}

		if(isTextureAliased)
		{
			B3D_TEST_ASSERT(secondTexture.Acquire.Source.GetStages() == GpuStageFlag::Transfer)
			B3D_TEST_ASSERT(secondTexture.LatestPredecessorPassIndex == 3u)
		}

		const TShared<render::GpuBuffer> unrelated = device->CreateGpuBuffer(bufferInformation);
		const TShared<GpuCommandBuffer> commands = pool->Create(GpuCommandBufferCreateInformation::Create("Transient explicit aliasing"));

#if B3D_BUILD_TYPE_DEVELOPMENT
		// Development builds validate the alias acquires as a frame graph does, with one validator per scope
		GpuBarrierValidator validator;
		commands->SetValidator(&validator);
		validator.DeclareAliasAcquire(*firstBuffer.Buffer, firstBuffer.Acquire);
		validator.DeclareAliasAcquire(*secondBuffer.Buffer, secondBuffer.Acquire);
		validator.DeclareAliasAcquire(*firstTexture.Texture, firstTexture.Acquire);
		validator.DeclareAliasAcquire(*secondTexture.Texture, secondTexture.Acquire);
#endif

		fnIssueReadbackBarriers(*commands, GpuAccessState(), transferWrite);
		commands->IssueBarriers(GpuBufferBarrier(unrelated, GpuAccessState(), transferWrite));

		// Full alias acquires of the buffers
		const auto fnWriteAndReadBuffer = [&](const GpuTransientBuffer& buffer, u32 resourceIndex)
		{
			commands->IssueBarriers(CreateAliasAcquire(buffer.Buffer, buffer.Acquire, transferWrite));
			commands->CopyBufferToBuffer(uploads[resourceIndex], buffer.Buffer, 0, 0, kBufferBytes);
			commands->IssueBarriers(GpuBufferBarrier(buffer.Buffer, transferWrite, transferRead));
			commands->CopyBufferToBuffer(buffer.Buffer, readbacks[resourceIndex], 0, 0, kBufferBytes);
		};

		fnWriteAndReadBuffer(firstBuffer, 0);
		fnWriteAndReadBuffer(secondBuffer, 1);

		// A full alias acquire of the first texture, which may be placed over the buffers
		commands->IssueBarriers(CreateAliasAcquire(firstTexture.Texture, firstTexture.Acquire, transferWrite));
		commands->CopyBufferToTexture(uploads[2], firstTexture.Texture, 0, 0, 0);
		commands->IssueBarriers(GpuTextureBarrier(firstTexture.Texture, transferWrite, transferRead));
		commands->CopyTextureToBuffer(firstTexture.Texture, readbacks[2], 0, 0);

		// A split alias acquire of the second texture, with unrelated work between the halves
		const GpuTextureBarrier splitAcquire = CreateAliasAcquire(secondTexture.Texture, secondTexture.Acquire, transferWrite);
		const TShared<GpuSplitBarrier> split = device->CreateSplitBarrier();
		commands->ReleaseBarriers(splitAcquire, split);
		commands->CopyBufferToBuffer(uploads[3], unrelated, 0, 0, kBufferBytes);
		commands->AcquireBarriers(splitAcquire, split);
		commands->CopyBufferToTexture(uploads[3], secondTexture.Texture, 0, 0, 0);
		commands->IssueBarriers(GpuTextureBarrier(secondTexture.Texture, transferWrite, transferRead));
		commands->CopyTextureToBuffer(secondTexture.Texture, readbacks[3], 0, 0);

		fnIssueReadbackBarriers(*commands, transferWrite, hostRead);
		context->SubmitCommandBuffer(commands, GpuQueueMask::kNone);
		allocator.EndScope();
		device->WaitUntilIdle();

		fnCheckReadback(readbacks[0], false, 1 << 24, false, "Full alias acquire of a buffer");
		fnCheckReadback(readbacks[1], false, 2 << 24, false, "Full alias acquire of a buffer over another buffer");
		fnCheckReadback(readbacks[2], true, 3 << 24, false, "Full alias acquire of a texture");
		fnCheckReadback(readbacks[3], true, 4 << 24, false, "Split alias acquire of a texture over another texture");

		// Aliasing keeps the peak memory use of the scope below the total size of its allocations
		const GpuTransientStatistics statistics = allocator.GetStatistics();
		B3D_TEST_ASSERT(statistics.PlacementCount == 4)
		if(isBufferAliased)
			B3D_TEST_ASSERT(statistics.LastScope.PeakUsed < statistics.LastScope.RequestedBytes)

		device->EndFrame();

		// Resources bound before they are placed, and then recreated at other memory by the placement, are written by a dispatch
		if(pipeline != nullptr)
		{
			// The first resources come out of the cache again
			const TShared<render::GpuBuffer> movedBuffer = allocator.GetOrCreateBuffer(bufferInformation);
			const TShared<render::Texture> movedTexture = allocator.GetOrCreateTexture(textureInformation);
			B3D_TEST_ASSERT(movedBuffer != nullptr && movedTexture != nullptr)
			if(movedBuffer == nullptr || movedTexture == nullptr)
				return;

			B3D_TEST_ASSERT(!isBufferAliased || movedBuffer == firstBuffer.Buffer)
			B3D_TEST_ASSERT(!isTextureAliased || movedTexture == firstTexture.Texture)

			const TShared<render::GpuParameterSet> parameters = context->GetParameterSetPool().Create(pipeline->GetParameterLayout()->GetSet(0), 0);
			parameters->SetStorageBuffer("OutputBuffer", movedBuffer);
			parameters->SetStorageTexture("OutputTexture", movedTexture, TextureSurface());

			// The second resources take the memory the first ones were cached at, so the first ones move
			GpuTransientScope& movedScope = allocator.BeginScope(timeline);
			const GpuTransientBuffer bufferBlocker = movedScope.AllocateBuffer(bufferInformation, 0);
			const GpuTransientTexture textureBlocker = movedScope.AllocateTexture(textureInformation, 0);
			const GpuTransientPlacement bufferPlacement = movedScope.PlaceBuffer(*movedBuffer, 0);
			const GpuTransientPlacement texturePlacement = movedScope.PlaceTexture(*movedTexture, 0);
			B3D_TEST_ASSERT(bufferPlacement.Recreated == isBufferAliased)
			B3D_TEST_ASSERT(texturePlacement.Recreated == isTextureAliased)

			if(bufferBlocker.Buffer != nullptr)
				movedScope.Release(*bufferBlocker.Buffer, noUses);

			if(textureBlocker.Texture != nullptr)
				movedScope.Release(*textureBlocker.Texture, noUses);

			GpuAccessScope dispatchAccess;
			dispatchAccess.Add(GpuStageFlag::ComputeShaderNonUniform, readWrite);
			dispatchAccess.Add(GpuStageFlag::Transfer, GpuAccessFlag::Read);
			const GpuTransientLastUse dispatchLastUse(0, dispatchAccess);
			movedScope.Release(*movedBuffer, TArrayView<const GpuTransientLastUse>(&dispatchLastUse, 1));
			movedScope.Release(*movedTexture, TArrayView<const GpuTransientLastUse>(&dispatchLastUse, 1));

			const GpuBufferBarrier bufferAcquire = CreateAliasAcquire(movedBuffer, bufferPlacement.Acquire, computeReadWrite);
			const GpuTextureBarrier textureAcquire = CreateAliasAcquire(movedTexture, texturePlacement.Acquire, computeReadWrite);

			const TShared<GpuCommandBuffer> dispatchCommands = pool->Create(GpuCommandBufferCreateInformation::Create("Transient dispatch after placement"));

#if B3D_BUILD_TYPE_DEVELOPMENT
			GpuBarrierValidator dispatchValidator;
			dispatchCommands->SetValidator(&dispatchValidator);
			dispatchValidator.DeclareAliasAcquire(*movedBuffer, bufferPlacement.Acquire);
			dispatchValidator.DeclareAliasAcquire(*movedTexture, texturePlacement.Acquire);
#endif

			fnIssueReadbackBarriers(*dispatchCommands, GpuAccessState(), transferWrite);
			dispatchCommands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(&bufferAcquire, 1), TArrayView<const GpuTextureBarrier>(&textureAcquire, 1)));
			dispatchCommands->SetGpuComputePipelineState(pipeline);
			dispatchCommands->SetGpuParameterSet(parameters);
			dispatchCommands->DispatchCompute(1, 1, 1);

			const GpuBufferBarrier bufferRead(movedBuffer, computeReadWrite, transferRead);
			const GpuTextureBarrier textureRead(movedTexture, computeReadWrite, transferRead);
			dispatchCommands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(&bufferRead, 1), TArrayView<const GpuTextureBarrier>(&textureRead, 1)));
			dispatchCommands->CopyBufferToBuffer(movedBuffer, readbacks[0], 0, 0, kBufferBytes);
			dispatchCommands->CopyTextureToBuffer(movedTexture, readbacks[2], 0, 0);
			fnIssueReadbackBarriers(*dispatchCommands, transferWrite, hostRead);
			context->SubmitCommandBuffer(dispatchCommands, GpuQueueMask::kNone);
			allocator.EndScope();
			device->WaitUntilIdle();

			fnCheckReadback(readbacks[0], false, kDispatchPattern, true, "Dispatch to a buffer recreated after it was bound");
			fnCheckReadback(readbacks[2], true, kDispatchPattern, true, "Dispatch to a texture recreated after it was bound");

			if(isBufferAliased && isTextureAliased)
				B3D_TEST_ASSERT(allocator.GetStatistics().Relocations == 2)

			device->EndFrame();
		}
	}, "GpuBackendTestSuite::TestTransientAliasing", true);
}
