//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DGpuRayTracingTestSuite.h"
#include "Utility/B3DGpuBarrierTestUtility.h"
#include "Utility/B3DUnitTestGpuPipelines.h"
#include "CoreObject/B3DRenderThread.h"
#include "FrameGraph/B3DFrameGraph.h"
#include "Mesh/B3DMesh.h"
#include "Mesh/B3DMeshData.h"
#include "RayTracing/B3DRayTracingGeometry.h"
#include "RayTracing/B3DRayTracingManager.h"
#include "RayTracing/B3DRayTracingScene.h"
#include "Renderer/B3DRenderer.h"
#include "Renderer/B3DRendererMeshData.h"
#include "GpuBackend/B3DVertexData.h"
#include "GpuBackend/B3DVertexDescription.h"
#include "Math/B3DVector2.h"
#include "Math/B3DVector4.h"
#include "GpuBackend/B3DGpuAccelerationStructure.h"
#include "GpuBackend/B3DGpuBackend.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "GpuBackend/B3DGpuBarriers.h"
#include "GpuBackend/B3DGpuBarrierValidator.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/B3DGpuCommandBuffer.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuTransferQueue.h"
#include "GpuBackend/B3DGpuDeviceCapabilities.h"
#include "GpuBackend/B3DGpuParameterSet.h"
#include "GpuBackend/B3DGpuParameterSetPool.h"
#include "GpuBackend/B3DGpuPipelineParameterLayout.h"
#include "GpuBackend/B3DGpuPipelineState.h"
#include "GpuBackend/B3DGpuProgram.h"
#include "GpuBackend/B3DGpuQueries.h"
#include "GpuBackend/B3DGpuShaderBindingTable.h"
#include "GpuBackend/B3DGpuWorkContext.h"
#include "Material/B3DShaderReflection.h"
#include "Math/B3DMatrix4.h"
#include "Math/B3DQuaternion.h"
#include "Math/B3DVector3.h"

using namespace b3d;
using namespace b3d::render;

GpuRayTracingTestSuite::GpuRayTracingTestSuite()
	: TestSuite("GpuRayTracingTestSuite")
{
	B3D_ADD_TEST(GpuRayTracingTestSuite::TestAccelerationStructureCreation)
	B3D_ADD_TEST(GpuRayTracingTestSuite::TestAccelerationStructureQueries)
	B3D_ADD_TEST(GpuRayTracingTestSuite::TestInlineRayTracing)
	B3D_ADD_TEST(GpuRayTracingTestSuite::TestGpuWrittenInstances)
	B3D_ADD_TEST(GpuRayTracingTestSuite::TestRayTracingPipelineCreation)
	B3D_ADD_TEST(GpuRayTracingTestSuite::TestRayTracingPipelineRecords)
	B3D_ADD_TEST(GpuRayTracingTestSuite::TestFrameGraph)
	B3D_ADD_TEST(GpuRayTracingTestSuite::TestAccelerationStructureRefits)
	B3D_ADD_TEST(GpuRayTracingTestSuite::TestAccelerationStructureCopies)
	B3D_ADD_TEST(GpuRayTracingTestSuite::TestRayTracingGeometry)
}

void GpuRayTracingTestSuite::TestAccelerationStructureCreation()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	static constexpr u32 kSize = 4096;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	const GpuBufferFlags inputFlags = GpuBufferFlag::AccelerationStructureInput;

	if(!device->GetCapabilities().HasCapability(RSC_ACCELERATION_STRUCTURES))
	{
		GetRenderThread().PostCommand([this, &device]()
		{
			LoggingScope logs(*this);
			logs.ExpectError("Cannot create acceleration structure 'BottomLevel', the GPU device doesn't support acceleration structures.");
			B3D_TEST_ASSERT(device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(GpuAccelerationStructureType::BottomLevel, kSize,
				GpuAccelerationStructureFlag::None, "BottomLevel")) == nullptr)
		}, "GpuRayTracingTestSuite::TestAccelerationStructureCreation", true);

		{
			LoggingScope logs(*this);
			logs.ExpectError("Cannot create an acceleration structure input buffer, the GPU device doesn't support acceleration structures.");
			B3D_TEST_ASSERT(device->CreateGpuBuffer(GpuBufferCreateInformation::CreateVertex(12, 3, inputFlags)) == nullptr)
		}

		return;
	}

	// Builds read vertex, index and structured storage buffers only
	{
		LoggingScope logs(*this);
		logs.ExpectError("An acceleration structure input buffer must be a vertex, index or structured storage buffer.");
		B3D_TEST_ASSERT(device->CreateGpuBuffer(GpuBufferCreateInformation::CreateSimpleStorage(BF_32X4F, 4, inputFlags)) == nullptr)
	}

	{
		LoggingScope logs(*this);
		logs.ExpectError("An acceleration structure input buffer must be a vertex, index or structured storage buffer.");
		GpuBufferCreateInformation uniformInformation = GpuBufferCreateInformation::CreateUniform(64);
		uniformInformation.Flags = GpuBufferFlag::AccelerationStructureInput;
		B3D_TEST_ASSERT(device->CreateGpuBuffer(uniformInformation) == nullptr)
	}

	GetRenderThread().PostCommand([this, &device, inputFlags]()
	{
		{
			LoggingScope logs(*this);
			logs.ExpectError("Acceleration structure 'Empty' must have a size.");
			B3D_TEST_ASSERT(device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(GpuAccelerationStructureType::BottomLevel, 0,
				GpuAccelerationStructureFlag::None, "Empty")) == nullptr)
		}

		{
			LoggingScope logs(*this);
			logs.ExpectError("Acceleration structure 'BindlessBottomLevel' is bindless, which only a top level structure can be.");
			B3D_TEST_ASSERT(device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(GpuAccelerationStructureType::BottomLevel, kSize,
				GpuAccelerationStructureFlag::Bindless, "BindlessBottomLevel")) == nullptr)
		}

		// A bindless top level structure takes a heap slot on devices that support them
		{
			const GpuAccelerationStructureCreateInformation bindlessInformation(GpuAccelerationStructureType::TopLevel, kSize, GpuAccelerationStructureFlag::Bindless,
				"BindlessTopLevel");
			if(device->GetCapabilities().RayTracing.SupportsBindlessAccelerationStructures)
			{
				const TShared<GpuAccelerationStructure> bindlessTopLevel = device->CreateGpuAccelerationStructure(bindlessInformation);
				B3D_TEST_ASSERT(bindlessTopLevel != nullptr && bindlessTopLevel->GetBindlessIndex() != kGpuBindlessInvalidIndex)
				B3D_TEST_ASSERT(bindlessTopLevel == nullptr || bindlessTopLevel->GetFlags() == GpuAccelerationStructureFlag::Bindless)
			}
			else
			{
				LoggingScope logs(*this);
				logs.ExpectError("Cannot create bindless acceleration structure 'BindlessTopLevel', the GPU device doesn't support them.");
				B3D_TEST_ASSERT(device->CreateGpuAccelerationStructure(bindlessInformation) == nullptr)
			}
		}

		// Build inputs: geometry in vertex and index buffers, instances in a structured buffer the CPU or a shader writes
		const TShared<render::GpuBuffer> inputVertices = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateVertex(12, 3, inputFlags));
		const TShared<render::GpuBuffer> inputIndices = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateIndex(IT_16BIT, 3, inputFlags));
		const TShared<render::GpuBuffer> inputInstances = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(64, 4, inputFlags | GpuBufferFlag::GpuWrite));
		const TShared<render::GpuBuffer> mappedInstances = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(64, 4, GpuBufferFlag::AccelerationStructureInput, GpuBufferMemory::Mapped));
		B3D_TEST_ASSERT(inputVertices != nullptr && inputIndices != nullptr && inputInstances != nullptr && mappedInstances != nullptr)
		B3D_TEST_ASSERT(inputVertices == nullptr || inputVertices->GetInformation().Flags.IsSet(GpuBufferFlag::AccelerationStructureInput))

		const TShared<GpuAccelerationStructure> bottomLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(GpuAccelerationStructureType::BottomLevel,
			kSize, GpuAccelerationStructureFlag::None, "BottomLevel"));
		const TShared<GpuAccelerationStructure> topLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(GpuAccelerationStructureType::TopLevel,
			kSize, GpuAccelerationStructureFlag::None, "TopLevel"));
		B3D_TEST_ASSERT(bottomLevel != nullptr && topLevel != nullptr)
		if(bottomLevel == nullptr || topLevel == nullptr || inputVertices == nullptr)
			return;

		inputVertices->SetName("InputVertices");

		B3D_TEST_ASSERT(bottomLevel->GetType() == GpuAccelerationStructureType::BottomLevel && topLevel->GetType() == GpuAccelerationStructureType::TopLevel)
		B3D_TEST_ASSERT(bottomLevel->GetSize() == kSize && topLevel->GetSize() == kSize)
		B3D_TEST_ASSERT(bottomLevel->GetName() == "BottomLevel" && bottomLevel->GetFlags() == GpuAccelerationStructureFlag::None)
		B3D_TEST_ASSERT(bottomLevel->GetBindlessIndex() == kGpuBindlessInvalidIndex && bottomLevel->GetGpuResource() != nullptr)

		// The structure rests readable where rays are traced against it and where builds read it, and nowhere else
		const GpuAccessState restingState = GpuBackendUtility::GetRestingState(*bottomLevel, GQT_GRAPHICS);
		B3D_TEST_ASSERT(restingState.Access == GpuAccessFlag::Read)
		B3D_TEST_ASSERT(restingState.Stages == (GpuBackendUtility::GetAccelerationStructureStageFlags() & GpuBackendUtility::GetQueueStageFlags(GQT_GRAPHICS)))
		B3D_TEST_ASSERT(restingState.Stages.IsSet(GpuStageFlag::AccelerationStructureBuild) && restingState.Stages.IsSet(GpuStageFlag::ComputeShaderAccelerationStructure))
		B3D_TEST_ASSERT(!restingState.Stages.IsSetAny(GpuStageFlag::Transfer | GpuStageFlag::Host | GpuStageFlag::VertexInputAttributes | GpuStageFlag::ComputeShaderUniform |
			GpuStageFlag::ComputeShaderNonUniform | GpuStageFlag::AccelerationStructureBuildInput))

		// Buffers rest readable as build inputs, but not where rays are traced
		const GpuAccessState inputRestingState = GpuBackendUtility::GetRestingState(*inputVertices, GQT_GRAPHICS);
		B3D_TEST_ASSERT(inputRestingState.Stages.IsSet(GpuStageFlag::AccelerationStructureBuildInput))
		B3D_TEST_ASSERT(!inputRestingState.Stages.IsSetAny(GpuStageFlag::AllShaderAccelerationStructure | GpuStageFlag::AccelerationStructureBuild))

		// A build writes the structure, and returns it to rest
		const GpuAccessState buildWrite(GpuStageFlag::AccelerationStructureBuild, GpuAccessFlag::Write);
		const GpuAccelerationStructureBarrier buildBarrier(bottomLevel, restingState, buildWrite);
		const GpuAccelerationStructureBarrier restBarrier(bottomLevel, buildWrite, restingState);

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<render::GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
		const TShared<render::GpuCommandBuffer> commands = pool->Create(render::GpuCommandBufferCreateInformation::Create("Acceleration structure barriers"));

		commands->IssueBarriers(buildBarrier);
		commands->IssueBarriers(restBarrier);
		context->SubmitCommandBuffer(commands);
		device->WaitUntilIdle();

#if B3D_BUILD_TYPE_DEVELOPMENT
		{
			GpuBarrierValidator validator;
			validator.BeginCommandBuffer(GQT_GRAPHICS);

			validator.ValidateBarriers(GpuBarriers(buildBarrier), GpuBarrierPhase::Full, nullptr);
			validator.ValidateAccelerationStructureAccess(*bottomLevel, GpuStageFlag::AccelerationStructureBuild, GpuAccessFlag::Write);
			validator.ValidateBarriers(GpuBarriers(restBarrier), GpuBarrierPhase::Full, nullptr);
			validator.ValidateAccelerationStructureAccess(*bottomLevel, GpuStageFlag::ComputeShaderAccelerationStructure, GpuAccessFlag::Read);
		}

		{
			LoggingScope logs(*this);
			logs.ExpectError("Only an acceleration structure can be accessed by rays traced against it. Buffer: 'InputVertices'.");

			GpuBarrierValidator validator;
			validator.BeginCommandBuffer(GQT_GRAPHICS);
			validator.ValidateBufferAccess(*inputVertices, GpuStageFlag::RayTracingShaderAccelerationStructure, GpuAccessFlag::Read);
		}

		const String stageError = "An acceleration structure can only be accessed by rays traced against it, and by acceleration structure builds, copies and queries.";
		{
			LoggingScope logs(*this);
			logs.ExpectError(stageError + " Acceleration structure: 'TopLevel'.");

			GpuBarrierValidator validator;
			validator.BeginCommandBuffer(GQT_GRAPHICS);
			validator.ValidateAccelerationStructureAccess(*topLevel, GpuStageFlag::Transfer, GpuAccessFlag::Read);
		}

		{
			LoggingScope logs(*this);
			logs.ExpectError(stageError + " Acceleration structure: 'TopLevel'.");

			const GpuAccelerationStructureBarrier copyBarrier(topLevel, restingState, GpuAccessState(GpuStageFlag::Transfer, GpuAccessFlag::Write));

			GpuBarrierValidator validator;
			validator.BeginCommandBuffer(GQT_GRAPHICS);
			validator.ValidateBarriers(GpuBarriers(copyBarrier), GpuBarrierPhase::Full, nullptr);
		}
#endif
	}, "GpuRayTracingTestSuite::TestAccelerationStructureCreation", true);
}

namespace
{
	/** Ray traced by the InlineRayTracing test shader, in the layout of its TestRay structure. */
	struct TestRay
	{
		TestRay() = default;

		/**
		 * @param	origin				Origin of the ray.
		 * @param	direction			Direction of the ray.
		 * @param	flags				Ray flags (RAY_FLAG_* values).
		 * @param	mask				Instance mask.
		 * @param	mode				0 to trace the closest hit, 1 any hit, 2 the closest hit with callbacks that reject every candidate.
		 * @param	maximumDistance		Distance past which hits are ignored.
		 */
		TestRay(const Vector3& origin, const Vector3& direction, u32 flags = 0, u32 mask = 0xFF, u32 mode = 0, float maximumDistance = 100.0f)
			: Origin(origin), Direction(direction), MaximumDistance(maximumDistance), Flags(flags), Mask(mask), Mode(mode)
		{ }

		Vector3 Origin = Vector3::kZero;
		float MinimumDistance = 0.0f;
		Vector3 Direction = Vector3::kZero;
		float MaximumDistance = 0.0f;
		u32 Flags = 0;
		u32 Mask = 0;
		u32 Mode = 0;
		u32 Padding = 0;
	};

	static_assert(sizeof(TestRay) == 48, "TestRay must match the layout of the shader's structure.");

	/** What the InlineRayTracing test shader reports for one ray, in the layout of its TestHit structure. */
	struct TestHit
	{
		float IsHit;
		float Distance;
		float Barycentrics[2];
		u32 InstanceIndex;
		u32 InstanceId;
		u32 GeometryIndex;
		u32 PrimitiveIndex;
		u32 FrontFace;
		u32 CallbackCount;
		u32 Padding[2];
	};

	static_assert(sizeof(TestHit) == 48, "TestHit must match the layout of the shader's structure.");

	/** What a TestRay is expected to hit. */
	struct ExpectedHit
	{
		/** A miss, after @p callbackCount any-hit callbacks. */
		explicit ExpectedHit(u32 callbackCount = 0)
			: CallbackCount(callbackCount)
		{ }

		/**
		 * @param	distance		Distance to the hit.
		 * @param	barycentricX	Weight of the triangle's second vertex.
		 * @param	barycentricY	Weight of the triangle's third vertex.
		 * @param	instanceIndex	Position of the instance in the top level structure.
		 * @param	instanceId		Id of the instance.
		 * @param	geometryIndex	Position of the geometry in the bottom level structure.
		 * @param	primitiveIndex	Triangle within the geometry.
		 * @param	frontFace		True if the ray hits the front face.
		 * @param	callbackCount	Number of any-hit callbacks.
		 */
		ExpectedHit(float distance, float barycentricX, float barycentricY, u32 instanceIndex, u32 instanceId, u32 geometryIndex, u32 primitiveIndex, bool frontFace,
			u32 callbackCount = 0)
			: IsHit(true), Distance(distance), BarycentricX(barycentricX), BarycentricY(barycentricY), InstanceIndex(instanceIndex), InstanceId(instanceId),
			GeometryIndex(geometryIndex), PrimitiveIndex(primitiveIndex), FrontFace(frontFace), CallbackCount(callbackCount)
		{ }

		bool IsHit = false;
		float Distance = 0.0f;
		float BarycentricX = 0.0f;
		float BarycentricY = 0.0f;
		u32 InstanceIndex = 0;
		u32 InstanceId = 0;
		u32 GeometryIndex = 0;
		u32 PrimitiveIndex = 0;
		bool FrontFace = false;
		u32 CallbackCount = 0;
	};

	/** Rounds @p value up to a multiple of @p alignment. */
	u32 AlignUp(u32 value, u32 alignment)
	{
		return (value + alignment - 1) / alignment * alignment;
	}
} // namespace

void GpuRayTracingTestSuite::TestAccelerationStructureQueries()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	GetRenderThread().PostCommand([this, &device]()
	{
		const GpuBufferFlags inputFlags = GpuBufferFlag::AccelerationStructureInput;
		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<render::GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
		const TShared<render::GpuCommandBuffer> commands = pool->Create(render::GpuCommandBufferCreateInformation::Create("Acceleration structure queries"));

		if(!device->GetCapabilities().HasCapability(RSC_ACCELERATION_STRUCTURES))
		{
			{
				LoggingScope logs(*this);
				logs.ExpectError("Cannot query acceleration structure sizes, the GPU device doesn't support acceleration structures.");

				GpuAccelerationStructureSizes sizes(1, 1);
				B3D_TEST_ASSERT(!device->GetAccelerationStructureSizes(GpuAccelerationStructureInputs(TShared<render::GpuBuffer>(), 0), sizes))
				B3D_TEST_ASSERT(sizes.AccelerationStructureSize == 0 && sizes.BuildScratchSize == 0)
			}

			{
				LoggingScope logs(*this);
				logs.ExpectError("Cannot write ray tracing instances, the GPU device doesn't support acceleration structures.");

				u8 instanceData[128] = {};
				B3D_TEST_ASSERT(!device->WriteRayTracingInstances(TArrayView<const GpuRayTracingInstance>(), instanceData))
			}

			{
				LoggingScope logs(*this);
				logs.ExpectError("Cannot write acceleration structure references, the GPU device doesn't support acceleration structures.");

				u64 reference = 0;
				B3D_TEST_ASSERT(!device->WriteAccelerationStructureReferences(TArrayView<const GpuAccelerationStructure* const>(), &reference))
			}

			{
				LoggingScope logs(*this);
				logs.ExpectError("Cannot record acceleration structure builds, the GPU device doesn't support acceleration structures.");
				B3D_TEST_ASSERT(!commands->BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>()))
			}

			context->SubmitCommandBuffer(commands);
			device->WaitUntilIdle();
			return;
		}

		const GpuRayTracingCapabilities& rayTracing = device->GetCapabilities().RayTracing;
		B3D_TEST_ASSERT(rayTracing.InstanceSize > 0 && rayTracing.ScratchOffsetAlignment > 0)

		const TShared<render::GpuBuffer> vertices = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateVertex(12, 6, inputFlags, GpuBufferMemory::Mapped));
		const TShared<render::GpuBuffer> instances = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(rayTracing.InstanceSize, 2, inputFlags, GpuBufferMemory::Mapped));
		B3D_TEST_ASSERT(vertices != nullptr && instances != nullptr)
		if(vertices == nullptr || instances == nullptr)
			return;

		vertices->SetName("Vertices");

		const GpuRayTracingGeometry triangles(vertices, 12, 6);
		const GpuAccelerationStructureInputs bottomLevelInputs(TArrayView<const GpuRayTracingGeometry>(&triangles, 1));
		const GpuAccelerationStructureInputs topLevelInputs(instances, 2);

		GpuAccelerationStructureSizes bottomLevelSizes;
		GpuAccelerationStructureSizes topLevelSizes;
		B3D_TEST_ASSERT(device->GetAccelerationStructureSizes(bottomLevelInputs, bottomLevelSizes))
		B3D_TEST_ASSERT(device->GetAccelerationStructureSizes(topLevelInputs, topLevelSizes))
		B3D_TEST_ASSERT(bottomLevelSizes.AccelerationStructureSize > 0 && bottomLevelSizes.BuildScratchSize > 0)
		B3D_TEST_ASSERT(topLevelSizes.AccelerationStructureSize > 0 && topLevelSizes.BuildScratchSize > 0)

		// A top level structure without instances is valid, and needs memory too
		GpuAccelerationStructureSizes emptySizes;
		B3D_TEST_ASSERT(device->GetAccelerationStructureSizes(GpuAccelerationStructureInputs(TShared<render::GpuBuffer>(), 0), emptySizes))
		B3D_TEST_ASSERT(emptySizes.AccelerationStructureSize > 0)

		const TShared<GpuAccelerationStructure> bottomLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::BottomLevel, bottomLevelSizes.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "BottomLevel"));
		B3D_TEST_ASSERT(bottomLevel != nullptr)
		if(bottomLevel == nullptr)
			return;

		B3D_TEST_ASSERT(bottomLevel->GetType() == GpuAccelerationStructureType::BottomLevel && bottomLevel->GetSize() == bottomLevelSizes.AccelerationStructureSize)
		B3D_TEST_ASSERT(bottomLevel->GetBindlessIndex() == kGpuBindlessInvalidIndex)

		// Instances are written in the layout of the device, one InstanceSize apart
		{
			const GpuRayTracingInstance instance(bottomLevel.get(), Matrix4::kIdentity, 5);
			Vector<u8> instanceData(rayTracing.InstanceSize * 2, 0xCD);
			const GpuRayTracingInstance instancePair[] = { instance, instance };
			B3D_TEST_ASSERT(device->WriteRayTracingInstances(TArrayView<const GpuRayTracingInstance>(instancePair, 2), instanceData.data()))

			B3D_TEST_ASSERT(std::memcmp(instanceData.data(), instanceData.data() + rayTracing.InstanceSize, rayTracing.InstanceSize) == 0)
		}

#if B3D_BUILD_TYPE_DEVELOPMENT
		{
			LoggingScope logs(*this);
			logs.ExpectError("An acceleration structure cannot prefer both a fast trace and a fast build.");

			const GpuAccelerationStructureInputs inputs(TArrayView<const GpuRayTracingGeometry>(&triangles, 1),
				GpuAccelerationStructureBuildFlag::PreferFastTrace | GpuAccelerationStructureBuildFlag::PreferFastBuild);
			GpuAccelerationStructureSizes sizes;
			B3D_TEST_ASSERT(!device->GetAccelerationStructureSizes(inputs, sizes) && sizes.AccelerationStructureSize == 0)
		}

		{
			const TShared<render::GpuBuffer> plainVertices = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateVertex(12, 3, GpuBufferFlag::None, GpuBufferMemory::Mapped));
			plainVertices->SetName("PlainVertices");

			LoggingScope logs(*this);
			logs.ExpectError("The vertex buffer 'PlainVertices' of an acceleration structure was not created with GpuBufferFlag::AccelerationStructureInput.");

			const GpuRayTracingGeometry geometry(plainVertices, 12, 3);
			GpuAccelerationStructureSizes sizes;
			B3D_TEST_ASSERT(!device->GetAccelerationStructureSizes(GpuAccelerationStructureInputs(TArrayView<const GpuRayTracingGeometry>(&geometry, 1)), sizes) && sizes.AccelerationStructureSize == 0)
		}

		{
			LoggingScope logs(*this);
			logs.ExpectError("Geometry 0 of an acceleration structure must have VET_FLOAT3 vertex positions.");

			GpuRayTracingGeometry geometry(vertices, 12, 6);
			geometry.VertexType = VET_FLOAT2;
			GpuAccelerationStructureSizes sizes;
			B3D_TEST_ASSERT(!device->GetAccelerationStructureSizes(GpuAccelerationStructureInputs(TArrayView<const GpuRayTracingGeometry>(&geometry, 1)), sizes) && sizes.AccelerationStructureSize == 0)
		}

		{
			LoggingScope logs(*this);
			logs.ExpectError("Geometry 0 of an acceleration structure has no index buffer, so its vertex count must be a multiple of 3.");

			const GpuRayTracingGeometry geometry(vertices, 12, 4);
			GpuAccelerationStructureSizes sizes;
			B3D_TEST_ASSERT(!device->GetAccelerationStructureSizes(GpuAccelerationStructureInputs(TArrayView<const GpuRayTracingGeometry>(&geometry, 1)), sizes) && sizes.AccelerationStructureSize == 0)
		}

		{
			LoggingScope logs(*this);
			logs.ExpectError("The vertices of geometry 0 of an acceleration structure end past the end of buffer 'Vertices'.");

			GpuRayTracingGeometry geometry(vertices, 12, 6);
			geometry.VertexOffset = 12;
			GpuAccelerationStructureSizes sizes;
			B3D_TEST_ASSERT(!device->GetAccelerationStructureSizes(GpuAccelerationStructureInputs(TArrayView<const GpuRayTracingGeometry>(&geometry, 1)), sizes) && sizes.AccelerationStructureSize == 0)
		}

		{
			LoggingScope logs(*this);
			logs.ExpectError(StringUtility::Format("A top level acceleration structure has instance offset 4, which must be a multiple of {0}.", rayTracing.InstanceSize));

			GpuAccelerationStructureInputs inputs(instances, 1);
			inputs.InstanceOffset = 4;
			GpuAccelerationStructureSizes sizes;
			B3D_TEST_ASSERT(!device->GetAccelerationStructureSizes(inputs, sizes) && sizes.AccelerationStructureSize == 0)
		}

		{
			LoggingScope logs(*this);
			logs.ExpectError("Ray tracing instance 0 cannot force its geometry to be both opaque and non-opaque.");

			GpuRayTracingInstance instance(bottomLevel.get(), Matrix4::kIdentity);
			instance.Flags = GpuRayTracingInstanceFlag::ForceOpaque | GpuRayTracingInstanceFlag::ForceNonOpaque;
			Vector<u8> instanceData(rayTracing.InstanceSize);
			B3D_TEST_ASSERT(!device->WriteRayTracingInstances(TArrayView<const GpuRayTracingInstance>(&instance, 1), instanceData.data()))
		}

		// An instance without a bottom level structure is empty
		{
			const GpuRayTracingInstance instance(nullptr, Matrix4::kIdentity);
			Vector<u8> instanceData(rayTracing.InstanceSize);
			B3D_TEST_ASSERT(device->WriteRayTracingInstances(TArrayView<const GpuRayTracingInstance>(&instance, 1), instanceData.data()))
		}

		// Builds are checked before anything is recorded
		const u32 scratchAlignment = rayTracing.ScratchOffsetAlignment;
		const u32 scratchSize = AlignUp(bottomLevelSizes.BuildScratchSize, scratchAlignment) * 2;
		const TShared<render::GpuBuffer> scratch = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, scratchSize / 4,
			GpuBufferFlag::GpuWrite));
		const TShared<GpuAccelerationStructure> topLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::TopLevel, topLevelSizes.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "TopLevel"));
		B3D_TEST_ASSERT(scratch != nullptr && topLevel != nullptr)
		if(scratch == nullptr || topLevel == nullptr)
			return;

		{
			LoggingScope logs(*this);
			logs.ExpectError("Build 0 builds acceleration structure 'TopLevel' from inputs of another level.");

			const GpuAccelerationStructureBuild build(bottomLevelInputs, topLevel, scratch);
			B3D_TEST_ASSERT(!commands->BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(&build, 1)))
		}

		if(scratchAlignment > 4)
		{
			LoggingScope logs(*this);
			logs.ExpectError(StringUtility::Format("The scratch offset 4 of build 0 must be a multiple of {0}.", scratchAlignment));

			const GpuAccelerationStructureBuild build(bottomLevelInputs, bottomLevel, scratch, 4);
			B3D_TEST_ASSERT(!commands->BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(&build, 1)))
		}

		{
			LoggingScope logs(*this);
			logs.ExpectError("The scratch buffer 'Vertices' of build 0 must be a structured storage buffer in GPU memory (GpuBufferMemory::Device), with GpuBufferFlag::GpuWrite.");

			const GpuAccelerationStructureBuild build(bottomLevelInputs, bottomLevel, vertices);
			B3D_TEST_ASSERT(!commands->BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(&build, 1)))
		}

		{
			LoggingScope logs(*this);
			logs.ExpectError("Builds 0 and 1 build the same acceleration structure.");

			const GpuAccelerationStructureBuild builds[] =
			{
				GpuAccelerationStructureBuild(bottomLevelInputs, bottomLevel, scratch),
				GpuAccelerationStructureBuild(bottomLevelInputs, bottomLevel, scratch, AlignUp(bottomLevelSizes.BuildScratchSize, scratchAlignment))
			};

			B3D_TEST_ASSERT(!commands->BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(builds, 2)))
		}

		{
			const TShared<GpuAccelerationStructure> otherBottomLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
				GpuAccelerationStructureType::BottomLevel, bottomLevelSizes.AccelerationStructureSize));

			LoggingScope logs(*this);
			logs.ExpectError("Builds 0 and 1 use overlapping scratch memory of buffer '" + scratch->GetName() + "'.");

			const GpuAccelerationStructureBuild builds[] =
			{
				GpuAccelerationStructureBuild(bottomLevelInputs, bottomLevel, scratch),
				GpuAccelerationStructureBuild(bottomLevelInputs, otherBottomLevel, scratch)
			};

			B3D_TEST_ASSERT(!commands->BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(builds, 2)))
		}

		// Needs the top level build's scratch memory to fit after the bottom level build's
		const u32 topLevelScratchOffset = AlignUp(bottomLevelSizes.BuildScratchSize, scratchAlignment);
		if(topLevelScratchOffset + topLevelSizes.BuildScratchSize <= scratch->GetTotalSize())
		{
			LoggingScope logs(*this);
			logs.ExpectError("Builds 0 and 1 build a top level acceleration structure and a bottom level structure it references. Build them in separate calls, with a barrier "
				"between them.");

			GpuAccelerationStructureBuild topLevelBuild(topLevelInputs, topLevel, scratch, topLevelScratchOffset);
			topLevelBuild.BottomLevels = TArrayView<const TShared<GpuAccelerationStructure>>(&bottomLevel, 1);

			const GpuAccelerationStructureBuild builds[] = { GpuAccelerationStructureBuild(bottomLevelInputs, bottomLevel, scratch), topLevelBuild };
			B3D_TEST_ASSERT(!commands->BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(builds, 2)))
		}

		{
			const TShared<GpuAccelerationStructure> smallBottomLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
				GpuAccelerationStructureType::BottomLevel, 256, GpuAccelerationStructureFlag::None, "Small"));

			if(bottomLevelSizes.AccelerationStructureSize > 256)
			{
				LoggingScope logs(*this);
				logs.ExpectError(StringUtility::Format("Build 0 needs {0} bytes, but acceleration structure 'Small' has 256.", bottomLevelSizes.AccelerationStructureSize));

				const GpuAccelerationStructureBuild build(bottomLevelInputs, smallBottomLevel, scratch);
				B3D_TEST_ASSERT(!commands->BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(&build, 1)))
			}
		}
#endif

		context->SubmitCommandBuffer(commands);
		device->WaitUntilIdle();
	}, "GpuRayTracingTestSuite::TestAccelerationStructureQueries", true);
}

void GpuRayTracingTestSuite::TestInlineRayTracing()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	const GpuDeviceCapabilities& capabilities = device->GetCapabilities();
	if(!capabilities.HasCapability(RSC_ACCELERATION_STRUCTURES) || !capabilities.HasCapability(RSC_RAY_QUERY))
		return;

	// Shaders are resources, which are created outside of the render thread
	const TShared<GpuComputePipelineState> pipeline = CreateTestInlineRayTracingPipeline(*device);
	B3D_TEST_ASSERT(pipeline != nullptr)
	if(pipeline == nullptr)
		return;

	TShared<GpuComputePipelineState> bindlessPipeline;
	if(capabilities.RayTracing.SupportsBindlessAccelerationStructures && device->GetBindlessHeaps() != nullptr)
	{
		bindlessPipeline = CreateTestInlineRayTracingBindlessPipeline(*device);
		B3D_TEST_ASSERT(bindlessPipeline != nullptr)
	}

	GetRenderThread().PostCommand([this, &device, &pipeline, &bindlessPipeline]()
	{
		const GpuRayTracingCapabilities& rayTracing = device->GetCapabilities().RayTracing;
		const GpuBufferFlags inputFlags = GpuBufferFlag::AccelerationStructureInput;

		// One triangle at Z = 5, three vertices 16 bytes apart, followed by a quad of two indexed triangles at Z = 6, four vertices 12 bytes
		// apart
		static constexpr u32 kTriangleVerticesSize = 3 * 16;
		const float vertexData[] =
		{
			0.0f, 0.0f, 5.0f, 0.0f,		1.0f, 0.0f, 5.0f, 0.0f,		0.0f, 1.0f, 5.0f, 0.0f,
			2.0f, 0.0f, 6.0f,		3.0f, 0.0f, 6.0f,		2.0f, 1.0f, 6.0f,		3.0f, 1.0f, 6.0f
		};

		const u16 indexData[] = { 0, 1, 2, 1, 3, 2 };

		const TShared<render::GpuBuffer> vertices = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateVertex(16, 6, inputFlags, GpuBufferMemory::Mapped));
		const TShared<render::GpuBuffer> indices = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateIndex(IT_16BIT, 6, inputFlags, GpuBufferMemory::Mapped));
		B3D_TEST_ASSERT(vertices != nullptr && indices != nullptr)
		if(vertices == nullptr || indices == nullptr)
			return;

		// The host writes are made visible by the submission
		{
			const render::GpuBufferMappedScope vertexMapping = vertices->Map(GpuMapOption::Write);
			const render::GpuBufferMappedScope indexMapping = indices->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(vertexMapping.IsValid() && indexMapping.IsValid())
			if(!vertexMapping.IsValid() || !indexMapping.IsValid())
				return;

			std::memcpy(vertexMapping.GetMappedMemory(), vertexData, sizeof(vertexData));
			std::memcpy(indexMapping.GetMappedMemory(), indexData, sizeof(indexData));
		}

		GpuRayTracingGeometry quad(vertices, 12, 4, indices, 6, IT_16BIT);
		quad.VertexOffset = kTriangleVerticesSize;
		const GpuRayTracingGeometry opaqueGeometries[] = { GpuRayTracingGeometry(vertices, 16, 3), quad };

		GpuRayTracingGeometry nonOpaqueTriangle(vertices, 16, 3);
		nonOpaqueTriangle.Flags = GpuRayTracingGeometryFlag::None;

		const GpuAccelerationStructureInputs opaqueInputs(TArrayView<const GpuRayTracingGeometry>(opaqueGeometries, 2), GpuAccelerationStructureBuildFlag::PreferFastTrace);
		const GpuAccelerationStructureInputs nonOpaqueInputs(TArrayView<const GpuRayTracingGeometry>(&nonOpaqueTriangle, 1));
		GpuAccelerationStructureSizes opaqueSizes;
		GpuAccelerationStructureSizes nonOpaqueSizes;
		B3D_TEST_ASSERT(device->GetAccelerationStructureSizes(opaqueInputs, opaqueSizes) && device->GetAccelerationStructureSizes(nonOpaqueInputs, nonOpaqueSizes))

		TShared<GpuAccelerationStructure> opaqueBottomLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::BottomLevel, opaqueSizes.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "OpaqueBottomLevel"));
		TShared<GpuAccelerationStructure> nonOpaqueBottomLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::BottomLevel, nonOpaqueSizes.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "NonOpaqueBottomLevel"));
		B3D_TEST_ASSERT(opaqueBottomLevel != nullptr && nonOpaqueBottomLevel != nullptr)
		if(opaqueBottomLevel == nullptr || nonOpaqueBottomLevel == nullptr)
			return;

		// Instances 10 units apart along Y, each with its own mask bit or flags. The last one is empty.
		const auto fnCreateInstance = [](const TShared<GpuAccelerationStructure>& bottomLevel, float offsetY, u32 instanceId, u32 mask, GpuRayTracingInstanceFlags flags)
		{
			GpuRayTracingInstance instance(bottomLevel.get(), Matrix4::Translation(Vector3(0.0f, offsetY, 0.0f)), instanceId);
			instance.Mask = (u8)mask;
			instance.Flags = flags;
			return instance;
		};

		static constexpr u32 kInstanceCount = 7;
		const GpuRayTracingInstance instanceDescriptions[kInstanceCount] =
		{
			fnCreateInstance(opaqueBottomLevel, 0.0f, 7, 0x01, GpuRayTracingInstanceFlag::None),
			fnCreateInstance(opaqueBottomLevel, 10.0f, 9, 0x02, GpuRayTracingInstanceFlag::FlipTriangleFacing),
			fnCreateInstance(opaqueBottomLevel, 20.0f, 11, 0x04, GpuRayTracingInstanceFlag::DisableTriangleCulling),
			fnCreateInstance(nonOpaqueBottomLevel, 30.0f, 13, 0x08, GpuRayTracingInstanceFlag::None),
			fnCreateInstance(nonOpaqueBottomLevel, 40.0f, 15, 0x08, GpuRayTracingInstanceFlag::ForceOpaque),
			fnCreateInstance(opaqueBottomLevel, 50.0f, 17, 0x08, GpuRayTracingInstanceFlag::ForceNonOpaque),
			fnCreateInstance(TShared<GpuAccelerationStructure>(), 60.0f, 19, 0xFF, GpuRayTracingInstanceFlag::None)
		};

		const TShared<render::GpuBuffer> instances = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(rayTracing.InstanceSize, kInstanceCount, inputFlags, GpuBufferMemory::Mapped));
		B3D_TEST_ASSERT(instances != nullptr)
		if(instances == nullptr)
			return;

		{
			const render::GpuBufferMappedScope mapping = instances->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			B3D_TEST_ASSERT(device->WriteRayTracingInstances(TArrayView<const GpuRayTracingInstance>(instanceDescriptions, kInstanceCount), mapping.GetMappedMemory()))
		}

		// The structure the rays trace against comes from the heap too where the device can put it there
		const GpuAccelerationStructureInputs topLevelInputs(instances, kInstanceCount);
		const GpuAccelerationStructureInputs emptyInputs(TShared<render::GpuBuffer>(), 0);
		GpuAccelerationStructureSizes topLevelSizes;
		GpuAccelerationStructureSizes emptySizes;
		B3D_TEST_ASSERT(device->GetAccelerationStructureSizes(topLevelInputs, topLevelSizes) && device->GetAccelerationStructureSizes(emptyInputs, emptySizes))

		const GpuAccelerationStructureFlags topLevelFlags = bindlessPipeline != nullptr ? GpuAccelerationStructureFlag::Bindless : GpuAccelerationStructureFlag::None;
		const TShared<GpuAccelerationStructure> topLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::TopLevel, topLevelSizes.AccelerationStructureSize, topLevelFlags, "TopLevel"));
		const TShared<GpuAccelerationStructure> emptyTopLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::TopLevel, emptySizes.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "EmptyTopLevel"));
		B3D_TEST_ASSERT(topLevel != nullptr && emptyTopLevel != nullptr)
		if(topLevel == nullptr || emptyTopLevel == nullptr)
			return;

		B3D_TEST_ASSERT(topLevel->GetType() == GpuAccelerationStructureType::TopLevel && topLevel->GetSize() == topLevelSizes.AccelerationStructureSize)
		B3D_TEST_ASSERT((topLevel->GetBindlessIndex() != kGpuBindlessInvalidIndex) == (bindlessPipeline != nullptr))

		// The builds of one call use separate ranges of one scratch buffer, which the next call reuses
		const u32 scratchAlignment = rayTracing.ScratchOffsetAlignment;
		const u32 nonOpaqueScratchOffset = AlignUp(opaqueSizes.BuildScratchSize, scratchAlignment);
		const u32 emptyScratchOffset = AlignUp(topLevelSizes.BuildScratchSize, scratchAlignment);
		const u32 scratchSize = std::max(nonOpaqueScratchOffset + nonOpaqueSizes.BuildScratchSize, emptyScratchOffset + emptySizes.BuildScratchSize);
		const TShared<render::GpuBuffer> scratch = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, AlignUp(scratchSize, 4) / 4,
			GpuBufferFlag::GpuWrite));
		B3D_TEST_ASSERT(scratch != nullptr)
		if(scratch == nullptr)
			return;

		const GpuAccessState buildWrite(GpuStageFlag::AccelerationStructureBuild, GpuAccessFlag::Write);
		const GpuAccessState scratchAccess(GpuStageFlag::AccelerationStructureBuild, GpuAccessFlag::Read | GpuAccessFlag::Write);
		const GpuAccessState bottomLevelRest = GpuBackendUtility::GetRestingState(*opaqueBottomLevel, GQT_GRAPHICS);
		const GpuAccessState topLevelRest = GpuBackendUtility::GetRestingState(*topLevel, GQT_GRAPHICS);
		const GpuAccessState scratchRest = GpuBackendUtility::GetRestingState(*scratch, GQT_GRAPHICS);

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<render::GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);

		{
			const TShared<render::GpuCommandBuffer> commands = pool->Create(render::GpuCommandBufferCreateInformation::Create("Acceleration structure builds"));

			const GpuAccelerationStructureBarrier bottomLevelBarriers[] =
			{
				GpuAccelerationStructureBarrier(opaqueBottomLevel, GpuAccessState(), buildWrite),
				GpuAccelerationStructureBarrier(nonOpaqueBottomLevel, GpuAccessState(), buildWrite)
			};

			const GpuBufferBarrier scratchBarrier(scratch, GpuAccessState(), scratchAccess);
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(&scratchBarrier, 1), {}, {},
				TArrayView<const GpuAccelerationStructureBarrier>(bottomLevelBarriers, 2)));

			const GpuAccelerationStructureBuild bottomLevelBuilds[] =
			{
				GpuAccelerationStructureBuild(opaqueInputs, opaqueBottomLevel, scratch),
				GpuAccelerationStructureBuild(nonOpaqueInputs, nonOpaqueBottomLevel, scratch, nonOpaqueScratchOffset)
			};

			B3D_TEST_ASSERT(commands->BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(bottomLevelBuilds, 2)))

			const GpuAccelerationStructureBarrier topLevelBarriers[] =
			{
				GpuAccelerationStructureBarrier(opaqueBottomLevel, buildWrite, bottomLevelRest),
				GpuAccelerationStructureBarrier(nonOpaqueBottomLevel, buildWrite, bottomLevelRest),
				GpuAccelerationStructureBarrier(topLevel, GpuAccessState(), buildWrite),
				GpuAccelerationStructureBarrier(emptyTopLevel, GpuAccessState(), buildWrite)
			};

			const GpuBufferBarrier scratchReuseBarrier(scratch, scratchAccess, scratchAccess);
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(&scratchReuseBarrier, 1), {}, {},
				TArrayView<const GpuAccelerationStructureBarrier>(topLevelBarriers, 4)));

			const TShared<GpuAccelerationStructure> bottomLevels[] = { opaqueBottomLevel, nonOpaqueBottomLevel };
			GpuAccelerationStructureBuild topLevelBuild(topLevelInputs, topLevel, scratch);
			topLevelBuild.BottomLevels = TArrayView<const TShared<GpuAccelerationStructure>>(bottomLevels, 2);

			const GpuAccelerationStructureBuild topLevelBuilds[] = { topLevelBuild, GpuAccelerationStructureBuild(emptyInputs, emptyTopLevel, scratch, emptyScratchOffset) };
			B3D_TEST_ASSERT(commands->BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(topLevelBuilds, 2)))

			const GpuAccelerationStructureBarrier restBarriers[] =
			{
				GpuAccelerationStructureBarrier(topLevel, buildWrite, topLevelRest),
				GpuAccelerationStructureBarrier(emptyTopLevel, buildWrite, topLevelRest)
			};

			const GpuBufferBarrier scratchRestBarrier(scratch, scratchAccess, scratchRest);
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(&scratchRestBarrier, 1), {}, {},
				TArrayView<const GpuAccelerationStructureBarrier>(restBarriers, 2)));
			context->SubmitCommandBuffer(commands);
			device->WaitUntilIdle();
		}

		// The top level structure keeps the bottom levels alive after everything else releases them
		opaqueBottomLevel = nullptr;
		nonOpaqueBottomLevel = nullptr;

		// A viewer at the origin looking along +Z sees the vertices of every triangle in clockwise order, since +X points to its left in the
		// right-handed world. Rasterization would show their front faces.
		static constexpr u32 kForceOpaque = 0x01;
		static constexpr u32 kCullBackFacingTriangles = 0x10;
		static constexpr u32 kCullFrontFacingTriangles = 0x20;
		const Vector3 forward(0.0f, 0.0f, 1.0f);
		const Vector3 backward(0.0f, 0.0f, -1.0f);

		const TestRay rays[] =
		{
			TestRay(Vector3(0.25f, 0.25f, 0.0f), forward),
			TestRay(Vector3(2.75f, 0.75f, 0.0f), forward),
			TestRay(Vector3(2.25f, 0.25f, 0.0f), forward),
			TestRay(Vector3(0.25f, 0.25f, 10.0f), backward),
			TestRay(Vector3(0.25f, 10.25f, 0.0f), forward),
			TestRay(Vector3(0.25f, 10.25f, 0.0f), forward, 0, 0x01),
			TestRay(Vector3(0.25f, 0.25f, 0.0f), forward, kCullBackFacingTriangles),
			TestRay(Vector3(0.25f, 0.25f, 0.0f), forward, kCullFrontFacingTriangles),
			TestRay(Vector3(0.25f, 10.25f, 0.0f), forward, kCullBackFacingTriangles),
			TestRay(Vector3(0.25f, 20.25f, 0.0f), forward, kCullFrontFacingTriangles),
			TestRay(Vector3(0.25f, 0.25f, 0.0f), forward, 0, 0xFF, 0, 4.0f),
			TestRay(Vector3(0.25f, 0.25f, 0.0f), forward, 0, 0xFF, 1),
			TestRay(Vector3(0.25f, 30.25f, 0.0f), forward, 0, 0x08, 2),
			TestRay(Vector3(0.25f, 30.25f, 0.0f), forward, 0, 0x08, 0),
			TestRay(Vector3(0.25f, 40.25f, 0.0f), forward, 0, 0x08, 2),
			TestRay(Vector3(0.25f, 50.25f, 0.0f), forward, 0, 0x08, 2),
			TestRay(Vector3(0.25f, 30.25f, 0.0f), forward, kForceOpaque, 0x08, 2),
			TestRay(Vector3(0.25f, 60.25f, 0.0f), forward)
		};

		const ExpectedHit expectedHits[] =
		{
			ExpectedHit(5.0f, 0.25f, 0.25f, 0, 7, 0, 0, true), // Closest hit on the triangle
			ExpectedHit(6.0f, 0.5f, 0.25f, 0, 7, 1, 1, true), // Second triangle of the indexed quad
			ExpectedHit(6.0f, 0.25f, 0.25f, 0, 7, 1, 0, true), // First triangle of the indexed quad
			ExpectedHit(5.0f, 0.25f, 0.25f, 0, 7, 0, 0, false), // Back face, seen from behind
			ExpectedHit(5.0f, 0.25f, 0.25f, 1, 9, 0, 0, false), // Translated instance with flipped facing
			ExpectedHit(), // Instance mask excludes the instance
			ExpectedHit(5.0f, 0.25f, 0.25f, 0, 7, 0, 0, true), // Culling back faces keeps the front face
			ExpectedHit(), // Culling front faces
			ExpectedHit(), // Culling back faces, which the flipped instance shows
			ExpectedHit(5.0f, 0.25f, 0.25f, 2, 11, 0, 0, true), // The instance disables culling
			ExpectedHit(), // The hit is past the maximum distance
			ExpectedHit(5.0f, 0.25f, 0.25f, 0, 7, 0, 0, true), // Any hit
			ExpectedHit(1), // The callback rejects the non-opaque triangle
			ExpectedHit(5.0f, 0.25f, 0.25f, 3, 13, 0, 0, true), // Without callbacks, non-opaque triangles are hits
			ExpectedHit(5.0f, 0.25f, 0.25f, 4, 15, 0, 0, true), // The instance forces the non-opaque triangle to be opaque
			ExpectedHit(1), // The instance forces the opaque triangle to be non-opaque, and the callback rejects it
			ExpectedHit(5.0f, 0.25f, 0.25f, 3, 13, 0, 0, true), // The ray forces the non-opaque triangle to be opaque
			ExpectedHit() // The instance is empty
		};

		static constexpr u32 kRayCount = sizeof(rays) / sizeof(rays[0]);
		static_assert(kRayCount == sizeof(expectedHits) / sizeof(expectedHits[0]), "Every ray needs an expected hit.");

		const TShared<render::GpuBuffer> rayBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(TestRay), kRayCount,
			GpuBufferFlag::None, GpuBufferMemory::Mapped));
		const TShared<render::GpuBuffer> hitBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(TestHit), kRayCount,
			GpuBufferFlag::GpuWrite));
		const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(kRayCount * sizeof(TestHit)));
		B3D_TEST_ASSERT(rayBuffer != nullptr && hitBuffer != nullptr && readback != nullptr)
		if(rayBuffer == nullptr || hitBuffer == nullptr || readback == nullptr)
			return;

		{
			const render::GpuBufferMappedScope mapping = rayBuffer->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			std::memcpy(mapping.GetMappedMemory(), rays, sizeof(rays));
		}

		const TShared<render::GpuParameterSet> parameterSet = context->GetParameterSetPool().Create(pipeline->GetParameterLayout()->GetSet(0), 0);
		B3D_TEST_ASSERT(parameterSet->SetAccelerationStructure("Scene", topLevel))
		parameterSet->SetStorageBuffer("Rays", rayBuffer);
		parameterSet->SetStorageBuffer("Hits", hitBuffer);

		const GpuAccessState computeWrite(GpuStageFlag::ComputeShaderNonUniform, GpuAccessFlag::Write);
		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);
		const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
		const GpuAccessState hostRead(GpuStageFlag::Host, GpuAccessFlag::Read);
		GpuAccessState hitBufferState;
		GpuAccessState readbackState;

		// Traces every ray and returns what the rays hit
		const auto fnTrace = [&](const char* name)
		{
			Vector<TestHit> hits(kRayCount);

			const TShared<render::GpuCommandBuffer> commands = pool->Create(render::GpuCommandBufferCreateInformation::Create(name));
			commands->IssueBarriers(GpuBufferBarrier(hitBuffer, hitBufferState, computeWrite));
			commands->SetGpuComputePipelineState(pipeline);
			commands->SetGpuParameterSet(parameterSet);
			commands->DispatchCompute(kRayCount);

			const GpuBufferBarrier copyBarriers[] = { GpuBufferBarrier(hitBuffer, computeWrite, transferRead), GpuBufferBarrier(readback, readbackState, transferWrite) };
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(copyBarriers, 2)));
			commands->CopyBufferToBuffer(hitBuffer, readback, 0, 0, kRayCount * sizeof(TestHit));
			commands->IssueBarriers(GpuBufferBarrier(readback, transferWrite, hostRead));
			context->SubmitCommandBuffer(commands);
			device->WaitUntilIdle();

			hitBufferState = transferRead;
			readbackState = hostRead;

			const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(mapping.IsValid())
				std::memcpy(hits.data(), mapping.GetMappedMemory(), kRayCount * sizeof(TestHit));

			return hits;
		};

		const Vector<TestHit> hits = fnTrace("Inline ray tracing");
		static constexpr float kTolerance = 1e-4f;
		for(u32 rayIndex = 0; rayIndex < kRayCount; rayIndex++)
		{
			const TestHit& actual = hits[rayIndex];
			const ExpectedHit& expected = expectedHits[rayIndex];

			const String message = StringUtility::Format("Ray {0}: hit {1}, distance {2}, barycentrics ({3}, {4}), instance {5} (id {6}), geometry {7}, primitive {8}, "
				"front face {9}, callbacks {10}.", rayIndex, actual.IsHit, actual.Distance, actual.Barycentrics[0], actual.Barycentrics[1], actual.InstanceIndex,
				actual.InstanceId, actual.GeometryIndex, actual.PrimitiveIndex, actual.FrontFace, actual.CallbackCount);

			B3D_TEST_ASSERT_MSG((actual.IsHit != 0.0f) == expected.IsHit, message)
			B3D_TEST_ASSERT_MSG(actual.CallbackCount == expected.CallbackCount, message)
			if(!expected.IsHit)
				continue;

			B3D_TEST_ASSERT_MSG(std::abs(actual.Distance - expected.Distance) < kTolerance, message)
			B3D_TEST_ASSERT_MSG(std::abs(actual.Barycentrics[0] - expected.BarycentricX) < kTolerance && std::abs(actual.Barycentrics[1] - expected.BarycentricY) < kTolerance, message)
			B3D_TEST_ASSERT_MSG(actual.InstanceIndex == expected.InstanceIndex && actual.InstanceId == expected.InstanceId, message)
			B3D_TEST_ASSERT_MSG(actual.GeometryIndex == expected.GeometryIndex && actual.PrimitiveIndex == expected.PrimitiveIndex, message)
			B3D_TEST_ASSERT_MSG((actual.FrontFace != 0) == expected.FrontFace, message)
		}

		// A top level structure without instances is never hit
		B3D_TEST_ASSERT(parameterSet->SetAccelerationStructure("Scene", emptyTopLevel))
		const Vector<TestHit> emptyHits = fnTrace("Inline ray tracing against an empty structure");
		for(u32 rayIndex = 0; rayIndex < kRayCount; rayIndex++)
			B3D_TEST_ASSERT_MSG(emptyHits[rayIndex].IsHit == 0.0f, StringUtility::Format("Ray {0} hit an empty structure.", rayIndex))

		if(bindlessPipeline == nullptr)
			return;

		// The top level structure taken from the heap
		const TShared<render::GpuBuffer> bindlessHit = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4 * sizeof(float), 1,
			GpuBufferFlag::GpuWrite));
		const TShared<render::GpuBuffer> bindlessReadback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(4 * sizeof(float)));
		B3D_TEST_ASSERT(bindlessHit != nullptr && bindlessReadback != nullptr)
		if(bindlessHit == nullptr || bindlessReadback == nullptr)
			return;

		const TShared<render::GpuParameterSet> bindlessParameterSet = context->GetParameterSetPool().Create(bindlessPipeline->GetParameterLayout()->GetSet(0), 0);
		bindlessParameterSet->SetStorageBuffer("Hit", bindlessHit);

		const u32 sceneIndex = topLevel->GetBindlessIndex();
		const TShared<render::GpuCommandBuffer> commands = pool->Create(render::GpuCommandBufferCreateInformation::Create("Inline ray tracing through the heap"));
		commands->IssueBarriers(GpuBufferBarrier(bindlessHit, GpuAccessState(), computeWrite));
		commands->SetGpuComputePipelineState(bindlessPipeline);
		commands->SetGpuParameterSet(bindlessParameterSet);
		commands->SetPushConstants(0, sizeof(sceneIndex), &sceneIndex);
		commands->DispatchCompute(1);

		const GpuBufferBarrier copyBarriers[] = { GpuBufferBarrier(bindlessHit, computeWrite, transferRead), GpuBufferBarrier(bindlessReadback, GpuAccessState(), transferWrite) };
		commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(copyBarriers, 2)));
		commands->CopyBufferToBuffer(bindlessHit, bindlessReadback, 0, 0, 4 * sizeof(float));
		commands->IssueBarriers(GpuBufferBarrier(bindlessReadback, transferWrite, hostRead));
		context->SubmitCommandBuffer(commands);
		device->WaitUntilIdle();

		const render::GpuBufferMappedScope mapping = bindlessReadback->Map(GpuMapOption::Read);
		B3D_TEST_ASSERT(mapping.IsValid())
		if(!mapping.IsValid())
			return;

		// Hit, distance, instance id and instance index of the ray that hits the instance with flipped facing
		const float* actual = static_cast<const float*>(mapping.GetMappedMemory());
		B3D_TEST_ASSERT_MSG(actual[0] == 1.0f && std::abs(actual[1] - 5.0f) < kTolerance && actual[2] == 9.0f && actual[3] == 1.0f,
			StringUtility::Format("Heap ray: hit {0}, distance {1}, instance id {2}, instance index {3}.", actual[0], actual[1], actual[2], actual[3]))
	}, "GpuRayTracingTestSuite::TestInlineRayTracing", true);
}

namespace
{
	/** Instance the RayTracingInstances test shader writes, in the layout of its InstanceSource structure. */
	struct TestInstanceSource
	{
		float TransformRows[3][4];
		u32 InstanceId;
		u32 HitGroupIndexOffset;
		u32 Mask;
		u32 Flags;
	};

	static_assert(sizeof(TestInstanceSource) == 64, "TestInstanceSource must match the layout of the shader's structure.");

	/** Set in TestInstanceSource::Flags to have the shader write the instance with WriteEmptyRayTracingInstance(). */
	constexpr u32 kWriteEmptyInstance = 0x80000000;
} // namespace

void GpuRayTracingTestSuite::TestGpuWrittenInstances()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	const GpuDeviceCapabilities& capabilities = device->GetCapabilities();
	if(!capabilities.HasCapability(RSC_ACCELERATION_STRUCTURES) || !capabilities.HasCapability(RSC_RAY_QUERY))
		return;

	// Shaders are resources, which are created outside of the render thread
	const TShared<GpuComputePipelineState> writePipeline = CreateTestRayTracingInstancesPipeline(*device);
	const TShared<GpuComputePipelineState> tracePipeline = CreateTestInlineRayTracingPipeline(*device);
	B3D_TEST_ASSERT(writePipeline != nullptr && tracePipeline != nullptr)
	if(writePipeline == nullptr || tracePipeline == nullptr)
		return;

	GetRenderThread().PostCommand([this, &device, &writePipeline, &tracePipeline]()
	{
		const GpuRayTracingCapabilities& rayTracing = device->GetCapabilities().RayTracing;
		const GpuBufferFlags inputFlags = GpuBufferFlag::AccelerationStructureInput;
		const u32 instanceSize = rayTracing.InstanceSize;

		// One opaque triangle at Z = 5
		const float vertexData[] = { 0.0f, 0.0f, 5.0f, 1.0f, 0.0f, 5.0f, 0.0f, 1.0f, 5.0f };
		const TShared<render::GpuBuffer> vertices = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateVertex(12, 3, inputFlags, GpuBufferMemory::Mapped));
		B3D_TEST_ASSERT(vertices != nullptr)
		if(vertices == nullptr)
			return;

		{
			const render::GpuBufferMappedScope mapping = vertices->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			std::memcpy(mapping.GetMappedMemory(), vertexData, sizeof(vertexData));
		}

		const GpuRayTracingGeometry triangle(vertices, 12, 3);
		const GpuAccelerationStructureInputs bottomLevelInputs(TArrayView<const GpuRayTracingGeometry>(&triangle, 1));
		GpuAccelerationStructureSizes bottomLevelSizes;
		B3D_TEST_ASSERT(device->GetAccelerationStructureSizes(bottomLevelInputs, bottomLevelSizes))

		const TShared<GpuAccelerationStructure> bottomLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::BottomLevel, bottomLevelSizes.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "BottomLevel"));
		B3D_TEST_ASSERT(bottomLevel != nullptr)
		if(bottomLevel == nullptr)
			return;

		// The instances, described for both writers. The first ones are traced, the rest are only compared.
		Vector<GpuRayTracingInstance> instances;
		Vector<TestInstanceSource> sources;
		const auto fnAddInstance = [&instances, &sources](const GpuAccelerationStructure* structure, const Matrix4& transform, u32 instanceId, u32 hitGroupIndexOffset,
			u32 mask, GpuRayTracingInstanceFlags flags)
		{
			GpuRayTracingInstance instance(structure, transform, instanceId);
			instance.HitGroupIndexOffset = hitGroupIndexOffset;
			instance.Mask = (u8)mask;
			instance.Flags = flags;
			instances.push_back(instance);

			TestInstanceSource source;
			for(u32 row = 0; row < 3; row++)
			{
				for(u32 column = 0; column < 4; column++)
					source.TransformRows[row][column] = transform[row][column];
			}

			source.InstanceId = instanceId;
			source.HitGroupIndexOffset = hitGroupIndexOffset;
			source.Mask = mask;
			source.Flags = (u32)flags;
			sources.push_back(source);
		};

		// Instances 10 units apart along Y
		const GpuAccelerationStructure* const structure = bottomLevel.get();
		fnAddInstance(structure, Matrix4::Translation(Vector3(0.0f, 0.0f, 0.0f)), 7, 0, 0x01, GpuRayTracingInstanceFlag::None);
		fnAddInstance(structure, Matrix4::Translation(Vector3(0.0f, 10.0f, 0.0f)), 9, 0, 0x02, GpuRayTracingInstanceFlag::FlipTriangleFacing);
		fnAddInstance(structure, Matrix4::Translation(Vector3(0.0f, 20.0f, 0.0f)), 11, 0, 0x04, GpuRayTracingInstanceFlag::DisableTriangleCulling);
		fnAddInstance(nullptr, Matrix4::Translation(Vector3(0.0f, 30.0f, 0.0f)), 13, 0, 0xFF, GpuRayTracingInstanceFlag::None);

		// What WriteEmptyRayTracingInstance() writes
		fnAddInstance(nullptr, Matrix4::kZero, 0, 0, 0x00, GpuRayTracingInstanceFlag::FlipTriangleFacing);
		sources.back().Flags = kWriteEmptyInstance;

		fnAddInstance(structure, Matrix4::Translation(Vector3(0.0f, 50.0f, 0.0f)), 17, 0, 0x08, GpuRayTracingInstanceFlag::ForceNonOpaque);
		fnAddInstance(structure, Matrix4::TRS(Vector3(0.0f, 60.0f, 0.0f), Quaternion::kIdentity, Vector3(2.0f, 2.0f, 1.0f)), 19, 0, 0xFF,
			GpuRayTracingInstanceFlag::None);

		static constexpr u32 kTracedInstanceCount = 7;

		// Every valid flag combination
		for(u32 flagBits = 0; flagBits < 16; flagBits++)
		{
			const GpuRayTracingInstanceFlags flags = (GpuRayTracingInstanceFlag)flagBits;
			if(flags.IsSet(GpuRayTracingInstanceFlag::ForceOpaque) && flags.IsSet(GpuRayTracingInstanceFlag::ForceNonOpaque))
				continue;

			fnAddInstance(structure, Matrix4::Translation(Vector3(0.0f, 0.0f, 100.0f + flagBits)), 100 + flagBits, flagBits, 0xFF, flags);
		}

		// The largest id and hit group offset, other masks, an empty instance with other fields set, and a rotated, scaled transform
		const Matrix4 transform = Matrix4::TRS(Vector3(1.5f, -2.25f, 3.0f), Quaternion(Vector3(0.6f, 0.0f, 0.8f), Radian(0.7f)), Vector3(0.5f, 2.0f, 3.0f));
		fnAddInstance(structure, transform, 0xFFFFFF, 0xFFFFFF, 0x5A, GpuRayTracingInstanceFlag::ForceOpaque);
		fnAddInstance(structure, transform, 0, 0, 0x00, GpuRayTracingInstanceFlag::None);
		fnAddInstance(nullptr, transform, 21, 3, 0x5A, GpuRayTracingInstanceFlag::DisableTriangleCulling | GpuRayTracingInstanceFlag::ForceOpaque);

		const u32 instanceCount = (u32)instances.size();

		// A null structure has the reference of no structure
		{
			const GpuAccelerationStructure* const structures[] = { structure, nullptr };
			u64 references[2] = { 0, ~0ull };
			B3D_TEST_ASSERT(device->WriteAccelerationStructureReferences(TArrayView<const GpuAccelerationStructure* const>(structures, 2), references))
			B3D_TEST_ASSERT(references[0] != 0 && references[1] == 0)
		}

		// Both writers write into buffers top level builds read
		const TShared<render::GpuBuffer> sourceBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(TestInstanceSource),
			instanceCount, GpuBufferFlag::None, GpuBufferMemory::Mapped));
		const TShared<render::GpuBuffer> referenceBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u64), instanceCount,
			GpuBufferFlag::None, GpuBufferMemory::Mapped));
		const TShared<render::GpuBuffer> gpuInstances = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(instanceSize, instanceCount,
			inputFlags | GpuBufferFlag::GpuWrite));
		const TShared<render::GpuBuffer> cpuInstances = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(instanceSize, instanceCount,
			inputFlags, GpuBufferMemory::Mapped));
		const TShared<render::GpuBuffer> instanceReadback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(instanceCount * instanceSize));
		B3D_TEST_ASSERT(sourceBuffer != nullptr && referenceBuffer != nullptr && gpuInstances != nullptr && cpuInstances != nullptr && instanceReadback != nullptr)
		if(sourceBuffer == nullptr || referenceBuffer == nullptr || gpuInstances == nullptr || cpuInstances == nullptr || instanceReadback == nullptr)
			return;

		Vector<const GpuAccelerationStructure*> structures(instanceCount);
		for(u32 instanceIndex = 0; instanceIndex < instanceCount; instanceIndex++)
			structures[instanceIndex] = instances[instanceIndex].BottomLevel;

		// The host writes are made visible by the submission
		{
			const render::GpuBufferMappedScope sourceMapping = sourceBuffer->Map(GpuMapOption::Write);
			const render::GpuBufferMappedScope referenceMapping = referenceBuffer->Map(GpuMapOption::Write);
			const render::GpuBufferMappedScope instanceMapping = cpuInstances->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(sourceMapping.IsValid() && referenceMapping.IsValid() && instanceMapping.IsValid())
			if(!sourceMapping.IsValid() || !referenceMapping.IsValid() || !instanceMapping.IsValid())
				return;

			std::memcpy(sourceMapping.GetMappedMemory(), sources.data(), instanceCount * sizeof(TestInstanceSource));
			B3D_TEST_ASSERT(device->WriteAccelerationStructureReferences(TArrayView<const GpuAccelerationStructure* const>(structures.data(), instanceCount),
				referenceMapping.GetMappedMemory()))
			B3D_TEST_ASSERT(device->WriteRayTracingInstances(TArrayView<const GpuRayTracingInstance>(instances.data(), instanceCount), instanceMapping.GetMappedMemory()))
		}

		Vector<u8> expectedInstances(instanceCount * instanceSize);
		B3D_TEST_ASSERT(device->WriteRayTracingInstances(TArrayView<const GpuRayTracingInstance>(instances.data(), instanceCount), expectedInstances.data()))

		// A top level structure of the traced instances from each writer
		const GpuAccelerationStructureInputs gpuInputs(gpuInstances, kTracedInstanceCount);
		const GpuAccelerationStructureInputs cpuInputs(cpuInstances, kTracedInstanceCount);
		GpuAccelerationStructureSizes topLevelSizes;
		B3D_TEST_ASSERT(device->GetAccelerationStructureSizes(gpuInputs, topLevelSizes))

		const TShared<GpuAccelerationStructure> gpuTopLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::TopLevel, topLevelSizes.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "GpuWrittenTopLevel"));
		const TShared<GpuAccelerationStructure> cpuTopLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::TopLevel, topLevelSizes.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "CpuWrittenTopLevel"));
		B3D_TEST_ASSERT(gpuTopLevel != nullptr && cpuTopLevel != nullptr)
		if(gpuTopLevel == nullptr || cpuTopLevel == nullptr)
			return;

#if B3D_BUILD_TYPE_DEVELOPMENT
		{
			LoggingScope logs(*this);
			logs.ExpectError("Acceleration structure 1 is a top level structure. Only references to bottom level structures can be written.");

			const GpuAccelerationStructure* const mixedStructures[] = { structure, gpuTopLevel.get() };
			u64 references[2] = {};
			B3D_TEST_ASSERT(!device->WriteAccelerationStructureReferences(TArrayView<const GpuAccelerationStructure* const>(mixedStructures, 2), references))
		}
#endif

		// The bottom level build and the two top level builds use ranges of one scratch buffer
		const u32 scratchAlignment = rayTracing.ScratchOffsetAlignment;
		const u32 cpuScratchOffset = AlignUp(topLevelSizes.BuildScratchSize, scratchAlignment);
		const u32 scratchSize = std::max(bottomLevelSizes.BuildScratchSize, cpuScratchOffset + topLevelSizes.BuildScratchSize);
		const TShared<render::GpuBuffer> scratch = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, AlignUp(scratchSize, 4) / 4,
			GpuBufferFlag::GpuWrite));
		B3D_TEST_ASSERT(scratch != nullptr)
		if(scratch == nullptr)
			return;

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<render::GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);

		const TShared<render::GpuParameterSet> writeParameterSet = context->GetParameterSetPool().Create(writePipeline->GetParameterLayout()->GetSet(0), 0);
		writeParameterSet->SetStorageBuffer("Sources", sourceBuffer);
		writeParameterSet->SetStorageBuffer("References", referenceBuffer);
		writeParameterSet->SetStorageBuffer("Instances", gpuInstances);

		const GpuAccessState buildWrite(GpuStageFlag::AccelerationStructureBuild, GpuAccessFlag::Write);
		const GpuAccessState scratchAccess(GpuStageFlag::AccelerationStructureBuild, GpuAccessFlag::Read | GpuAccessFlag::Write);
		const GpuAccessState buildInputRead(GpuStageFlag::AccelerationStructureBuildInput, GpuAccessFlag::Read);
		const GpuAccessState computeWrite(GpuStageFlag::ComputeShaderNonUniform, GpuAccessFlag::Write);
		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);
		const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
		const GpuAccessState hostRead(GpuStageFlag::Host, GpuAccessFlag::Read);
		const GpuAccessState bottomLevelRest = GpuBackendUtility::GetRestingState(*bottomLevel, GQT_GRAPHICS);
		const GpuAccessState topLevelRest = GpuBackendUtility::GetRestingState(*gpuTopLevel, GQT_GRAPHICS);
		const GpuAccessState scratchRest = GpuBackendUtility::GetRestingState(*scratch, GQT_GRAPHICS);

		{
			const TShared<render::GpuCommandBuffer> commands = pool->Create(render::GpuCommandBufferCreateInformation::Create("GPU-written instances"));

			const GpuBufferBarrier startBufferBarriers[] = { GpuBufferBarrier(scratch, GpuAccessState(), scratchAccess), GpuBufferBarrier(gpuInstances, GpuAccessState(), computeWrite) };
			const GpuAccelerationStructureBarrier startBarrier(bottomLevel, GpuAccessState(), buildWrite);
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(startBufferBarriers, 2), {}, {}, TArrayView<const GpuAccelerationStructureBarrier>(&startBarrier, 1)));

			const GpuAccelerationStructureBuild bottomLevelBuild(bottomLevelInputs, bottomLevel, scratch);
			B3D_TEST_ASSERT(commands->BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(&bottomLevelBuild, 1)))

			// The shader writes the instances while the bottom level structure builds
			commands->SetGpuComputePipelineState(writePipeline);
			commands->SetGpuParameterSet(writeParameterSet);
			commands->SetPushConstants(0, sizeof(instanceCount), &instanceCount);
			commands->DispatchCompute((instanceCount + 63) / 64);

			const GpuBufferBarrier topLevelBufferBarriers[] = { GpuBufferBarrier(scratch, scratchAccess, scratchAccess), GpuBufferBarrier(gpuInstances, computeWrite, buildInputRead) };
			const GpuAccelerationStructureBarrier topLevelBarriers[] =
			{
				GpuAccelerationStructureBarrier(bottomLevel, buildWrite, bottomLevelRest),
				GpuAccelerationStructureBarrier(gpuTopLevel, GpuAccessState(), buildWrite),
				GpuAccelerationStructureBarrier(cpuTopLevel, GpuAccessState(), buildWrite)
			};

			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(topLevelBufferBarriers, 2), {}, {},
				TArrayView<const GpuAccelerationStructureBarrier>(topLevelBarriers, 3)));

			GpuAccelerationStructureBuild topLevelBuilds[] =
			{
				GpuAccelerationStructureBuild(gpuInputs, gpuTopLevel, scratch),
				GpuAccelerationStructureBuild(cpuInputs, cpuTopLevel, scratch, cpuScratchOffset)
			};

			topLevelBuilds[0].BottomLevels = TArrayView<const TShared<GpuAccelerationStructure>>(&bottomLevel, 1);
			topLevelBuilds[1].BottomLevels = TArrayView<const TShared<GpuAccelerationStructure>>(&bottomLevel, 1);
			B3D_TEST_ASSERT(commands->BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(topLevelBuilds, 2)))

			const GpuBufferBarrier copyBarriers[] =
			{
				GpuBufferBarrier(scratch, scratchAccess, scratchRest),
				GpuBufferBarrier(gpuInstances, buildInputRead, transferRead),
				GpuBufferBarrier(instanceReadback, GpuAccessState(), transferWrite)
			};

			const GpuAccelerationStructureBarrier restBarriers[] =
			{
				GpuAccelerationStructureBarrier(gpuTopLevel, buildWrite, topLevelRest),
				GpuAccelerationStructureBarrier(cpuTopLevel, buildWrite, topLevelRest)
			};

			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(copyBarriers, 3), {}, {}, TArrayView<const GpuAccelerationStructureBarrier>(restBarriers, 2)));
			commands->CopyBufferToBuffer(gpuInstances, instanceReadback, 0, 0, instanceCount * instanceSize);
			commands->IssueBarriers(GpuBufferBarrier(instanceReadback, transferWrite, hostRead));
			context->SubmitCommandBuffer(commands);
			device->WaitUntilIdle();
		}

		// Both writers write the same bytes, padding included
		{
			const render::GpuBufferMappedScope mapping = instanceReadback->Map(GpuMapOption::Read);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			const auto fnToHexadecimal = [](const u8* bytes, u32 size)
			{
				static constexpr char kDigits[] = "0123456789ABCDEF";
				String text;
				for(u32 byteIndex = 0; byteIndex < size; byteIndex++)
				{
					text += kDigits[bytes[byteIndex] >> 4];
					text += kDigits[bytes[byteIndex] & 0xF];
				}

				return text;
			};

			const u8* actualInstances = static_cast<const u8*>(mapping.GetMappedMemory());
			for(u32 instanceIndex = 0; instanceIndex < instanceCount; instanceIndex++)
			{
				const u8* actual = actualInstances + instanceIndex * instanceSize;
				const u8* expected = expectedInstances.data() + instanceIndex * instanceSize;
				B3D_TEST_ASSERT_MSG(std::memcmp(actual, expected, instanceSize) == 0, StringUtility::Format("Instance {0} written by the shader: {1}, by the CPU: {2}.",
					instanceIndex, fnToHexadecimal(actual, instanceSize), fnToHexadecimal(expected, instanceSize)))
			}
		}

		// Rays hit the same instances in both top level structures
		static constexpr u32 kCullFrontFacingTriangles = 0x20;
		const Vector3 forward(0.0f, 0.0f, 1.0f);
		const TestRay rays[] =
		{
			TestRay(Vector3(0.25f, 0.25f, 0.0f), forward),
			TestRay(Vector3(0.25f, 10.25f, 0.0f), forward),
			TestRay(Vector3(0.25f, 20.25f, 0.0f), forward, kCullFrontFacingTriangles),
			TestRay(Vector3(0.25f, 30.25f, 0.0f), forward),
			TestRay(Vector3(0.25f, 40.25f, 0.0f), forward),
			TestRay(Vector3(0.25f, 50.25f, 0.0f), forward, 0, 0x08, 2),
			TestRay(Vector3(0.5f, 60.5f, 0.0f), forward)
		};

		const ExpectedHit expectedHits[] =
		{
			ExpectedHit(5.0f, 0.25f, 0.25f, 0, 7, 0, 0, true), // Front face
			ExpectedHit(5.0f, 0.25f, 0.25f, 1, 9, 0, 0, false), // The instance flips its facing
			ExpectedHit(5.0f, 0.25f, 0.25f, 2, 11, 0, 0, true), // The instance disables culling
			ExpectedHit(), // The instance has no structure
			ExpectedHit(), // The instance was written as empty
			ExpectedHit(1), // The instance forces the triangle to be non-opaque, and the callback rejects it
			ExpectedHit(5.0f, 0.25f, 0.25f, 6, 19, 0, 0, true) // The instance scales the triangle
		};

		static constexpr u32 kRayCount = sizeof(rays) / sizeof(rays[0]);
		static_assert(kRayCount == sizeof(expectedHits) / sizeof(expectedHits[0]), "Every ray needs an expected hit.");

		const TShared<render::GpuBuffer> rayBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(TestRay), kRayCount,
			GpuBufferFlag::None, GpuBufferMemory::Mapped));
		const TShared<render::GpuBuffer> hitBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(TestHit), kRayCount,
			GpuBufferFlag::GpuWrite));
		const TShared<render::GpuBuffer> hitReadback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(kRayCount * sizeof(TestHit)));
		B3D_TEST_ASSERT(rayBuffer != nullptr && hitBuffer != nullptr && hitReadback != nullptr)
		if(rayBuffer == nullptr || hitBuffer == nullptr || hitReadback == nullptr)
			return;

		{
			const render::GpuBufferMappedScope mapping = rayBuffer->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			std::memcpy(mapping.GetMappedMemory(), rays, sizeof(rays));
		}

		const TShared<render::GpuParameterSet> traceParameterSet = context->GetParameterSetPool().Create(tracePipeline->GetParameterLayout()->GetSet(0), 0);
		traceParameterSet->SetStorageBuffer("Rays", rayBuffer);
		traceParameterSet->SetStorageBuffer("Hits", hitBuffer);

		GpuAccessState hitBufferState;
		GpuAccessState readbackState;

		// Traces every ray against @p topLevel and returns what the rays hit
		const auto fnTrace = [&](const TShared<GpuAccelerationStructure>& topLevel)
		{
			Vector<TestHit> hits(kRayCount);
			B3D_TEST_ASSERT(traceParameterSet->SetAccelerationStructure("Scene", topLevel))

			const TShared<render::GpuCommandBuffer> commands = pool->Create(render::GpuCommandBufferCreateInformation::Create(topLevel->GetName()));
			commands->IssueBarriers(GpuBufferBarrier(hitBuffer, hitBufferState, computeWrite));
			commands->SetGpuComputePipelineState(tracePipeline);
			commands->SetGpuParameterSet(traceParameterSet);
			commands->DispatchCompute(kRayCount);

			const GpuBufferBarrier copyBarriers[] = { GpuBufferBarrier(hitBuffer, computeWrite, transferRead), GpuBufferBarrier(hitReadback, readbackState, transferWrite) };
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(copyBarriers, 2)));
			commands->CopyBufferToBuffer(hitBuffer, hitReadback, 0, 0, kRayCount * sizeof(TestHit));
			commands->IssueBarriers(GpuBufferBarrier(hitReadback, transferWrite, hostRead));
			context->SubmitCommandBuffer(commands);
			device->WaitUntilIdle();

			hitBufferState = transferRead;
			readbackState = hostRead;

			const render::GpuBufferMappedScope mapping = hitReadback->Map(GpuMapOption::Read);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(mapping.IsValid())
				std::memcpy(hits.data(), mapping.GetMappedMemory(), kRayCount * sizeof(TestHit));

			return hits;
		};

		const Vector<TestHit> gpuHits = fnTrace(gpuTopLevel);
		const Vector<TestHit> cpuHits = fnTrace(cpuTopLevel);
		static constexpr float kTolerance = 1e-4f;
		for(u32 rayIndex = 0; rayIndex < kRayCount; rayIndex++)
		{
			const TestHit& actual = gpuHits[rayIndex];
			const ExpectedHit& expected = expectedHits[rayIndex];

			const String message = StringUtility::Format("Ray {0} against GPU-written instances: hit {1}, distance {2}, barycentrics ({3}, {4}), instance {5} (id {6}), "
				"geometry {7}, primitive {8}, front face {9}, callbacks {10}.", rayIndex, actual.IsHit, actual.Distance, actual.Barycentrics[0], actual.Barycentrics[1],
				actual.InstanceIndex, actual.InstanceId, actual.GeometryIndex, actual.PrimitiveIndex, actual.FrontFace, actual.CallbackCount);

			B3D_TEST_ASSERT_MSG(std::memcmp(&actual, &cpuHits[rayIndex], sizeof(TestHit)) == 0, message + " The CPU-written instances give another result.")
			B3D_TEST_ASSERT_MSG((actual.IsHit != 0.0f) == expected.IsHit, message)
			B3D_TEST_ASSERT_MSG(actual.CallbackCount == expected.CallbackCount, message)
			if(!expected.IsHit)
				continue;

			B3D_TEST_ASSERT_MSG(std::abs(actual.Distance - expected.Distance) < kTolerance, message)
			B3D_TEST_ASSERT_MSG(std::abs(actual.Barycentrics[0] - expected.BarycentricX) < kTolerance && std::abs(actual.Barycentrics[1] - expected.BarycentricY) < kTolerance, message)
			B3D_TEST_ASSERT_MSG(actual.InstanceIndex == expected.InstanceIndex && actual.InstanceId == expected.InstanceId, message)
			B3D_TEST_ASSERT_MSG((actual.FrontFace != 0) == expected.FrontFace, message)
		}
	}, "GpuRayTracingTestSuite::TestGpuWrittenInstances", true);
}

void GpuRayTracingTestSuite::TestFrameGraph()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	const GpuDeviceCapabilities& capabilities = device->GetCapabilities();
	if(!capabilities.HasCapability(RSC_ACCELERATION_STRUCTURES) || !capabilities.HasCapability(RSC_RAY_QUERY))
		return;

	// Shaders are resources, which are created outside of the render thread
	const TShared<GpuComputePipelineState> pipeline = CreateTestInlineRayTracingPipeline(*device);
	B3D_TEST_ASSERT(pipeline != nullptr)
	if(pipeline == nullptr)
		return;

	LoggingScope logs(*this);
	logs.ExpectError("Pass 'Resting build' writes 'Resting top level', but it is not a resource of the graph. Import it first.");

	GetRenderThread().PostCommand([this, &device, &pipeline]()
	{
		const GpuRayTracingCapabilities& rayTracing = device->GetCapabilities().RayTracing;
		const GpuBufferFlags inputFlags = GpuBufferFlag::AccelerationStructureInput;

		// One triangle at Z = 5
		const float vertexData[] = { 0.0f, 0.0f, 5.0f, 1.0f, 0.0f, 5.0f, 0.0f, 1.0f, 5.0f };
		const TShared<render::GpuBuffer> vertices = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateVertex(12, 3, inputFlags, GpuBufferMemory::Mapped));
		const TShared<render::GpuBuffer> instances = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(rayTracing.InstanceSize, 1, inputFlags,
			GpuBufferMemory::Mapped));
		B3D_TEST_ASSERT(vertices != nullptr && instances != nullptr)
		if(vertices == nullptr || instances == nullptr)
			return;

		{
			const render::GpuBufferMappedScope mapping = vertices->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			std::memcpy(mapping.GetMappedMemory(), vertexData, sizeof(vertexData));
		}

		const GpuRayTracingGeometry geometry(vertices, 12, 3);
		const GpuAccelerationStructureInputs bottomLevelInputs(TArrayView<const GpuRayTracingGeometry>(&geometry, 1));
		const GpuAccelerationStructureInputs topLevelInputs(instances, 1);
		GpuAccelerationStructureSizes bottomLevelSizes;
		GpuAccelerationStructureSizes topLevelSizes;
		B3D_TEST_ASSERT(device->GetAccelerationStructureSizes(bottomLevelInputs, bottomLevelSizes) && device->GetAccelerationStructureSizes(topLevelInputs, topLevelSizes))

		const TShared<GpuAccelerationStructure> bottomLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::BottomLevel, bottomLevelSizes.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "Graph bottom level"));
		const TShared<GpuAccelerationStructure> topLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::TopLevel, topLevelSizes.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "Graph top level"));
		B3D_TEST_ASSERT(bottomLevel != nullptr && topLevel != nullptr)
		if(bottomLevel == nullptr || topLevel == nullptr)
			return;

		// Writes the single instance of the top level structure, with @p instanceId. The GPU must not be reading the instance buffer.
		const auto fnWriteInstance = [this, &device, &instances, &bottomLevel](u32 instanceId)
		{
			const render::GpuBufferMappedScope mapping = instances->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			const GpuRayTracingInstance instance(bottomLevel.get(), Matrix4::kIdentity, instanceId);
			B3D_TEST_ASSERT(device->WriteRayTracingInstances(TArrayView<const GpuRayTracingInstance>(&instance, 1), mapping.GetMappedMemory()))
		};

		const TestRay ray(Vector3(0.25f, 0.25f, 0.0f), Vector3(0.0f, 0.0f, 1.0f));
		const TShared<render::GpuBuffer> rayBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(TestRay), 1,
			GpuBufferFlag::None, GpuBufferMemory::Mapped));
		const TShared<render::GpuBuffer> hitBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(TestHit), 1, GpuBufferFlag::GpuWrite));
		const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(sizeof(TestHit)));
		B3D_TEST_ASSERT(rayBuffer != nullptr && hitBuffer != nullptr && readback != nullptr)
		if(rayBuffer == nullptr || hitBuffer == nullptr || readback == nullptr)
			return;

		{
			const render::GpuBufferMappedScope mapping = rayBuffer->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			std::memcpy(mapping.GetMappedMemory(), &ray, sizeof(ray));
		}

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const u32 scratchSize = std::max(bottomLevelSizes.BuildScratchSize, topLevelSizes.BuildScratchSize);
		const TShared<GpuAccelerationStructure> bottomLevels[] = { bottomLevel };

		// Builds that share a transient scratch buffer, so the graph orders them
		const auto fnCreateScratch = [scratchSize](FrameGraph& graph)
		{
			return graph.CreateBuffer("Build scratch", GpuBufferCreateInformation::CreateStructuredStorage(4, AlignUp(scratchSize, 4) / 4, GpuBufferFlag::GpuWrite));
		};

		const auto fnAddBottomLevelBuild = [&](FrameGraph& graph, const TShared<render::GpuBuffer>& scratch)
		{
			const GpuAccelerationStructureBuild build(bottomLevelInputs, bottomLevel, scratch);

			FrameGraphAccelerationStructurePass pass;
			pass.AddBuild(build);
			graph.AddAccelerationStructurePass("Build bottom level", std::move(pass), [build](FrameGraphPassContext& passContext)
			{
				passContext.GetCommandBuffer().BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(&build, 1));
			});
		};

		const auto fnAddTopLevelBuild = [&](FrameGraph& graph, const char* name, const TShared<GpuAccelerationStructure>& destination, const TShared<render::GpuBuffer>& scratch,
			bool exports, FrameGraphPassFlags flags)
		{
			GpuAccelerationStructureBuild build(topLevelInputs, destination, scratch);
			build.BottomLevels = TArrayView<const TShared<GpuAccelerationStructure>>(bottomLevels, 1);

			FrameGraphAccelerationStructurePass pass(flags);
			pass.AddBuild(build);
			if(exports)
				pass.Export(destination);

			graph.AddAccelerationStructurePass(name, std::move(pass), [build](FrameGraphPassContext& passContext)
			{
				passContext.GetCommandBuffer().BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(&build, 1));
			});
		};

		// Traces the ray against the top level structure, and copies what it hit into the readback buffer
		const auto fnAddTrace = [&](FrameGraph& graph)
		{
			graph.ImportBuffer(hitBuffer);
			graph.ImportBuffer(readback);

			const TShared<render::GpuParameterSet> parameterSet = context->GetParameterSetPool().Create(pipeline->GetParameterLayout()->GetSet(0), 0);
			B3D_TEST_ASSERT(parameterSet->SetAccelerationStructure("Scene", topLevel))
			parameterSet->SetStorageBuffer("Rays", rayBuffer);
			parameterSet->SetStorageBuffer("Hits", hitBuffer);

			FrameGraphComputePass tracePass;
			tracePass.AddParameterSet(parameterSet);
			graph.AddComputePass("Trace", std::move(tracePass), [&pipeline, parameterSet](FrameGraphPassContext& passContext)
			{
				render::GpuCommandBuffer& commands = passContext.GetCommandBuffer();
				commands.SetGpuComputePipelineState(pipeline);
				commands.SetGpuParameterSet(parameterSet);
				commands.DispatchCompute(1);
			});

			FrameGraphCopyPass copyPass;
			copyPass.AddSource(hitBuffer);
			copyPass.AddDestination(readback);
			graph.AddCopyPass("Read hit", std::move(copyPass), [source = hitBuffer, destination = readback](FrameGraphPassContext& passContext)
			{
				passContext.GetCommandBuffer().CopyBufferToBuffer(source, destination, 0, 0, sizeof(TestHit));
			});
		};

		// Executes @p graph and checks that the ray hit the instance with @p instanceId. The graph's end makes the copy visible to the host.
		const auto fnCheckHit = [&](FrameGraph& graph, u32 instanceId, const char* name)
		{
			graph.Compile();
			graph.Execute();
			device->WaitUntilIdle();

			TestHit hit;
			{
				const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
				B3D_TEST_ASSERT(mapping.IsValid())
				if(!mapping.IsValid())
					return;

				std::memcpy(&hit, mapping.GetMappedMemory(), sizeof(hit));
			}

			B3D_TEST_ASSERT_MSG(hit.IsHit != 0.0f && std::abs(hit.Distance - 5.0f) < 1e-4f && hit.InstanceId == instanceId,
				StringUtility::Format("{0}: hit {1}, distance {2}, instance id {3}.", name, hit.IsHit, hit.Distance, hit.InstanceId))

			device->EndFrame();
		};

		// Bottom level build, top level build and trace in one graph. Every pass declares the structures it uses, the top level build reads the
		// bottom level the graph built, and the builds share scratch memory.
		fnWriteInstance(7);
		{
			FrameGraph graph(*context, "Ray tracing graph");
			graph.ImportAccelerationStructure(bottomLevel);
			graph.ImportAccelerationStructure(topLevel);

			const TShared<render::GpuBuffer> scratch = fnCreateScratch(graph);
			fnAddBottomLevelBuild(graph, scratch);
			fnAddTopLevelBuild(graph, "Build top level", topLevel, scratch, false, FrameGraphPassFlag::None);
			fnAddTrace(graph);
			fnCheckHit(graph, 7, "Build, build and trace");
		}

		// Rebuilds the top level structure, on the async compute queue if there is one, from the bottom level structure at rest. The build
		// exports the structure, and the trace reads it after the export.
		fnWriteInstance(9);
		{
			FrameGraph graph(*context, "Ray tracing graph");
			graph.ImportAccelerationStructure(topLevel);

			fnAddTopLevelBuild(graph, "Build top level", topLevel, fnCreateScratch(graph), true, FrameGraphPassFlag::AsyncCompute);
			fnAddTrace(graph);
			fnCheckHit(graph, 9, "Exported async build and trace");
		}

		// A later graph traces against the structure at rest
		{
			FrameGraph graph(*context, "Ray tracing graph");
			fnAddTrace(graph);
			fnCheckHit(graph, 9, "Trace at rest");
		}

		// A build writes its destination, which must be imported. The graph is never compiled, so nothing is recorded.
		{
			const TShared<GpuAccelerationStructure> restingTopLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
				GpuAccelerationStructureType::TopLevel, topLevelSizes.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "Resting top level"));
			B3D_TEST_ASSERT(restingTopLevel != nullptr)
			if(restingTopLevel == nullptr)
				return;

			FrameGraph graph(*context, "Ray tracing graph");
			fnAddTopLevelBuild(graph, "Resting build", restingTopLevel, fnCreateScratch(graph), false, FrameGraphPassFlag::None);
		}
	}, "GpuRayTracingTestSuite::TestFrameGraph", true);
}

void GpuRayTracingTestSuite::TestAccelerationStructureRefits()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	const GpuDeviceCapabilities& capabilities = device->GetCapabilities();
	if(!capabilities.HasCapability(RSC_ACCELERATION_STRUCTURES) || !capabilities.HasCapability(RSC_RAY_QUERY))
		return;

	// Shaders are resources, which are created outside of the render thread
	const TShared<GpuComputePipelineState> pipeline = CreateTestInlineRayTracingPipeline(*device);
	B3D_TEST_ASSERT(pipeline != nullptr)
	if(pipeline == nullptr)
		return;

	GetRenderThread().PostCommand([this, &device, &pipeline]()
	{
		const GpuRayTracingCapabilities& rayTracing = device->GetCapabilities().RayTracing;
		const GpuBufferFlags inputFlags = GpuBufferFlag::AccelerationStructureInput;
		const GpuAccelerationStructureBuildFlags refitFlags = GpuAccelerationStructureBuildFlag::PreferFastBuild | GpuAccelerationStructureBuildFlag::AllowRefit;

		// One triangle, in two vertex buffers, which refits move along Z
		const TShared<render::GpuBuffer> vertices = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateVertex(12, 3, inputFlags, GpuBufferMemory::Mapped));
		const TShared<render::GpuBuffer> otherVertices = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateVertex(12, 3, inputFlags, GpuBufferMemory::Mapped));
		const TShared<render::GpuBuffer> instances = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(rayTracing.InstanceSize, 1, inputFlags, GpuBufferMemory::Mapped));
		B3D_TEST_ASSERT(vertices != nullptr && otherVertices != nullptr && instances != nullptr)
		if(vertices == nullptr || otherVertices == nullptr || instances == nullptr)
			return;

		// Writes the triangle at @p depth into @p buffer. The GPU must not be reading the buffer.
		const auto fnWriteTriangle = [this](const TShared<render::GpuBuffer>& buffer, float depth)
		{
			const float vertexData[] = { 0.0f, 0.0f, depth, 1.0f, 0.0f, depth, 0.0f, 1.0f, depth };

			const render::GpuBufferMappedScope mapping = buffer->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(mapping.IsValid())
				std::memcpy(mapping.GetMappedMemory(), vertexData, sizeof(vertexData));
		};

		const GpuRayTracingGeometry geometry(vertices, 12, 3);
		const GpuRayTracingGeometry otherGeometry(otherVertices, 12, 3);
		const GpuAccelerationStructureInputs bottomLevelInputs(TArrayView<const GpuRayTracingGeometry>(&geometry, 1), refitFlags);
		const GpuAccelerationStructureInputs otherBottomLevelInputs(TArrayView<const GpuRayTracingGeometry>(&otherGeometry, 1), refitFlags);
		const GpuAccelerationStructureInputs topLevelInputs(instances, 1, refitFlags);

		// Only structures that allow refits can need scratch memory for them. Some devices need none even then.
		GpuAccelerationStructureSizes bottomLevelSizes;
		GpuAccelerationStructureSizes topLevelSizes;
		GpuAccelerationStructureSizes fixedSizes;
		B3D_TEST_ASSERT(device->GetAccelerationStructureSizes(bottomLevelInputs, bottomLevelSizes) && device->GetAccelerationStructureSizes(topLevelInputs, topLevelSizes))
		B3D_TEST_ASSERT(device->GetAccelerationStructureSizes(GpuAccelerationStructureInputs(TArrayView<const GpuRayTracingGeometry>(&geometry, 1)), fixedSizes))
		B3D_TEST_ASSERT(fixedSizes.RefitScratchSize == 0)

		const TShared<GpuAccelerationStructure> bottomLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::BottomLevel, bottomLevelSizes.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "Refitted bottom level"));
		const TShared<GpuAccelerationStructure> topLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::TopLevel, topLevelSizes.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "Refitted top level"));
		B3D_TEST_ASSERT(bottomLevel != nullptr && topLevel != nullptr)
		if(bottomLevel == nullptr || topLevel == nullptr)
			return;

		// Writes the single instance of the top level structure, moved by @p offset along Z. The GPU must not be reading the instance buffer.
		const auto fnWriteInstance = [this, &device, &instances, &bottomLevel](float offset)
		{
			const render::GpuBufferMappedScope mapping = instances->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			const GpuRayTracingInstance instance(bottomLevel.get(), Matrix4::Translation(Vector3(0.0f, 0.0f, offset)), 3);
			B3D_TEST_ASSERT(device->WriteRayTracingInstances(TArrayView<const GpuRayTracingInstance>(&instance, 1), mapping.GetMappedMemory()))
		};

		const TestRay ray(Vector3(0.25f, 0.25f, 0.0f), Vector3(0.0f, 0.0f, 1.0f));
		const TShared<render::GpuBuffer> rayBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(TestRay), 1, GpuBufferFlag::None, GpuBufferMemory::Mapped));
		const TShared<render::GpuBuffer> hitBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(TestHit), 1, GpuBufferFlag::GpuWrite));
		const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(sizeof(TestHit)));
		B3D_TEST_ASSERT(rayBuffer != nullptr && hitBuffer != nullptr && readback != nullptr)
		if(rayBuffer == nullptr || hitBuffer == nullptr || readback == nullptr)
			return;

		{
			const render::GpuBufferMappedScope mapping = rayBuffer->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			std::memcpy(mapping.GetMappedMemory(), &ray, sizeof(ray));
		}

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<GpuAccelerationStructure> bottomLevels[] = { bottomLevel };

		// Builds or refits in place the bottom level structure from @p inputs, if not null, then the top level structure, and traces the ray
		// against it. Checks that the ray hit the triangle at @p distance.
		const auto fnBuildAndTrace = [&](const char* name, const GpuAccelerationStructureInputs* inputs, bool isRefit, float distance)
		{
			FrameGraph graph(*context, "Refit graph");
			graph.ImportAccelerationStructure(bottomLevel);
			graph.ImportAccelerationStructure(topLevel);
			graph.ImportBuffer(hitBuffer);
			graph.ImportBuffer(readback);

			const u32 scratchSize = std::max(std::max(bottomLevelSizes.BuildScratchSize, bottomLevelSizes.RefitScratchSize), std::max(topLevelSizes.BuildScratchSize, topLevelSizes.RefitScratchSize));
			const TShared<render::GpuBuffer> scratch = graph.CreateBuffer("Refit scratch", GpuBufferCreateInformation::CreateStructuredStorage(4, AlignUp(scratchSize, 4) / 4, GpuBufferFlag::GpuWrite));

			if(inputs != nullptr)
			{
				GpuAccelerationStructureBuild build(*inputs, bottomLevel, scratch);
				if(isRefit)
					build.Source = bottomLevel;

				FrameGraphAccelerationStructurePass pass;
				pass.AddBuild(build);
				graph.AddAccelerationStructurePass("Bottom level", std::move(pass), [build](FrameGraphPassContext& passContext)
				{
					B3D_ENSURE(passContext.GetCommandBuffer().BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(&build, 1)));
				});
			}

			GpuAccelerationStructureBuild topLevelBuild(topLevelInputs, topLevel, scratch);
			topLevelBuild.BottomLevels = TArrayView<const TShared<GpuAccelerationStructure>>(bottomLevels, 1);
			if(isRefit)
				topLevelBuild.Source = topLevel;

			FrameGraphAccelerationStructurePass topLevelPass;
			topLevelPass.AddBuild(topLevelBuild);
			graph.AddAccelerationStructurePass("Top level", std::move(topLevelPass), [topLevelBuild](FrameGraphPassContext& passContext)
			{
				B3D_ENSURE(passContext.GetCommandBuffer().BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(&topLevelBuild, 1)));
			});

			const TShared<render::GpuParameterSet> parameterSet = context->GetParameterSetPool().Create(pipeline->GetParameterLayout()->GetSet(0), 0);
			B3D_TEST_ASSERT(parameterSet->SetAccelerationStructure("Scene", topLevel))
			parameterSet->SetStorageBuffer("Rays", rayBuffer);
			parameterSet->SetStorageBuffer("Hits", hitBuffer);

			FrameGraphComputePass tracePass;
			tracePass.AddParameterSet(parameterSet);
			graph.AddComputePass("Trace", std::move(tracePass), [&pipeline, parameterSet](FrameGraphPassContext& passContext)
			{
				render::GpuCommandBuffer& commands = passContext.GetCommandBuffer();
				commands.SetGpuComputePipelineState(pipeline);
				commands.SetGpuParameterSet(parameterSet);
				commands.DispatchCompute(1);
			});

			FrameGraphCopyPass copyPass;
			copyPass.AddSource(hitBuffer);
			copyPass.AddDestination(readback);
			graph.AddCopyPass("Read hit", std::move(copyPass), [source = hitBuffer, destination = readback](FrameGraphPassContext& passContext)
			{
				passContext.GetCommandBuffer().CopyBufferToBuffer(source, destination, 0, 0, sizeof(TestHit));
			});

			graph.Compile();
			graph.Execute();
			device->WaitUntilIdle();

			TestHit hit;
			{
				const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
				B3D_TEST_ASSERT(mapping.IsValid())
				if(!mapping.IsValid())
					return;

				std::memcpy(&hit, mapping.GetMappedMemory(), sizeof(hit));
			}

			B3D_TEST_ASSERT_MSG(hit.IsHit != 0.0f && std::abs(hit.Distance - distance) < 1e-4f && hit.InstanceId == 3, StringUtility::Format("{0}: hit {1}, distance {2}, instance id {3}, expected distance {4}.", name, hit.IsHit, hit.Distance, hit.InstanceId, distance))
			device->EndFrame();
		};

		fnWriteTriangle(vertices, 5.0f);
		fnWriteTriangle(otherVertices, 9.0f);
		fnWriteInstance(0.0f);
		fnBuildAndTrace("Build", &bottomLevelInputs, false, 5.0f);

		// Moved vertices refit the bottom level structure in place, and the top level structure is refitted over it
		fnWriteTriangle(vertices, 7.0f);
		fnBuildAndTrace("Moved vertices", &bottomLevelInputs, true, 7.0f);

		// A moved instance refits only the top level structure
		fnWriteInstance(1.0f);
		fnBuildAndTrace("Moved instance", nullptr, true, 8.0f);

		// A refit may read its vertices from another buffer than the build before it
		fnBuildAndTrace("Other vertex buffer", &otherBottomLevelInputs, true, 10.0f);

#if B3D_BUILD_TYPE_DEVELOPMENT
		// A refit is checked against its own inputs only, not against the build of its source
		const TShared<render::GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
		const TShared<render::GpuCommandBuffer> commands = pool->Create(render::GpuCommandBufferCreateInformation::Create("Rejected refits"));
		const TShared<render::GpuBuffer> scratch = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, AlignUp(bottomLevelSizes.BuildScratchSize, 4) / 4, GpuBufferFlag::GpuWrite));
		B3D_TEST_ASSERT(scratch != nullptr)
		if(scratch == nullptr)
			return;

		{
			LoggingScope logs(*this);
			logs.ExpectError("Build 0 refits acceleration structure 'Refitted bottom level' from inputs without GpuAccelerationStructureBuildFlag::AllowRefit.");

			GpuAccelerationStructureBuild build(GpuAccelerationStructureInputs(TArrayView<const GpuRayTracingGeometry>(&geometry, 1), GpuAccelerationStructureBuildFlag::PreferFastBuild), bottomLevel, scratch);
			build.Source = bottomLevel;
			B3D_TEST_ASSERT(!commands->BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(&build, 1)))
		}

		{
			LoggingScope logs(*this);
			logs.ExpectError("Build 0 refits acceleration structure 'Refitted top level' from inputs of another level.");

			GpuAccelerationStructureBuild build(bottomLevelInputs, bottomLevel, scratch);
			build.Source = topLevel;
			B3D_TEST_ASSERT(!commands->BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(&build, 1)))
		}

		context->SubmitCommandBuffer(commands);
		device->WaitUntilIdle();
#endif
	}, "GpuRayTracingTestSuite::TestAccelerationStructureRefits", true);
}

void GpuRayTracingTestSuite::TestAccelerationStructureCopies()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	const GpuDeviceCapabilities& capabilities = device->GetCapabilities();
	if(!capabilities.HasCapability(RSC_ACCELERATION_STRUCTURES) || !capabilities.HasCapability(RSC_RAY_QUERY))
		return;

	// Shaders are resources, which are created outside of the render thread
	const TShared<GpuComputePipelineState> pipeline = CreateTestInlineRayTracingPipeline(*device);
	B3D_TEST_ASSERT(pipeline != nullptr)
	if(pipeline == nullptr)
		return;

	GetRenderThread().PostCommand([this, &device, &pipeline]()
	{
		const GpuRayTracingCapabilities& rayTracing = device->GetCapabilities().RayTracing;
		const GpuBufferFlags inputFlags = GpuBufferFlag::AccelerationStructureInput;
		const GpuAccelerationStructureBuildFlags compactableFlags = GpuAccelerationStructureBuildFlag::PreferFastTrace | GpuAccelerationStructureBuildFlag::AllowCompaction;

		// One triangle at depth 5, which every copy must keep
		const TShared<render::GpuBuffer> vertices = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateVertex(12, 3, inputFlags, GpuBufferMemory::Mapped));
		const TShared<render::GpuBuffer> instances = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(rayTracing.InstanceSize, 1, inputFlags, GpuBufferMemory::Mapped));
		B3D_TEST_ASSERT(vertices != nullptr && instances != nullptr)
		if(vertices == nullptr || instances == nullptr)
			return;

		{
			const float vertexData[] = { 0.0f, 0.0f, 5.0f, 1.0f, 0.0f, 5.0f, 0.0f, 1.0f, 5.0f };
			const render::GpuBufferMappedScope mapping = vertices->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			std::memcpy(mapping.GetMappedMemory(), vertexData, sizeof(vertexData));
		}

		const GpuRayTracingGeometry geometry(vertices, 12, 3);
		const GpuAccelerationStructureInputs bottomLevelInputs(TArrayView<const GpuRayTracingGeometry>(&geometry, 1), compactableFlags);
		const GpuAccelerationStructureInputs topLevelInputs(instances, 1, compactableFlags);

		GpuAccelerationStructureSizes bottomLevelSizes;
		GpuAccelerationStructureSizes topLevelSizes;
		B3D_TEST_ASSERT(device->GetAccelerationStructureSizes(bottomLevelInputs, bottomLevelSizes) && device->GetAccelerationStructureSizes(topLevelInputs, topLevelSizes))

		TShared<GpuAccelerationStructure> original = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::BottomLevel, bottomLevelSizes.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "Original bottom level"));
		TShared<GpuAccelerationStructure> topLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::TopLevel, topLevelSizes.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "Copied top level"));
		B3D_TEST_ASSERT(original != nullptr && topLevel != nullptr)
		if(original == nullptr || topLevel == nullptr)
			return;

		const TestRay ray(Vector3(0.25f, 0.25f, 0.0f), Vector3(0.0f, 0.0f, 1.0f));
		const TShared<render::GpuBuffer> rayBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(TestRay), 1, GpuBufferFlag::None, GpuBufferMemory::Mapped));
		const TShared<render::GpuBuffer> hitBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(TestHit), 1, GpuBufferFlag::GpuWrite));
		const TShared<render::GpuBuffer> hitReadback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(sizeof(TestHit)));
		B3D_TEST_ASSERT(rayBuffer != nullptr && hitBuffer != nullptr && hitReadback != nullptr)
		if(rayBuffer == nullptr || hitBuffer == nullptr || hitReadback == nullptr)
			return;

		{
			const render::GpuBufferMappedScope mapping = rayBuffer->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			std::memcpy(mapping.GetMappedMemory(), &ray, sizeof(ray));
		}

		GpuQueryPoolCreateInformation compactedSizePoolInformation;
		compactedSizePoolInformation.Type = GpuQueryType::AccelerationStructureCompactedSize;
		compactedSizePoolInformation.PoolSize = 4;
		const TShared<GpuQueryPool> compactedSizes = device->CreateQueryPool(compactedSizePoolInformation);
		B3D_TEST_ASSERT(compactedSizes != nullptr)
		if(compactedSizes == nullptr)
			return;

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);

		// Compiles and runs @p graph, and waits until the GPU finishes it
		const auto fnRun = [&device](FrameGraph& graph)
		{
			graph.Compile();
			graph.Execute();
			device->WaitUntilIdle();
			device->EndFrame();
		};

		// Builds the top level structure over one instance of @p bottomLevel, unless it is null, and traces the ray against @p traced.
		// Checks that the ray hit the triangle.
		const auto fnTrace = [&](const char* name, const TShared<GpuAccelerationStructure>& bottomLevel, const TShared<GpuAccelerationStructure>& traced)
		{
			FrameGraph graph(*context, "Copy trace graph");
			graph.ImportAccelerationStructure(traced);
			graph.ImportBuffer(hitBuffer);
			graph.ImportBuffer(hitReadback);

			if(bottomLevel != nullptr)
			{
				{
					const render::GpuBufferMappedScope mapping = instances->Map(GpuMapOption::Write);
					B3D_TEST_ASSERT(mapping.IsValid())
					if(!mapping.IsValid())
						return;

					const GpuRayTracingInstance instance(bottomLevel.get(), Matrix4::kIdentity, 3);
					B3D_TEST_ASSERT(device->WriteRayTracingInstances(TArrayView<const GpuRayTracingInstance>(&instance, 1), mapping.GetMappedMemory()))
				}

				const TShared<render::GpuBuffer> scratch = graph.CreateBuffer("Copy test scratch", GpuBufferCreateInformation::CreateStructuredStorage(4,
					AlignUp(std::max(1u, topLevelSizes.BuildScratchSize), 4) / 4, GpuBufferFlag::GpuWrite));

				GpuAccelerationStructureBuild build(topLevelInputs, traced, scratch);
				build.BottomLevels = TArrayView<const TShared<GpuAccelerationStructure>>(&bottomLevel, 1);

				FrameGraphAccelerationStructurePass pass;
				pass.AddBuild(build);
				graph.AddAccelerationStructurePass("Top level", std::move(pass), [build](FrameGraphPassContext& passContext)
				{
					B3D_ENSURE(passContext.GetCommandBuffer().BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(&build, 1)));
				});
			}

			const TShared<render::GpuParameterSet> parameterSet = context->GetParameterSetPool().Create(pipeline->GetParameterLayout()->GetSet(0), 0);
			B3D_TEST_ASSERT(parameterSet->SetAccelerationStructure("Scene", traced))
			parameterSet->SetStorageBuffer("Rays", rayBuffer);
			parameterSet->SetStorageBuffer("Hits", hitBuffer);

			FrameGraphComputePass tracePass;
			tracePass.AddParameterSet(parameterSet);
			graph.AddComputePass("Trace", std::move(tracePass), [&pipeline, parameterSet](FrameGraphPassContext& passContext)
			{
				render::GpuCommandBuffer& commands = passContext.GetCommandBuffer();
				commands.SetGpuComputePipelineState(pipeline);
				commands.SetGpuParameterSet(parameterSet);
				commands.DispatchCompute(1);
			});

			FrameGraphCopyPass copyPass;
			copyPass.AddSource(hitBuffer);
			copyPass.AddDestination(hitReadback);
			graph.AddCopyPass("Read hit", std::move(copyPass), [source = hitBuffer, destination = hitReadback](FrameGraphPassContext& passContext)
			{
				passContext.GetCommandBuffer().CopyBufferToBuffer(source, destination, 0, 0, sizeof(TestHit));
			});

			fnRun(graph);

			TestHit hit;
			{
				const render::GpuBufferMappedScope mapping = hitReadback->Map(GpuMapOption::Read);
				B3D_TEST_ASSERT(mapping.IsValid())
				if(!mapping.IsValid())
					return;

				std::memcpy(&hit, mapping.GetMappedMemory(), sizeof(hit));
			}

			B3D_TEST_ASSERT_MSG(hit.IsHit != 0.0f && std::abs(hit.Distance - 5.0f) < 1e-4f && hit.InstanceId == 3, StringUtility::Format("{0}: hit {1}, distance {2}, instance id {3}.",
				name, hit.IsHit, hit.Distance, hit.InstanceId))
		};

		// Builds the original structure, then writes its compacted size into queries 2, 0 and 1 in one call, which splits the call where
		// the query ids aren't consecutive
		{
			FrameGraph graph(*context, "Compacted size graph");
			graph.ImportAccelerationStructure(original);

			const TShared<render::GpuBuffer> scratch = graph.CreateBuffer("Copy test scratch", GpuBufferCreateInformation::CreateStructuredStorage(4,
				AlignUp(std::max(1u, bottomLevelSizes.BuildScratchSize), 4) / 4, GpuBufferFlag::GpuWrite));

			const GpuAccelerationStructureBuild build(bottomLevelInputs, original, scratch);
			FrameGraphAccelerationStructurePass buildPass;
			buildPass.AddBuild(build);
			graph.AddAccelerationStructurePass("Bottom level", std::move(buildPass), [build](FrameGraphPassContext& passContext)
			{
				B3D_ENSURE(passContext.GetCommandBuffer().BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(&build, 1)));
			});

			FrameGraphAccelerationStructurePass queryPass;
			queryPass.AddQuery(original);
			graph.AddAccelerationStructurePass("Compacted size", std::move(queryPass), [&original, &compactedSizes](FrameGraphPassContext& passContext)
			{
				render::GpuCommandBuffer& commands = passContext.GetCommandBuffer();
				commands.ResetQueries(compactedSizes);

				const GpuQueryId queries[] = { compactedSizes->AllocateQuery(), compactedSizes->AllocateQuery(), compactedSizes->AllocateQuery() };
				const TShared<GpuAccelerationStructure> structures[] = { original, original, original };
				const GpuQueryId writtenQueries[] = { queries[2], queries[0], queries[1] };
				B3D_ENSURE(commands.WriteAccelerationStructureQueries(TArrayView<const TShared<GpuAccelerationStructure>>(structures, 3), TArrayView<const GpuQueryId>(writtenQueries, 3),
					compactedSizes));
			});

			fnRun(graph);
		}

		B3D_TEST_ASSERT(compactedSizes->TryResolve(true))
		const u64 compactedSize = compactedSizes->GetQueryResult(GpuQueryId(0));
		B3D_TEST_ASSERT_MSG(compactedSize > 0 && compactedSize <= original->GetSize() && compactedSizes->GetQueryResult(GpuQueryId(1)) == compactedSize &&
			compactedSizes->GetQueryResult(GpuQueryId(2)) == compactedSize, StringUtility::Format("Compacted sizes {0}, {1} and {2} of a structure of {3} bytes.", compactedSize,
			compactedSizes->GetQueryResult(GpuQueryId(1)), compactedSizes->GetQueryResult(GpuQueryId(2)), original->GetSize()))
		if(compactedSize == 0 || compactedSize > original->GetSize())
			return;

		// Builds a structure, queries its compacted size, rebuilds it with more triangles and queries it again, in one graph. Each query
		// reports the size the structure has at its point in the graph, so the first one reports the smaller size.
		{
			constexpr u32 kTriangleCount = 64;
			const TShared<render::GpuBuffer> largeVertices = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateVertex(12, kTriangleCount * 3, inputFlags,
				GpuBufferMemory::Mapped));
			B3D_TEST_ASSERT(largeVertices != nullptr)
			if(largeVertices == nullptr)
				return;

			{
				const render::GpuBufferMappedScope mapping = largeVertices->Map(GpuMapOption::Write);
				B3D_TEST_ASSERT(mapping.IsValid())
				if(!mapping.IsValid())
					return;

				// Triangles side by side along X, so the builder keeps each of them
				auto* const vertexData = static_cast<float*>(mapping.GetMappedMemory());
				for(u32 triangleIndex = 0; triangleIndex < kTriangleCount; triangleIndex++)
				{
					const float offset = (float)triangleIndex * 2.0f;
					const float triangle[] = { offset, 0.0f, 5.0f, offset + 1.0f, 0.0f, 5.0f, offset, 1.0f, 5.0f };
					std::memcpy(vertexData + triangleIndex * 9, triangle, sizeof(triangle));
				}
			}

			const GpuRayTracingGeometry largeGeometry(largeVertices, 12, kTriangleCount * 3);
			const GpuAccelerationStructureInputs largeInputs(TArrayView<const GpuRayTracingGeometry>(&largeGeometry, 1), compactableFlags);

			GpuAccelerationStructureSizes largeSizes;
			B3D_TEST_ASSERT(device->GetAccelerationStructureSizes(largeInputs, largeSizes))

			const TShared<GpuAccelerationStructure> rebuilt = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
				GpuAccelerationStructureType::BottomLevel, std::max(bottomLevelSizes.AccelerationStructureSize, largeSizes.AccelerationStructureSize),
				GpuAccelerationStructureFlag::None, "Rebuilt bottom level"));

			GpuQueryPoolCreateInformation rebuiltSizePoolInformation;
			rebuiltSizePoolInformation.Type = GpuQueryType::AccelerationStructureCompactedSize;
			rebuiltSizePoolInformation.PoolSize = 2;
			const TShared<GpuQueryPool> rebuiltSizes = device->CreateQueryPool(rebuiltSizePoolInformation);
			B3D_TEST_ASSERT(rebuilt != nullptr && rebuiltSizes != nullptr)
			if(rebuilt == nullptr || rebuiltSizes == nullptr)
				return;

			FrameGraph graph(*context, "Rebuilt compacted size graph");
			graph.ImportAccelerationStructure(rebuilt);

			const u32 scratchSize = std::max(1u, std::max(bottomLevelSizes.BuildScratchSize, largeSizes.BuildScratchSize));
			const TShared<render::GpuBuffer> scratch = graph.CreateBuffer("Rebuild test scratch", GpuBufferCreateInformation::CreateStructuredStorage(4,
				AlignUp(scratchSize, 4) / 4, GpuBufferFlag::GpuWrite));

			const GpuAccelerationStructureBuild builds[] = {
				GpuAccelerationStructureBuild(bottomLevelInputs, rebuilt, scratch),
				GpuAccelerationStructureBuild(largeInputs, rebuilt, scratch)
			};

			for(u32 buildIndex = 0; buildIndex < 2; buildIndex++)
			{
				const GpuAccelerationStructureBuild& build = builds[buildIndex];
				FrameGraphAccelerationStructurePass buildPass;
				buildPass.AddBuild(build);
				graph.AddAccelerationStructurePass("Rebuild", std::move(buildPass), [build](FrameGraphPassContext& passContext)
				{
					B3D_ENSURE(passContext.GetCommandBuffer().BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(&build, 1)));
				});

				FrameGraphAccelerationStructurePass queryPass;
				queryPass.AddQuery(rebuilt);
				graph.AddAccelerationStructurePass("Rebuilt size", std::move(queryPass), [buildIndex, &rebuilt, &rebuiltSizes](FrameGraphPassContext& passContext)
				{
					render::GpuCommandBuffer& commands = passContext.GetCommandBuffer();
					if(buildIndex == 0)
						commands.ResetQueries(rebuiltSizes);

					const GpuQueryId query = rebuiltSizes->AllocateQuery();
					B3D_ENSURE(commands.WriteAccelerationStructureQueries(TArrayView<const TShared<GpuAccelerationStructure>>(&rebuilt, 1), TArrayView<const GpuQueryId>(&query, 1),
						rebuiltSizes));
				});
			}

			fnRun(graph);

			B3D_TEST_ASSERT(rebuiltSizes->TryResolve(true))
			const u64 smallSize = rebuiltSizes->GetQueryResult(GpuQueryId(0));
			const u64 largeSize = rebuiltSizes->GetQueryResult(GpuQueryId(1));
			B3D_TEST_ASSERT_MSG(smallSize > 0 && smallSize < largeSize && largeSize <= rebuilt->GetSize(), StringUtility::Format(
				"Compacted size {0} before and {1} after a rebuild with more triangles, of a structure of {2} bytes.", smallSize, largeSize, rebuilt->GetSize()))
		}

		// One call clones and compacts the original structure, which isn't needed afterwards
		TShared<GpuAccelerationStructure> clone = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::BottomLevel, original->GetSize(), GpuAccelerationStructureFlag::None, "Cloned bottom level"));
		TShared<GpuAccelerationStructure> compacted = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::BottomLevel, (u32)compactedSize, GpuAccelerationStructureFlag::None, "Compacted bottom level"));
		B3D_TEST_ASSERT(clone != nullptr && compacted != nullptr)
		if(clone == nullptr || compacted == nullptr)
			return;

		{
			FrameGraph graph(*context, "Copy graph");
			graph.ImportAccelerationStructure(clone);
			graph.ImportAccelerationStructure(compacted);

			const GpuAccelerationStructureCopy copies[] = {
				GpuAccelerationStructureCopy(original, clone),
				GpuAccelerationStructureCopy(original, compacted, GpuAccelerationStructureCopyMode::Compact)
			};

			FrameGraphAccelerationStructurePass pass;
			for(const GpuAccelerationStructureCopy& copy : copies)
				pass.AddCopy(copy);

			graph.AddAccelerationStructurePass("Copies", std::move(pass), [&copies](FrameGraphPassContext& passContext)
			{
				B3D_ENSURE(passContext.GetCommandBuffer().CopyAccelerationStructures(TArrayView<const GpuAccelerationStructureCopy>(copies, 2)));
			});

			fnRun(graph);
		}

		B3D_TEST_ASSERT(compacted->GetBuildFlags().IsSet(GpuAccelerationStructureBuildFlag::AllowCompaction))
		original = nullptr;

		fnTrace("Clone", clone, topLevel);
		fnTrace("Compacted", compacted, topLevel);

		// The compacted structure goes through serialization, and the structure deserialized from it replaces it
		TShared<GpuAccelerationStructure> deserialized;
		if(rayTracing.SupportsSerialization)
		{
			GpuQueryPoolCreateInformation serializedSizePoolInformation;
			serializedSizePoolInformation.Type = GpuQueryType::AccelerationStructureSerializedSize;
			serializedSizePoolInformation.PoolSize = 1;
			const TShared<GpuQueryPool> serializedSizes = device->CreateQueryPool(serializedSizePoolInformation);
			B3D_TEST_ASSERT(serializedSizes != nullptr)
			if(serializedSizes == nullptr)
				return;

			{
				FrameGraph graph(*context, "Serialized size graph");
				FrameGraphAccelerationStructurePass pass;
				pass.AddQuery(compacted);
				graph.AddAccelerationStructurePass("Serialized size", std::move(pass), [&compacted, &serializedSizes](FrameGraphPassContext& passContext)
				{
					render::GpuCommandBuffer& commands = passContext.GetCommandBuffer();
					commands.ResetQueries(serializedSizes);

					const GpuQueryId query = serializedSizes->AllocateQuery();
					B3D_ENSURE(commands.WriteAccelerationStructureQueries(TArrayView<const TShared<GpuAccelerationStructure>>(&compacted, 1), TArrayView<const GpuQueryId>(&query, 1),
						serializedSizes));
				});

				fnRun(graph);
			}

			B3D_TEST_ASSERT(serializedSizes->TryResolve(true))
			const u64 serializedSize = serializedSizes->GetQueryResult(GpuQueryId(0));
			B3D_TEST_ASSERT_MSG(serializedSize > rayTracing.SerializedHeaderSize && serializedSize < std::numeric_limits<u32>::max(),
				StringUtility::Format("Serialized size {0}.", serializedSize))
			if(serializedSize <= rayTracing.SerializedHeaderSize || serializedSize >= std::numeric_limits<u32>::max())
				return;

			const u32 dataSize = AlignUp((u32)serializedSize, 4);
			const TShared<render::GpuBuffer> serializedData = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, dataSize / 4, GpuBufferFlag::GpuWrite));
			const TShared<render::GpuBuffer> dataReadback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(dataSize));
			B3D_TEST_ASSERT(serializedData != nullptr && dataReadback != nullptr)
			if(serializedData == nullptr || dataReadback == nullptr)
				return;

			{
				FrameGraph graph(*context, "Serialization graph");
				graph.ImportBuffer(serializedData);
				graph.ImportBuffer(dataReadback);

				FrameGraphAccelerationStructurePass pass;
				pass.AddSerialization(compacted, serializedData);
				graph.AddAccelerationStructurePass("Serialize", std::move(pass), [&compacted, &serializedData](FrameGraphPassContext& passContext)
				{
					B3D_ENSURE(passContext.GetCommandBuffer().SerializeAccelerationStructure(compacted, serializedData));
				});

				FrameGraphCopyPass copyPass;
				copyPass.AddSource(serializedData);
				copyPass.AddDestination(dataReadback);
				graph.AddCopyPass("Read serialized data", std::move(copyPass), [&serializedData, &dataReadback, dataSize](FrameGraphPassContext& passContext)
				{
					passContext.GetCommandBuffer().CopyBufferToBuffer(serializedData, dataReadback, 0, 0, dataSize);
				});

				fnRun(graph);
			}

			Vector<u8> data(dataSize);
			{
				const render::GpuBufferMappedScope mapping = dataReadback->Map(GpuMapOption::Read);
				B3D_TEST_ASSERT(mapping.IsValid())
				if(!mapping.IsValid())
					return;

				std::memcpy(data.data(), mapping.GetMappedMemory(), dataSize);
			}

			GpuSerializedAccelerationStructureInformation information;
			B3D_TEST_ASSERT(device->GetSerializedAccelerationStructureInformation(data, information))
			B3D_TEST_ASSERT_MSG(information.SerializedSize == serializedSize && information.AccelerationStructureSize > 0, StringUtility::Format(
				"Serialized data of {0} bytes reports {1} bytes, and a structure of {2}.", serializedSize, information.SerializedSize, information.AccelerationStructureSize))

			const TShared<render::GpuBuffer> deserializationData = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, dataSize / 4, inputFlags,
				GpuBufferMemory::Mapped));
			deserialized = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(GpuAccelerationStructureType::BottomLevel,
				information.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "Deserialized bottom level"));
			B3D_TEST_ASSERT(deserializationData != nullptr && deserialized != nullptr)
			if(deserializationData == nullptr || deserialized == nullptr)
				return;

			{
				const render::GpuBufferMappedScope mapping = deserializationData->Map(GpuMapOption::Write);
				B3D_TEST_ASSERT(mapping.IsValid())
				if(!mapping.IsValid())
					return;

				std::memcpy(mapping.GetMappedMemory(), data.data(), dataSize);
			}

			{
				FrameGraph graph(*context, "Deserialization graph");
				graph.ImportAccelerationStructure(deserialized);

				FrameGraphAccelerationStructurePass pass;
				pass.AddDeserialization(deserializationData, deserialized);
				graph.AddAccelerationStructurePass("Deserialize", std::move(pass), [&deserializationData, &deserialized](FrameGraphPassContext& passContext)
				{
					B3D_ENSURE(passContext.GetCommandBuffer().DeserializeAccelerationStructure(deserializationData, 0, deserialized));
				});

				fnRun(graph);
			}

			fnTrace("Deserialized", deserialized, topLevel);
		}

		// A clone of the top level structure keeps the bottom level structure of the latest build alive, after every other reference
		// to it is gone
		const TShared<GpuAccelerationStructure> topLevelClone = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::TopLevel, topLevel->GetSize(), GpuAccelerationStructureFlag::None, "Cloned top level"));
		B3D_TEST_ASSERT(topLevelClone != nullptr)
		if(topLevelClone == nullptr)
			return;

		{
			FrameGraph graph(*context, "Top level copy graph");
			graph.ImportAccelerationStructure(topLevelClone);

			const GpuAccelerationStructureCopy copy(topLevel, topLevelClone);
			FrameGraphAccelerationStructurePass pass;
			pass.AddCopy(copy);
			graph.AddAccelerationStructurePass("Top level copy", std::move(pass), [copy](FrameGraphPassContext& passContext)
			{
				B3D_ENSURE(passContext.GetCommandBuffer().CopyAccelerationStructures(TArrayView<const GpuAccelerationStructureCopy>(&copy, 1)));
			});

			fnRun(graph);
		}

		topLevel = nullptr;
		clone = nullptr;
		compacted = nullptr;
		deserialized = nullptr;
		fnTrace("Top level clone", nullptr, topLevelClone);

#if B3D_BUILD_TYPE_DEVELOPMENT
		const TShared<render::GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
		const TShared<render::GpuCommandBuffer> commands = pool->Create(render::GpuCommandBufferCreateInformation::Create("Rejected copies"));
		const TShared<GpuAccelerationStructure> unbuilt = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::BottomLevel, bottomLevelSizes.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "Unbuilt bottom level"));
		const TShared<GpuAccelerationStructure> target = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::BottomLevel, bottomLevelSizes.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "Copy target"));
		const TShared<render::GpuBuffer> serializationTarget = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, 1024, GpuBufferFlag::GpuWrite));
		B3D_TEST_ASSERT(unbuilt != nullptr && target != nullptr && serializationTarget != nullptr)
		if(unbuilt == nullptr || target == nullptr || serializationTarget == nullptr)
			return;

		serializationTarget->SetName("Serialization target");

		{
			LoggingScope logs(*this);
			logs.ExpectError("Copy 0 compacts acceleration structure 'Unbuilt bottom level', which wasn't built with GpuAccelerationStructureBuildFlag::AllowCompaction.");

			const GpuAccelerationStructureCopy copy(unbuilt, target, GpuAccelerationStructureCopyMode::Compact);
			B3D_TEST_ASSERT(!commands->CopyAccelerationStructures(TArrayView<const GpuAccelerationStructureCopy>(&copy, 1)))
		}

		{
			LoggingScope logs(*this);
			logs.ExpectError("Copy 0 copies acceleration structure 'Unbuilt bottom level' into 'Cloned top level', which is of another level.");

			const GpuAccelerationStructureCopy copy(unbuilt, topLevelClone);
			B3D_TEST_ASSERT(!commands->CopyAccelerationStructures(TArrayView<const GpuAccelerationStructureCopy>(&copy, 1)))
		}

		const u32 smallSize = 256;
		if(bottomLevelSizes.AccelerationStructureSize > smallSize)
		{
			const TShared<GpuAccelerationStructure> smallTarget = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
				GpuAccelerationStructureType::BottomLevel, smallSize, GpuAccelerationStructureFlag::None, "Small copy target"));
			B3D_TEST_ASSERT(smallTarget != nullptr)

			if(smallTarget != nullptr)
			{
				LoggingScope logs(*this);
				logs.ExpectError(StringUtility::Format("Copy 0 clones acceleration structure 'Unbuilt bottom level' of {0} bytes into 'Small copy target', which has {1}.",
					bottomLevelSizes.AccelerationStructureSize, smallSize));

				const GpuAccelerationStructureCopy copy(unbuilt, smallTarget);
				B3D_TEST_ASSERT(!commands->CopyAccelerationStructures(TArrayView<const GpuAccelerationStructureCopy>(&copy, 1)))
			}
		}

		{
			LoggingScope logs(*this);
			logs.ExpectError("Query 0 asks for the compacted size of acceleration structure 'Unbuilt bottom level', which wasn't built with GpuAccelerationStructureBuildFlag::AllowCompaction.");

			const GpuQueryId query(0);
			B3D_TEST_ASSERT(!commands->WriteAccelerationStructureQueries(TArrayView<const TShared<GpuAccelerationStructure>>(&unbuilt, 1), TArrayView<const GpuQueryId>(&query, 1),
				compactedSizes))
		}

		{
			GpuQueryPoolCreateInformation timestampPoolInformation;
			timestampPoolInformation.Type = GpuQueryType::Timestamp;
			timestampPoolInformation.PoolSize = 1;
			const TShared<GpuQueryPool> timestamps = device->CreateQueryPool(timestampPoolInformation);

			LoggingScope logs(*this);
			logs.ExpectError("Acceleration structure queries need a pool of GpuQueryType::AccelerationStructureCompactedSize or AccelerationStructureSerializedSize queries.");

			const GpuQueryId query(0);
			B3D_TEST_ASSERT(!commands->WriteAccelerationStructureQueries(TArrayView<const TShared<GpuAccelerationStructure>>(&unbuilt, 1), TArrayView<const GpuQueryId>(&query, 1),
				timestamps))
		}

		if(rayTracing.SupportsSerialization)
		{
			{
				LoggingScope logs(*this);
				logs.ExpectError("Top level acceleration structure 'Cloned top level' cannot be serialized. Only bottom level structures can.");
				B3D_TEST_ASSERT(!commands->SerializeAccelerationStructure(topLevelClone, serializationTarget))
			}

			{
				LoggingScope logs(*this);
				logs.ExpectError(StringUtility::Format("Acceleration structure 'Unbuilt bottom level' cannot be serialized at offset 4 of buffer 'Serialization target'. The offset must be "
					"inside the buffer, and a multiple of {0}.", rayTracing.SerializedDataAlignment));
				B3D_TEST_ASSERT(!commands->SerializeAccelerationStructure(unbuilt, serializationTarget, 4))
			}
		}
		else
		{
			LoggingScope logs(*this);
			logs.ExpectError("Cannot serialize acceleration structures, the GPU device doesn't support serialization.");
			B3D_TEST_ASSERT(!commands->SerializeAccelerationStructure(unbuilt, serializationTarget))
		}

		context->SubmitCommandBuffer(commands);
		device->WaitUntilIdle();
#endif
	}, "GpuRayTracingTestSuite::TestAccelerationStructureCopies", true);
}

namespace
{
	/** What a ray of TestRayTracingGeometry() is expected to read. */
	struct ExpectedGeometryHit
	{
		/** A miss. */
		ExpectedGeometryHit() = default;

		/**
		 * @param	position		Interpolated position, in the space of the mesh.
		 * @param	normal			Interpolated normal.
		 * @param	u				Interpolated U.
		 * @param	v				Interpolated V.
		 * @param	firstIndex		Index of the triangle's first vertex. The others follow it.
		 * @param	instanceId		Id of the instance the ray hits.
		 */
		ExpectedGeometryHit(const Vector3& position, const Vector3& normal, float u, float v, u32 firstIndex, u32 instanceId)
			: IsHit(true), Position(position), Normal(normal), U(u), V(v), FirstIndex(firstIndex), InstanceId(instanceId)
		{ }

		bool IsHit = false;
		Vector3 Position;
		Vector3 Normal;
		float U = 0.0f;
		float V = 0.0f;
		u32 FirstIndex = 0;
		u32 InstanceId = 0;
	};
} // namespace

void GpuRayTracingTestSuite::TestRayTracingGeometry()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	const GpuDeviceCapabilities& capabilities = device->GetCapabilities();
	const bool supportsRayTracing = capabilities.HasCapability(RSC_ACCELERATION_STRUCTURES) && capabilities.HasCapability(RSC_RAY_QUERY);

	// Shaders are resources, which are created outside of the render thread. The shaders read the mesh through the bindless heap.
	const bool readsGeometry = supportsRayTracing && device->GetBindlessHeaps() != nullptr;
	const TShared<GpuComputePipelineState> inlinePipeline = readsGeometry ? CreateTestRayTracingGeometryInlinePipeline(*device) : nullptr;
	B3D_TEST_ASSERT(!readsGeometry || inlinePipeline != nullptr)

	TShared<GpuRayTracingPipelineState> rayTracingPipeline;
	if(readsGeometry && capabilities.HasCapability(RSC_RAY_TRACING_PIPELINE))
	{
		UnorderedMap<String, TShared<GpuProgram>> programs = CreateTestRayTracingPrograms(*device, "RayTracingGeometryPipeline");
		B3D_TEST_ASSERT(programs.size() == 3)
		if(programs.size() == 3)
		{
			GpuRayTracingPipelineStateCreateInformation information;
			information.RayGenerationPrograms.push_back(programs["TraceGeometryRays"]);
			information.MissPrograms.push_back(programs["MissGeometry"]);
			information.HitGroups.push_back(GpuRayTracingHitGroup(programs["ReadGeometry"]));

			rayTracingPipeline = device->CreateGpuRayTracingPipelineState(information);
			B3D_TEST_ASSERT(rayTracingPipeline != nullptr)
		}
	}

	LoggingScope logs(*this);
	logs.IgnoreWarning("Shader binding tables are in system memory");
	if(supportsRayTracing)
	{
		logs.ExpectWarning("has vertices or indices in formats ray tracing doesn't support");
	}

	GetRenderThread().PostCommand([this, &device, supportsRayTracing, &inlinePipeline, &rayTracingPipeline]()
	{
		// Two triangles at Z = 5, and a line list sub-mesh between them. Each vertex has its own normal and texture coordinates. The mesh is
		// converted to the formats ray tracing geometry needs, which pack the normals into 8 bits per component.
		const Vector3 positions[] = { Vector3(0.0f, 0.0f, 5.0f), Vector3(1.0f, 0.0f, 5.0f), Vector3(0.0f, 1.0f, 5.0f),
			Vector3(2.0f, 0.0f, 5.0f), Vector3(3.0f, 0.0f, 5.0f), Vector3(2.0f, 1.0f, 5.0f) };
		const Vector3 normals[] = { Vector3(1.0f, 0.0f, 0.0f), Vector3(0.0f, 1.0f, 0.0f), Vector3(0.0f, 0.0f, 1.0f),
			Vector3(1.0f, 0.0f, 0.0f), Vector3(0.0f, 1.0f, 0.0f), Vector3(0.0f, 0.0f, 1.0f) };
		const Vector2 uvs[] = { Vector2(0.0f, 0.0f), Vector2(1.0f, 0.0f), Vector2(0.0f, 1.0f), Vector2(0.5f, 0.5f), Vector2(1.0f, 0.5f), Vector2(0.5f, 1.0f) };

		TInlineArray<VertexElement, 8> vertexElements;
		vertexElements.Add(VertexElement(VET_FLOAT3, VES_POSITION));
		vertexElements.Add(VertexElement(VET_FLOAT3, VES_NORMAL));
		vertexElements.Add(VertexElement(VET_FLOAT2, VES_TEXCOORD));

		// Fills mesh data with the vertices above in @p vertexDescription, and indices of @p indexType
		const auto fnCreateMeshData = [&](const TShared<VertexDescription>& vertexDescription, IndexType indexType)
		{
			const TShared<MeshData> meshData = B3DMakeShared<MeshData>(6, 6, vertexDescription, indexType);
			meshData->SetVertexData(VES_POSITION, (void*)positions, sizeof(positions));
			meshData->SetVertexData(VES_NORMAL, (void*)normals, sizeof(normals));
			meshData->SetVertexData(VES_TEXCOORD, (void*)uvs, sizeof(uvs));

			for(u32 index = 0; index < 6; index++)
			{
				if(indexType == IT_32BIT)
					meshData->GetIndices32()[index] = index;
				else
					meshData->GetIndices16()[index] = (u16)index;
			}

			return meshData;
		};

		const TShared<VertexDescription> floatDescription = B3DMakeShared<VertexDescription>(vertexElements);
		const TShared<MeshData> meshData = RendererMeshData::Convert(fnCreateMeshData(floatDescription, IT_32BIT));

		MeshCreateInformation meshInformation;
		meshInformation.Name = "Ray traced mesh";
		meshInformation.SubMeshes = { SubMesh(0, 3, DOT_TRIANGLE_LIST), SubMesh(0, 2, DOT_LINE_LIST), SubMesh(3, 3, DOT_TRIANGLE_LIST) };
		B3D_TEST_ASSERT(meshInformation.Flags.IsSet(MeshFlag::SupportsRayTracing))

		const TShared<render::Mesh> mesh = render::Mesh::Create(meshInformation, meshData);
		const TShared<render::Mesh> plainMesh = render::Mesh::Create(meshData, MeshFlag::Static);

		const TShared<render::GpuBuffer> vertexBuffer = mesh->GetVertexData()->GetBuffer(0);
		const GpuBufferFlags meshBufferFlags = vertexBuffer->GetInformation().Flags;

		// A mesh without the flag, or on a device without acceleration structures, costs nothing extra
		B3D_TEST_ASSERT(!plainMesh->SupportsRayTracing() && plainMesh->GetOrCreateRayTracingGeometry() == nullptr)
		B3D_TEST_ASSERT(!plainMesh->GetIndexBuffer()->GetInformation().Flags.IsSet(GpuBufferFlag::AccelerationStructureInput))
		B3D_TEST_ASSERT(mesh->SupportsRayTracing() == supportsRayTracing && meshBufferFlags.IsSet(GpuBufferFlag::AccelerationStructureInput) == supportsRayTracing)
		if(!supportsRayTracing)
		{
			B3D_TEST_ASSERT(mesh->GetOrCreateRayTracingGeometry() == nullptr)
			return;
		}

		B3D_TEST_ASSERT(mesh->GetIndexBuffer()->GetInformation().Flags.IsSet(GpuBufferFlag::AccelerationStructureInput))
		B3D_TEST_ASSERT(meshBufferFlags.IsSet(GpuBufferFlag::Bindless) == (device->GetBindlessHeaps() != nullptr))

		// Meshes with 16-bit indices, or vertex attributes in other formats, have no geometry
		// Meshes with 16-bit indices, or vertex attributes in other formats, don't support ray tracing, and their buffers cost nothing extra
		const TShared<MeshData> shortIndexData = RendererMeshData::Convert(fnCreateMeshData(floatDescription, IT_16BIT));
		const TShared<MeshData> floatNormalData = fnCreateMeshData(floatDescription, IT_32BIT);
		B3D_TEST_ASSERT(RayTracingGeometry::IsSupportedFormat(*meshData->GetVertexDescription(), meshData->GetIndexType()))
		B3D_TEST_ASSERT(!RayTracingGeometry::IsSupportedFormat(*shortIndexData->GetVertexDescription(), shortIndexData->GetIndexType()))
		B3D_TEST_ASSERT(!RayTracingGeometry::IsSupportedFormat(*floatNormalData->GetVertexDescription(), floatNormalData->GetIndexType()))

		for(const TShared<MeshData>& unsupportedData : { shortIndexData, floatNormalData })
		{
			const TShared<render::Mesh> unsupportedMesh = render::Mesh::Create(meshInformation, unsupportedData);
			B3D_TEST_ASSERT(!unsupportedMesh->SupportsRayTracing() && unsupportedMesh->GetOrCreateRayTracingGeometry() == nullptr)
			B3D_TEST_ASSERT(!unsupportedMesh->GetIndexBuffer()->GetInformation().Flags.IsSet(GpuBufferFlag::AccelerationStructureInput))
		}

		// A mesh without triangles has no geometry, and stops supporting ray tracing once that is known
		MeshCreateInformation lineInformation = meshInformation;
		lineInformation.SubMeshes = { SubMesh(0, 2, DOT_LINE_LIST) };
		const TShared<render::Mesh> lineMesh = render::Mesh::Create(lineInformation, meshData);
		B3D_TEST_ASSERT(lineMesh->SupportsRayTracing() && lineMesh->GetOrCreateRayTracingGeometry() == nullptr && !lineMesh->SupportsRayTracing())

		const TShared<RayTracingGeometry> geometry = mesh->GetOrCreateRayTracingGeometry();
		B3D_TEST_ASSERT(geometry != nullptr && geometry == mesh->GetOrCreateRayTracingGeometry())
		if(geometry == nullptr)
			return;

		B3D_TEST_ASSERT(!geometry->IsBuilt() && geometry->GetAccelerationStructure() != nullptr)

		// The line list has no geometry
		const TArrayView<const u32> geometryIndices = geometry->GetSubMeshGeometryIndices();
		B3D_TEST_ASSERT(geometryIndices.Size() == 3 && geometryIndices[0] == 0 && geometryIndices[1] == ~0u && geometryIndices[2] == 1)

		const TArrayView<const RayTracingGeometryLayout> layouts = geometry->GetGeometryLayouts();
		B3D_TEST_ASSERT(layouts.Size() == 2)
		if(layouts.Size() != 2)
			return;

		B3D_TEST_ASSERT(layouts[0].FirstIndex == 0 && layouts[1].FirstIndex == 3)
		// The converted mesh has positions, normals and texture coordinates in streams of their own
		const TShared<render::GpuBuffer> normalBuffer = mesh->GetVertexData()->GetBuffer(1);
		const TShared<render::GpuBuffer> uvBuffer = mesh->GetVertexData()->GetBuffer(2);
		B3D_TEST_ASSERT(layouts[1].Position.Offset == 0 && layouts[1].Position.Stride == 12 && layouts[1].Normal.Offset == 0 && layouts[1].Normal.Stride == 4 &&
			layouts[1].Uv.Offset == 0 && layouts[1].Uv.Stride == 8)
		B3D_TEST_ASSERT(layouts[1].Position.BufferIndex == vertexBuffer->GetBindlessIndex() && layouts[1].Normal.BufferIndex == normalBuffer->GetBindlessIndex() &&
			layouts[1].Uv.BufferIndex == uvBuffer->GetBindlessIndex())

		// Only the positions are an acceleration structure input
		B3D_TEST_ASSERT(!normalBuffer->GetInformation().Flags.IsSet(GpuBufferFlag::AccelerationStructureInput) &&
			!uvBuffer->GetInformation().Flags.IsSet(GpuBufferFlag::AccelerationStructureInput))

		// The mesh has no tangents, so they come from the default value every vertex shares
		B3D_TEST_ASSERT(layouts[1].Tangent.Stride == 0 && layouts[1].Tangent.BufferIndex != layouts[1].Position.BufferIndex)

		// The mesh's initial contents are written through the transfer queue
		device->GetTransferQueue().SubmitAllQueuedTransfers();
		device->WaitUntilIdle();

		// Instance ids index a table with the layouts of each instance's geometries, from the id on
		RayTracingScene scene(*device, "Test scene");
		const u32 firstSlot = scene.AddInstance(RayTracingGeometryInstance(geometry, Matrix4::kIdentity, 0));
		const u32 secondSlot = scene.AddInstance(RayTracingGeometryInstance(geometry, Matrix4::Translation(Vector3(0.0f, 10.0f, 0.0f)), 2));
		B3D_TEST_ASSERT(scene.GetInstanceCount() == 2 && scene.GetAccelerationStructure() == nullptr)

		const Vector4 rayOrigins[] = { Vector4(0.25f, 0.25f, 0.0f, 0.0f), Vector4(2.25f, 0.25f, 0.0f, 0.0f), Vector4(2.25f, 10.25f, 0.0f, 0.0f),
			Vector4(0.25f, 20.25f, 0.0f, 0.0f) };
		static constexpr u32 kRayCount = sizeof(rayOrigins) / sizeof(rayOrigins[0]);

		const TShared<render::GpuBuffer> rayBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(Vector4), kRayCount,
			GpuBufferFlag::None, GpuBufferMemory::Mapped));
		const TShared<render::GpuBuffer> layoutBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(RayTracingGeometryLayout), 4,
			GpuBufferFlag::None, GpuBufferMemory::Mapped));
		const TShared<render::GpuBuffer> hitBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(GeometryHit), kRayCount,
			GpuBufferFlag::GpuWrite));
		const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(kRayCount * sizeof(GeometryHit)));
		B3D_TEST_ASSERT(rayBuffer != nullptr && layoutBuffer != nullptr && hitBuffer != nullptr && readback != nullptr)
		if(rayBuffer == nullptr || layoutBuffer == nullptr || hitBuffer == nullptr || readback == nullptr)
			return;

		{
			const render::GpuBufferMappedScope rayMapping = rayBuffer->Map(GpuMapOption::Write);
			const render::GpuBufferMappedScope layoutMapping = layoutBuffer->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(rayMapping.IsValid() && layoutMapping.IsValid())
			if(!rayMapping.IsValid() || !layoutMapping.IsValid())
				return;

			std::memcpy(rayMapping.GetMappedMemory(), rayOrigins, sizeof(rayOrigins));

			RayTracingGeometryLayout* layoutTable = static_cast<RayTracingGeometryLayout*>(layoutMapping.GetMappedMemory());
			for(u32 instanceId : { 0u, 2u })
				std::memcpy(&layoutTable[instanceId], layouts.data(), 2 * sizeof(RayTracingGeometryLayout));
		}

		TShared<render::GpuShaderBindingTable> table;
		if(rayTracingPipeline != nullptr)
		{
			GpuShaderBindingTableCreateInformation tableInformation;
			tableInformation.Pipeline = rayTracingPipeline;
			tableInformation.RayGenerationRecords.push_back(0);
			tableInformation.MissRecords.push_back(0);
			tableInformation.HitGroupRecords.push_back(0);

			table = device->CreateGpuShaderBindingTable(tableInformation);
			B3D_TEST_ASSERT(table != nullptr)
		}

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		TShared<GpuAccelerationStructure> previousTopLevel;
		bool compactBeforeBuild = false;

		// Builds the scene in a graph that traces the rays inline, then traces them through the pipeline in a second graph, and checks what
		// each read. @p buildPassCount is the number of passes the scene build, and the compaction before it if compactBeforeBuild is true,
		// are expected to add.
		const auto fnTrace = [&](const char* name, std::initializer_list<ExpectedGeometryHit> expectedHits, u32 buildPassCount)
		{
			FrameGraph graph(*context, "Ray tracing geometry graph");
			if(compactBeforeBuild)
				RayTracingManager::Instance().Update(graph);

			scene.Build(graph);
			graph.ImportBuffer(hitBuffer);
			graph.ImportBuffer(readback);

			// The inline trace reads the top level structure the build exported
			u32 tracePassCount = 0;
			if(inlinePipeline != nullptr)
			{
				const TShared<render::GpuParameterSet> parameterSet = context->GetParameterSetPool().Create(inlinePipeline->GetParameterLayout()->GetSet(0), 0);
				B3D_TEST_ASSERT(parameterSet->SetAccelerationStructure("Scene", scene.GetAccelerationStructure()))
				parameterSet->SetStorageBuffer("RayOrigins", rayBuffer);
				parameterSet->SetStorageBuffer("Layouts", layoutBuffer);
				parameterSet->SetStorageBuffer("Hits", hitBuffer);

				FrameGraphComputePass pass;
				pass.AddParameterSet(parameterSet);
				graph.AddComputePass("Trace inline", std::move(pass), [parameterSet, &inlinePipeline](FrameGraphPassContext& passContext)
				{
					render::GpuCommandBuffer& commands = passContext.GetCommandBuffer();
					commands.SetGpuComputePipelineState(inlinePipeline);
					commands.SetGpuParameterSet(parameterSet);
					commands.DispatchCompute(kRayCount);
				});

				FrameGraphCopyPass copyPass;
				copyPass.AddSource(hitBuffer);
				copyPass.AddDestination(readback);
				graph.AddCopyPass("Read hits", std::move(copyPass), [source = hitBuffer, destination = readback](FrameGraphPassContext& passContext)
				{
					passContext.GetCommandBuffer().CopyBufferToBuffer(source, destination, 0, 0, kRayCount * sizeof(GeometryHit));
				});

				tracePassCount = 2;
			}

			graph.Compile();
			graph.Execute();
			device->WaitUntilIdle();

			B3D_TEST_ASSERT_MSG(graph.GetStatistics().PassCount == buildPassCount + tracePassCount, StringUtility::Format("{0}: {1} passes, expected {2}.", name,
				graph.GetStatistics().PassCount, buildPassCount + tracePassCount))

			const auto fnCheckHits = [&](const char* mode)
			{
				const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
				B3D_TEST_ASSERT(mapping.IsValid())
				if(!mapping.IsValid())
					return;

				const GeometryHit* hits = static_cast<const GeometryHit*>(mapping.GetMappedMemory());
				u32 rayIndex = 0;
				for(const ExpectedGeometryHit& expected : expectedHits)
				{
					const GeometryHit& actual = hits[rayIndex];
					const String message = StringUtility::Format("{0}, {1}, ray {2}: hit {3}, position ({4}, {5}, {6}), normal ({7}, {8}, {9}), uv ({10}, {11}), "
						"indices ({12}, {13}, {14}), instance id {15}.", name, mode, rayIndex, actual.IsHit, actual.Position.X, actual.Position.Y, actual.Position.Z,
						actual.Normal.X, actual.Normal.Y, actual.Normal.Z, actual.U, actual.V, actual.Indices[0], actual.Indices[1], actual.Indices[2], actual.InstanceId);

					// Normals are stored in 8 bits per component, so each component can be off by up to 2 / 255
					static constexpr float kTolerance = 1e-4f;
					static constexpr float kNormalTolerance = 2e-2f;
					B3D_TEST_ASSERT_MSG((actual.IsHit != 0.0f) == expected.IsHit, message)
					if(expected.IsHit)
					{
						B3D_TEST_ASSERT_MSG(actual.Position.Distance(expected.Position) < kTolerance && actual.Normal.Distance(expected.Normal) < kNormalTolerance, message)
						B3D_TEST_ASSERT_MSG(std::abs(actual.U - expected.U) < kTolerance && std::abs(actual.V - expected.V) < kTolerance, message)
						B3D_TEST_ASSERT_MSG(actual.Indices[0] == expected.FirstIndex && actual.Indices[1] == expected.FirstIndex + 1 && actual.Indices[2] == expected.FirstIndex + 2, message)
						B3D_TEST_ASSERT_MSG(actual.InstanceId == expected.InstanceId, message)
					}

					rayIndex++;
				}
			};

			if(inlinePipeline != nullptr)
				fnCheckHits("inline");

			device->EndFrame();

			// Closest hit programs read the same values, in a later graph that traces against the structure at rest
			if(table == nullptr)
				return;

			FrameGraph pipelineGraph(*context, "Ray tracing geometry pipeline graph");
			pipelineGraph.ImportBuffer(hitBuffer);
			pipelineGraph.ImportBuffer(readback);

			const TShared<render::GpuParameterSet> parameterSet = context->GetParameterSetPool().Create(rayTracingPipeline->GetParameterLayout()->GetSet(0), 0);
			B3D_TEST_ASSERT(parameterSet->SetAccelerationStructure("Scene", scene.GetAccelerationStructure()))
			parameterSet->SetStorageBuffer("RayOrigins", rayBuffer);
			parameterSet->SetStorageBuffer("Layouts", layoutBuffer);
			parameterSet->SetStorageBuffer("Hits", hitBuffer);

			FrameGraphComputePass pass;
			pass.AddParameterSet(parameterSet);
			pipelineGraph.AddComputePass("Trace through the pipeline", std::move(pass), [this, parameterSet, &table](FrameGraphPassContext& passContext)
			{
				render::GpuCommandBuffer& commands = passContext.GetCommandBuffer();
				commands.SetGpuParameterSet(parameterSet);
				commands.DispatchRays(table, 0, kRayCount, 1);

				// The hit programs read the mesh buffers through the bindless heap
				B3D_TEST_ASSERT(commands.ReadsBindlessResources())
			});

			FrameGraphCopyPass copyPass;
			copyPass.AddSource(hitBuffer);
			copyPass.AddDestination(readback);
			pipelineGraph.AddCopyPass("Read hits", std::move(copyPass), [source = hitBuffer, destination = readback](FrameGraphPassContext& passContext)
			{
				passContext.GetCommandBuffer().CopyBufferToBuffer(source, destination, 0, 0, kRayCount * sizeof(GeometryHit));
			});

			pipelineGraph.Compile();
			pipelineGraph.Execute();
			device->WaitUntilIdle();

			fnCheckHits("pipeline");
			device->EndFrame();
		};

		const Vector3 interpolatedNormal(0.5f, 0.25f, 0.25f);
		const ExpectedGeometryHit miss = ExpectedGeometryHit();

		// The first build adds a pass for the bottom level structure, one that queries its compacted size, and one for the top level
		// structure
		fnTrace("First build", { ExpectedGeometryHit(Vector3(0.25f, 0.25f, 5.0f), interpolatedNormal, 0.25f, 0.25f, 0, 0),
			ExpectedGeometryHit(Vector3(2.25f, 0.25f, 5.0f), interpolatedNormal, 0.625f, 0.625f, 3, 0),
			ExpectedGeometryHit(Vector3(2.25f, 0.25f, 5.0f), interpolatedNormal, 0.625f, 0.625f, 3, 2), miss }, 3);

		B3D_TEST_ASSERT(geometry->IsBuilt() && scene.GetAccelerationStructure() != nullptr)
		B3D_TEST_ASSERT(scene.GetAccelerationStructure() == nullptr || scene.GetAccelerationStructure()->GetType() == GpuAccelerationStructureType::TopLevel)
		previousTopLevel = scene.GetAccelerationStructure();

		// Nothing changed, so the build adds no passes, and so no scratch or instance memory
		fnTrace("Unchanged", { ExpectedGeometryHit(Vector3(0.25f, 0.25f, 5.0f), interpolatedNormal, 0.25f, 0.25f, 0, 0),
			ExpectedGeometryHit(Vector3(2.25f, 0.25f, 5.0f), interpolatedNormal, 0.625f, 0.625f, 3, 0),
			ExpectedGeometryHit(Vector3(2.25f, 0.25f, 5.0f), interpolatedNormal, 0.625f, 0.625f, 3, 2), miss }, 0);

		// A moved instance rebuilds only the top level structure, in place
		scene.SetInstanceTransform(secondSlot, Matrix4::Translation(Vector3(0.0f, 20.0f, 0.0f)));
		fnTrace("Moved", { ExpectedGeometryHit(Vector3(0.25f, 0.25f, 5.0f), interpolatedNormal, 0.25f, 0.25f, 0, 0),
			ExpectedGeometryHit(Vector3(2.25f, 0.25f, 5.0f), interpolatedNormal, 0.625f, 0.625f, 3, 0), miss,
			ExpectedGeometryHit(Vector3(0.25f, 0.25f, 5.0f), interpolatedNormal, 0.25f, 0.25f, 0, 2) }, 1);
		B3D_TEST_ASSERT(scene.GetAccelerationStructure() == previousTopLevel)

		// A removed instance's slot is reused by the next one
		scene.RemoveInstance(firstSlot);
		B3D_TEST_ASSERT(scene.GetInstanceCount() == 1)
		fnTrace("Removed", { miss, miss, miss, ExpectedGeometryHit(Vector3(0.25f, 0.25f, 5.0f), interpolatedNormal, 0.25f, 0.25f, 0, 2) }, 1);
		B3D_TEST_ASSERT(scene.AddInstance(RayTracingGeometryInstance(geometry, Matrix4::kIdentity, 0)) == firstSlot)

		// Builds the other scene alone, and checks the number of passes its build adds
		const auto fnBuildOtherScene = [&](const char* name, RayTracingScene& otherScene, u32 buildPassCount)
		{
			FrameGraph graph(*context, "Other ray tracing scene graph");
			otherScene.Build(graph);
			graph.Compile();
			graph.Execute();
			device->WaitUntilIdle();

			B3D_TEST_ASSERT_MSG(graph.GetStatistics().PassCount == buildPassCount, StringUtility::Format("{0}: {1} passes, expected {2}.", name,
				graph.GetStatistics().PassCount, buildPassCount))
		};

		// A second scene with the built geometry builds only its top level structure
		RayTracingScene otherScene(*device, "Other test scene");
		otherScene.AddInstance(RayTracingGeometryInstance(geometry, Matrix4::kIdentity, 0));
		fnBuildOtherScene("Other scene", otherScene, 1);

		// Rewrites the mesh. Its buffers are bindless, so the write waits for the GPU and warns about it.
		const auto fnRewriteMesh = [&]()
		{
			LoggingScope logs(*this);
#if B3D_BUILD_TYPE_DEVELOPMENT
			if(device->GetBindlessHeaps() != nullptr)
			{
				logs.ExpectWarning("Overwriting the bindless buffer 'Ray traced mesh indices'.");
				for(u32 streamIndex = 0; streamIndex < 3; streamIndex++)
					logs.ExpectWarning(StringUtility::Format("Overwriting the bindless buffer 'Ray traced mesh vertices {0}'.", streamIndex));
			}
#endif

			mesh->WriteData(*meshData);
			device->GetTransferQueue().SubmitAllQueuedTransfers();
			device->WaitUntilIdle();
		};

		// A write to the mesh rebuilds its bottom level structure, and the top level structure with it
		fnRewriteMesh();
		B3D_TEST_ASSERT(!geometry->IsBuilt())
		fnTrace("Rewritten", { ExpectedGeometryHit(Vector3(0.25f, 0.25f, 5.0f), interpolatedNormal, 0.25f, 0.25f, 0, 0),
			ExpectedGeometryHit(Vector3(2.25f, 0.25f, 5.0f), interpolatedNormal, 0.625f, 0.625f, 3, 0), miss,
			ExpectedGeometryHit(Vector3(0.25f, 0.25f, 5.0f), interpolatedNormal, 0.25f, 0.25f, 0, 2) }, 3);

		// The first scene built the geometry both scenes wait for, so the second one only rebuilds its top level structure over it, once
		fnBuildOtherScene("Other scene after the rewrite", otherScene, 1);
		fnBuildOtherScene("Other scene unchanged", otherScene, 0);

		// More instances than the top level structure has room for replace it with a larger one
		for(u32 instanceIndex = 0; instanceIndex < 20; instanceIndex++)
			scene.AddInstance(RayTracingGeometryInstance(geometry, Matrix4::Translation(Vector3(0.0f, 100.0f + instanceIndex * 10.0f, 0.0f)), 0));

		fnTrace("Grown", { ExpectedGeometryHit(Vector3(0.25f, 0.25f, 5.0f), interpolatedNormal, 0.25f, 0.25f, 0, 0),
			ExpectedGeometryHit(Vector3(2.25f, 0.25f, 5.0f), interpolatedNormal, 0.625f, 0.625f, 3, 0), miss,
			ExpectedGeometryHit(Vector3(0.25f, 0.25f, 5.0f), interpolatedNormal, 0.25f, 0.25f, 0, 2) }, 1);
		B3D_TEST_ASSERT(scene.GetAccelerationStructure() != previousTopLevel && scene.GetInstanceCount() == 22)

		// Vertices with only positions read the default normal and texture coordinates, from one value every vertex shares
		TInlineArray<VertexElement, 8> positionElements;
		positionElements.Add(VertexElement(VET_FLOAT3, VES_POSITION));

		const TShared<MeshData> positionMeshData = B3DMakeShared<MeshData>(6, 6, B3DMakeShared<VertexDescription>(positionElements), IT_32BIT);
		positionMeshData->SetVertexData(VES_POSITION, (void*)positions, sizeof(positions));
		for(u32 index = 0; index < 6; index++)
			positionMeshData->GetIndices32()[index] = index;

		const TShared<render::Mesh> positionMesh = render::Mesh::Create(meshInformation, positionMeshData);
		const TShared<RayTracingGeometry> positionGeometry = positionMesh->GetOrCreateRayTracingGeometry();
		B3D_TEST_ASSERT(positionGeometry != nullptr && positionGeometry->GetGeometryLayouts().Size() == 2)
		if(positionGeometry == nullptr || positionGeometry->GetGeometryLayouts().Size() != 2)
			return;

		const RayTracingGeometryLayout& positionLayout = positionGeometry->GetGeometryLayouts()[0];
		B3D_TEST_ASSERT(positionLayout.Normal.Stride == 0 && positionLayout.Tangent.Stride == 0 && positionLayout.Uv.Stride == 0)
		B3D_TEST_ASSERT(positionLayout.Normal.BufferIndex == positionLayout.Uv.BufferIndex && positionLayout.Normal.Offset != positionLayout.Uv.Offset)
		B3D_TEST_ASSERT((positionLayout.Normal.BufferIndex != kGpuBindlessInvalidIndex) == (device->GetBindlessHeaps() != nullptr))

		// Every geometry reads its defaults from the same buffer
		B3D_TEST_ASSERT(positionLayout.Normal.BufferIndex == layouts[1].Tangent.BufferIndex)

		device->GetTransferQueue().SubmitAllQueuedTransfers();
		device->WaitUntilIdle();

		{
			const render::GpuBufferMappedScope layoutMapping = layoutBuffer->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(layoutMapping.IsValid())
			if(!layoutMapping.IsValid())
				return;

			std::memcpy(layoutMapping.GetMappedMemory(), positionGeometry->GetGeometryLayouts().data(), 2 * sizeof(RayTracingGeometryLayout));
		}

		// The new geometry adds a pass for its bottom level structure, and one that queries its compacted size
		const Vector3 defaultNormal(0.0f, 0.0f, 1.0f);
		scene.UpdateInstance(firstSlot, RayTracingGeometryInstance(positionGeometry, Matrix4::kIdentity, 0));
		const std::initializer_list<ExpectedGeometryHit> defaultAttributeHits = { ExpectedGeometryHit(Vector3(0.25f, 0.25f, 5.0f), defaultNormal, 0.0f, 0.0f, 0, 0),
			ExpectedGeometryHit(Vector3(2.25f, 0.25f, 5.0f), defaultNormal, 0.0f, 0.0f, 3, 0), miss,
			ExpectedGeometryHit(Vector3(0.25f, 0.25f, 5.0f), interpolatedNormal, 0.25f, 0.25f, 0, 2) };
		fnTrace("Default attributes", defaultAttributeHits, 3);

		// Compaction copies both geometries into smaller structures, using the queries of their latest builds, in one pass. The scenes
		// take the new structures and rebuild their top level structures over them, and rays hit the same triangles.
		const TShared<GpuAccelerationStructure> uncompacted = geometry->GetAccelerationStructure();
		const TShared<GpuAccelerationStructure> positionUncompacted = positionGeometry->GetAccelerationStructure();
		const u32 geometryVersion = geometry->GetVersion();
		const u32 buildSize = uncompacted->GetSize();
		compactBeforeBuild = true;
		fnTrace("Compacted", defaultAttributeHits, 2);

		const TShared<GpuAccelerationStructure> compacted = geometry->GetAccelerationStructure();
		B3D_TEST_ASSERT_MSG(compacted != uncompacted && compacted->GetSize() < buildSize && compacted->GetBuildFlags().IsSet(GpuAccelerationStructureBuildFlag::AllowCompaction),
			StringUtility::Format("Compacted from {0} to {1} bytes.", buildSize, compacted->GetSize()))
		B3D_TEST_ASSERT(geometry->GetVersion() == geometryVersion + 1)
		B3D_TEST_ASSERT(positionGeometry->GetAccelerationStructure() != positionUncompacted &&
			positionGeometry->GetAccelerationStructure()->GetSize() < positionUncompacted->GetSize())

		// Each build is compacted once
		fnTrace("Compacted and unchanged", defaultAttributeHits, 0);
		B3D_TEST_ASSERT(geometry->GetAccelerationStructure() == compacted)

		// The other scene has an instance of the geometry, so it rebuilds its top level structure over the compacted one
		fnBuildOtherScene("Other scene after compaction", otherScene, 1);

		// A compacted structure is too small for a build, so a rebuild gets a structure of full size, and is compacted again later
		fnRewriteMesh();
		fnTrace("Rewritten after compaction", defaultAttributeHits, 3);
		B3D_TEST_ASSERT(geometry->GetAccelerationStructure()->GetSize() == buildSize)

		fnTrace("Compacted again", defaultAttributeHits, 2);
		B3D_TEST_ASSERT(geometry->GetAccelerationStructure()->GetSize() == compacted->GetSize())

		// Adds a graph with only a compaction, and checks the number of passes it adds
		const auto fnCompact = [&](const char* name, u32 passCount)
		{
			FrameGraph graph(*context, "Ray tracing geometry compaction graph");
			RayTracingManager::Instance().Update(graph);
			graph.Compile();
			graph.Execute();
			device->WaitUntilIdle();

			B3D_TEST_ASSERT_MSG(graph.GetStatistics().PassCount == passCount, StringUtility::Format("{0}: {1} passes, expected {2}.", name,
				graph.GetStatistics().PassCount, passCount))
		};

		// A geometry destroyed with its query pending is left out
		{
			const TShared<render::Mesh> droppedMesh = render::Mesh::Create(meshInformation, meshData);
			const TShared<RayTracingGeometry> droppedGeometry = droppedMesh->GetOrCreateRayTracingGeometry();
			B3D_TEST_ASSERT(droppedGeometry != nullptr)
			device->GetTransferQueue().SubmitAllQueuedTransfers();
			device->WaitUntilIdle();

			RayTracingScene droppedScene(*device, "Dropped test scene");
			droppedScene.AddInstance(RayTracingGeometryInstance(droppedGeometry, Matrix4::kIdentity, 0));
			fnBuildOtherScene("Dropped geometry", droppedScene, 3);
		}

		fnCompact("Dropped geometry compaction", 0);

		// Geometry created while compaction is off builds without the query, and keeps its structure
		B3D_TEST_ASSERT(gRenderRayTracingCompaction.Set(false))
		{
			const TShared<render::Mesh> uncompactedMesh = render::Mesh::Create(meshInformation, meshData);
			const TShared<RayTracingGeometry> uncompactedGeometry = uncompactedMesh->GetOrCreateRayTracingGeometry();
			B3D_TEST_ASSERT(uncompactedGeometry != nullptr)
			device->GetTransferQueue().SubmitAllQueuedTransfers();
			device->WaitUntilIdle();

			RayTracingScene uncompactedScene(*device, "Uncompacted test scene");
			uncompactedScene.AddInstance(RayTracingGeometryInstance(uncompactedGeometry, Matrix4::kIdentity, 0));
			fnBuildOtherScene("Without compaction", uncompactedScene, 2);

			const TShared<GpuAccelerationStructure> structure = uncompactedGeometry->GetAccelerationStructure();
			fnCompact("Without compaction", 0);
			B3D_TEST_ASSERT(uncompactedGeometry->GetAccelerationStructure() == structure && !structure->GetBuildFlags().IsSet(GpuAccelerationStructureBuildFlag::AllowCompaction))
		}

		gRenderRayTracingCompaction.Set(gRenderRayTracingCompaction.GetDefault());
	}, "GpuRayTracingTestSuite::TestRayTracingGeometry", true);
}

namespace
{
	/**
	 * Returns the pipeline of the RayTracingPipeline test shader: ray generation programs TraceTestRays and WriteIndices, miss programs MissA
	 * and MissB, and hit groups of ClosestHitA, ClosestHitB and ClosestHitC, in that order.
	 */
	GpuRayTracingPipelineStateCreateInformation GetTestPipelineInformation(UnorderedMap<String, TShared<GpuProgram>>& programs)
	{
		GpuRayTracingPipelineStateCreateInformation information;
		information.RayGenerationPrograms.push_back(programs["TraceTestRays"]);
		information.RayGenerationPrograms.push_back(programs["WriteIndices"]);
		information.MissPrograms.push_back(programs["MissA"]);
		information.MissPrograms.push_back(programs["MissB"]);
		information.HitGroups.push_back(GpuRayTracingHitGroup(programs["ClosestHitA"]));
		information.HitGroups.push_back(GpuRayTracingHitGroup(programs["ClosestHitB"]));
		information.HitGroups.push_back(GpuRayTracingHitGroup(programs["ClosestHitC"]));

		return information;
	}
} // namespace

void GpuRayTracingTestSuite::TestRayTracingPipelineCreation()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	const GpuDeviceCapabilities& capabilities = device->GetCapabilities();
	if(!capabilities.HasCapability(RSC_RAY_TRACING_PIPELINE))
	{
		{
			LoggingScope logs(*this);
			logs.ExpectError("Cannot create a ray tracing pipeline, the GPU device doesn't support ray tracing pipelines.");
			B3D_TEST_ASSERT(device->CreateGpuRayTracingPipelineState(GpuRayTracingPipelineStateCreateInformation()) == nullptr)
		}

		{
			LoggingScope logs(*this);
			logs.ExpectError("Cannot create a shader binding table, the GPU device doesn't support ray tracing pipelines.");
			B3D_TEST_ASSERT(device->CreateGpuShaderBindingTable(GpuShaderBindingTableCreateInformation()) == nullptr)
		}

		GetRenderThread().PostCommand([this, &device]()
		{
			const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
			const TShared<render::GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
			const TShared<render::GpuCommandBuffer> commands = pool->Create(render::GpuCommandBufferCreateInformation::Create("Unsupported ray dispatch"));

			{
				LoggingScope logs(*this);
				logs.ExpectError("Cannot dispatch rays, the GPU device doesn't support ray tracing pipelines.");
				B3D_TEST_ASSERT(!commands->DispatchRays(nullptr, 0, 1, 1))
			}

			context->SubmitCommandBuffer(commands);
			device->WaitUntilIdle();
		}, "GpuRayTracingTestSuite::TestRayTracingPipelineCreation", true);

		return;
	}

	// Shaders are resources, which are created outside of the render thread
	UnorderedMap<String, TShared<GpuProgram>> programs = CreateTestRayTracingPrograms(*device, "RayTracingPipeline");
	UnorderedMap<String, TShared<GpuProgram>> otherPrograms = CreateTestRayTracingPrograms(*device, "RayTracingOtherParameters");
	UnorderedMap<String, TShared<GpuProgram>> otherGroupPrograms = CreateTestRayTracingPrograms(*device, "RayTracingOtherGroup");
	bool areProgramsCreated = true;
	const auto fnCheckPrograms = [this, &areProgramsCreated](UnorderedMap<String, TShared<GpuProgram>>& shaderPrograms, std::initializer_list<const char*> entryPoints)
	{
		for(const char* entryPoint : entryPoints)
		{
			const auto found = shaderPrograms.find(entryPoint);
			const bool isCreated = found != shaderPrograms.end() && found->second != nullptr && found->second->IsCompiled();
			B3D_TEST_ASSERT_MSG(isCreated, StringUtility::Format("Program {0} wasn't created.", entryPoint))
			areProgramsCreated &= isCreated;
		}
	};

	fnCheckPrograms(programs, { "TraceTestRays", "WriteIndices", "MissA", "MissB", "ClosestHitA", "ClosestHitB", "ClosestHitC" });
	fnCheckPrograms(otherPrograms, { "WriteZero" });
	fnCheckPrograms(otherGroupPrograms, { "WriteOtherIndices" });
	if(!areProgramsCreated)
		return;

	const GpuRayTracingPipelineStateCreateInformation validInformation = GetTestPipelineInformation(programs);

	// Pipeline creation errors, with the program each one names
	const auto fnExpectPipelineError = [this, &device](const GpuRayTracingPipelineStateCreateInformation& information, const String& error)
	{
		LoggingScope logs(*this);
		logs.ExpectError(error);
		B3D_TEST_ASSERT_MSG(device->CreateGpuRayTracingPipelineState(information) == nullptr, error)
	};

	{
		GpuRayTracingPipelineStateCreateInformation information = validInformation;
		information.RayGenerationPrograms.clear();
		fnExpectPipelineError(information, "A ray tracing pipeline needs at least one ray generation program.");
	}

	{
		GpuRayTracingPipelineStateCreateInformation information = validInformation;
		information.MissPrograms.push_back(nullptr);
		fnExpectPipelineError(information, "Miss program 2 of a ray tracing pipeline is null.");
	}

	{
		GpuRayTracingPipelineStateCreateInformation information = validInformation;
		information.RayGenerationPrograms.push_back(programs["MissA"]);
		fnExpectPipelineError(information, StringUtility::Format("Ray generation program 2 of a ray tracing pipeline, '{0}', is a Miss program.", programs["MissA"]->GetName()));
	}

	{
		GpuRayTracingPipelineStateCreateInformation information = validInformation;
		information.HitGroups[0].AnyHitProgram = programs["ClosestHitB"];
		fnExpectPipelineError(information, StringUtility::Format("Any hit program of hit group 0 of a ray tracing pipeline, '{0}', is a Closest Hit program.",
			programs["ClosestHitB"]->GetName()));
	}

	{
		GpuRayTracingPipelineStateCreateInformation information = validInformation;
		information.HitGroups.push_back(GpuRayTracingHitGroup());
		fnExpectPipelineError(information, "Hit group 3 of a ray tracing pipeline has no program.");
	}

	const u32 maximumRecursionDepth = capabilities.RayTracing.MaximumRecursionDepth;
	for(const u32 recursionDepth : { 0u, maximumRecursionDepth + 1 })
	{
		GpuRayTracingPipelineStateCreateInformation information = validInformation;
		information.MaximumRecursionDepth = recursionDepth;
		fnExpectPipelineError(information, StringUtility::Format("A ray tracing pipeline has maximum recursion depth {0}, which must be between 1 and {1}.",
			recursionDepth, maximumRecursionDepth));
	}

	// Cooked shaders can't have hit attributes over 32 bytes, so the program gets a copy of its reflection with larger attributes than the
	// device allows
	{
		UnorderedMap<String, GpuProgramCreateInformation> programInformation = GetTestRayTracingProgramInformation("RayTracingPipeline");
		GpuProgramCreateInformation& closestHitInformation = programInformation["ClosestHitA"];
		B3D_TEST_ASSERT(closestHitInformation.ShaderReflection != nullptr)
		if(closestHitInformation.ShaderReflection != nullptr)
		{
			const u32 hitAttributeSize = capabilities.RayTracing.MaximumHitAttributeSize + 4;
			const TShared<ShaderReflection> reflection = B3DMakeShared<ShaderReflection>(*closestHitInformation.ShaderReflection);
			reflection->EntryPoints[closestHitInformation.EntryPoint].HitAttributeSize = hitAttributeSize;
			closestHitInformation.ShaderReflection = reflection;

			const TShared<GpuProgram> largeAttributeProgram = device->CreateGpuProgram(closestHitInformation);
			GpuRayTracingPipelineStateCreateInformation information = validInformation;
			information.HitGroups[1].ClosestHitProgram = largeAttributeProgram;
			fnExpectPipelineError(information, StringUtility::Format("Closest hit program of hit group 1 of a ray tracing pipeline, '{0}', has {1} bytes of hit "
				"attributes. The maximum is {2}.", largeAttributeProgram->GetName(), hitAttributeSize, capabilities.RayTracing.MaximumHitAttributeSize));
		}
	}

	{
		GpuRayTracingPipelineStateCreateInformation information = validInformation;
		information.RayGenerationPrograms.push_back(otherPrograms["WriteZero"]);
		fnExpectPipelineError(information, StringUtility::Format("Ray generation program 2 of a ray tracing pipeline, '{0}', declares other parameters than '{1}'. "
			"Every program of a pipeline must declare the same parameters.", otherPrograms["WriteZero"]->GetName(), programs["TraceTestRays"]->GetName()));
	}

	// The parameters match, but the program comes from another shader
	{
		GpuRayTracingPipelineStateCreateInformation information = validInformation;
		information.RayGenerationPrograms.push_back(otherGroupPrograms["WriteOtherIndices"]);
		fnExpectPipelineError(information, StringUtility::Format("Ray generation program 2 of a ray tracing pipeline, '{0}', was compiled in another group than '{1}'. "
			"Every program of a pipeline must come from the same pass of one shader variation.", otherGroupPrograms["WriteOtherIndices"]->GetName(),
			programs["TraceTestRays"]->GetName()));
	}

	// The pipeline takes the largest payload (one uint) and attributes (two barycentrics) of its programs
	const TShared<GpuRayTracingPipelineState> pipeline = device->CreateGpuRayTracingPipelineState(validInformation);
	B3D_TEST_ASSERT(pipeline != nullptr)
	if(pipeline == nullptr)
		return;

	B3D_TEST_ASSERT(pipeline->GetParameterLayout() != nullptr)
	B3D_TEST_ASSERT_MSG(pipeline->GetMaximumPayloadSize() == 4 && pipeline->GetMaximumAttributeSize() == 8,
		StringUtility::Format("Payload {0} bytes, attributes {1} bytes.", pipeline->GetMaximumPayloadSize(), pipeline->GetMaximumAttributeSize()))

	// Shader binding table creation errors
	GpuShaderBindingTableCreateInformation validTable;
	validTable.Pipeline = pipeline;
	validTable.RayGenerationRecords.push_back(0);
	validTable.MissRecords.push_back(0);
	validTable.HitGroupRecords.push_back(0);
	validTable.HitGroupRecords.push_back(kGpuShaderBindingTableEmptyRecord);

	const auto fnExpectTableError = [this, &device](const GpuShaderBindingTableCreateInformation& information, const String& error)
	{
		LoggingScope logs(*this);
		logs.ExpectError(error);
		B3D_TEST_ASSERT_MSG(device->CreateGpuShaderBindingTable(information) == nullptr, error)
	};

	{
		GpuShaderBindingTableCreateInformation information = validTable;
		information.Pipeline = nullptr;
		fnExpectTableError(information, "A shader binding table needs a pipeline.");
	}

	{
		GpuShaderBindingTableCreateInformation information = validTable;
		information.RayGenerationRecords.clear();
		fnExpectTableError(information, "A shader binding table needs at least one ray generation record.");
	}

	{
		GpuShaderBindingTableCreateInformation information = validTable;
		information.RayGenerationRecords.push_back(2);
		fnExpectTableError(information, "Ray generation record 1 of a shader binding table refers to ray generation program 2, but the pipeline has 2.");
	}

	{
		GpuShaderBindingTableCreateInformation information = validTable;
		information.MissRecords.push_back(kGpuShaderBindingTableEmptyRecord);
		fnExpectTableError(information, StringUtility::Format("Miss record 1 of a shader binding table refers to miss program {0}, but the pipeline has 2.",
			kGpuShaderBindingTableEmptyRecord));
	}

	{
		GpuShaderBindingTableCreateInformation information = validTable;
		information.HitGroupRecords.push_back(3);
		fnExpectTableError(information, "Hit group record 2 of a shader binding table refers to hit group 3, but the pipeline has 3.");
	}

	{
		GpuShaderBindingTableCreateInformation information = validTable;
		information.CallableRecords.push_back(0);
		fnExpectTableError(information, "Callable record 0 of a shader binding table refers to callable program 0, but the pipeline has 0.");
	}

	TShared<render::GpuShaderBindingTable> table;
	{
		// The first table of the process warns when the CPU can't write the GPU's memory.
		LoggingScope logs(*this);
		logs.IgnoreWarning("Shader binding tables are in system memory");
		table = device->CreateGpuShaderBindingTable(validTable);
	}

	B3D_TEST_ASSERT(table != nullptr && table->GetPipeline() == pipeline)
	if(table == nullptr)
		return;

	// Dispatch errors, caught before anything is recorded
	GetRenderThread().PostCommand([this, &device, &table]()
	{
		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<render::GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);
		const TShared<render::GpuCommandBuffer> commands = pool->Create(render::GpuCommandBufferCreateInformation::Create("Invalid ray dispatches"));

		{
			LoggingScope logs(*this);
			logs.ExpectError("Cannot dispatch rays without a shader binding table.");
			B3D_TEST_ASSERT(!commands->DispatchRays(nullptr, 0, 1, 1))
		}

		{
			LoggingScope logs(*this);
			logs.ExpectError("Cannot dispatch rays with ray generation record 1, the shader binding table has 1.");
			B3D_TEST_ASSERT(!commands->DispatchRays(table, 1, 1, 1))
		}

		{
			LoggingScope logs(*this);
			logs.ExpectError("Cannot dispatch rays over an empty grid (4 x 0 x 1).");
			B3D_TEST_ASSERT(!commands->DispatchRays(table, 0, 4, 0))
		}

		context->SubmitCommandBuffer(commands);
		device->WaitUntilIdle();
	}, "GpuRayTracingTestSuite::TestRayTracingPipelineCreation", true);
}

namespace
{
	/** Ray traced by the TraceTestRays program of the RayTracingPipeline test shader, in the layout of its TestRay structure. */
	struct PipelineTestRay
	{
		PipelineTestRay() = default;

		/**
		 * @param	origin					Origin of the ray, which travels along +Z.
		 * @param	hitGroupContribution	RayContributionToHitGroupIndex of TraceRay().
		 * @param	geometryMultiplier		MultiplierForGeometryContributionToHitGroupIndex of TraceRay().
		 * @param	missIndex				MissShaderIndex of TraceRay().
		 */
		PipelineTestRay(const Vector3& origin, u32 hitGroupContribution, u32 geometryMultiplier, u32 missIndex)
			: Origin(origin), Direction(0.0f, 0.0f, 1.0f), HitGroupContribution(hitGroupContribution), GeometryMultiplier(geometryMultiplier), MissIndex(missIndex)
		{ }

		Vector3 Origin = Vector3::kZero;
		float OriginPadding = 0.0f;
		Vector3 Direction = Vector3::kZero;
		float DirectionPadding = 0.0f;
		u32 HitGroupContribution = 0;
		u32 GeometryMultiplier = 0;
		u32 MissIndex = 0;
		u32 Padding = 0;
	};

	static_assert(sizeof(PipelineTestRay) == 48, "PipelineTestRay must match the layout of the shader's structure.");
} // namespace

void GpuRayTracingTestSuite::TestRayTracingPipelineRecords()
{
	GpuBackend& backend = GpuBackend::Instance();
	if(backend.GetDeviceCount() == 0)
		return;

	const TShared<GpuDevice> device = backend.GetDevice(0);
	const GpuDeviceCapabilities& capabilities = device->GetCapabilities();
	if(!capabilities.HasCapability(RSC_ACCELERATION_STRUCTURES) || !capabilities.HasCapability(RSC_RAY_TRACING_PIPELINE))
		return;

	// Shaders are resources, which are created outside of the render thread
	UnorderedMap<String, TShared<GpuProgram>> programs = CreateTestRayTracingPrograms(*device, "RayTracingPipeline");
	B3D_TEST_ASSERT(programs.size() == 7)
	if(programs.size() != 7)
		return;

	const TShared<GpuRayTracingPipelineState> pipeline = device->CreateGpuRayTracingPipelineState(GetTestPipelineInformation(programs));
	B3D_TEST_ASSERT(pipeline != nullptr)
	if(pipeline == nullptr)
		return;

	// Miss records in reverse order of the programs, and hit group records 0 to 3 run ClosestHitA, ClosestHitB, nothing and ClosestHitC
	GpuShaderBindingTableCreateInformation tableInformation;
	tableInformation.Pipeline = pipeline;
	tableInformation.RayGenerationRecords.push_back(0);
	tableInformation.RayGenerationRecords.push_back(1);
	tableInformation.MissRecords.push_back(1);
	tableInformation.MissRecords.push_back(0);
	tableInformation.HitGroupRecords.push_back(0);
	tableInformation.HitGroupRecords.push_back(1);
	tableInformation.HitGroupRecords.push_back(kGpuShaderBindingTableEmptyRecord);
	tableInformation.HitGroupRecords.push_back(2);

	TShared<render::GpuShaderBindingTable> table;
	{
		// The first table of the process warns when the CPU can't write the GPU's memory.
		LoggingScope logs(*this);
		logs.IgnoreWarning("Shader binding tables are in system memory");
		table = device->CreateGpuShaderBindingTable(tableInformation);
	}

	B3D_TEST_ASSERT(table != nullptr)
	if(table == nullptr)
		return;

	GetRenderThread().PostCommand([this, &device, &pipeline, &table]()
	{
		const GpuRayTracingCapabilities& rayTracing = device->GetCapabilities().RayTracing;
		const GpuBufferFlags inputFlags = GpuBufferFlag::AccelerationStructureInput;

		// Geometry 0 is a triangle at X 0 to 1, and geometry 1 a triangle at X 2 to 3, both at Z = 5
		const float vertexData[] =
		{
			0.0f, 0.0f, 5.0f,		1.0f, 0.0f, 5.0f,		0.0f, 1.0f, 5.0f,
			2.0f, 0.0f, 5.0f,		3.0f, 0.0f, 5.0f,		2.0f, 1.0f, 5.0f
		};

		const TShared<render::GpuBuffer> vertices = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateVertex(12, 6, inputFlags, GpuBufferMemory::Mapped));
		B3D_TEST_ASSERT(vertices != nullptr)
		if(vertices == nullptr)
			return;

		{
			const render::GpuBufferMappedScope mapping = vertices->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			std::memcpy(mapping.GetMappedMemory(), vertexData, sizeof(vertexData));
		}

		GpuRayTracingGeometry secondTriangle(vertices, 12, 3);
		secondTriangle.VertexOffset = 3 * 12;
		const GpuRayTracingGeometry geometries[] = { GpuRayTracingGeometry(vertices, 12, 3), secondTriangle };
		const GpuAccelerationStructureInputs bottomLevelInputs(TArrayView<const GpuRayTracingGeometry>(geometries, 2));

		GpuAccelerationStructureSizes bottomLevelSizes;
		B3D_TEST_ASSERT(device->GetAccelerationStructureSizes(bottomLevelInputs, bottomLevelSizes))
		const TShared<GpuAccelerationStructure> bottomLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::BottomLevel, bottomLevelSizes.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "BottomLevel"));

		// Instance 0 at Y = 0 uses the hit group records from 0, and instance 1 at Y = 10 those from 1
		GpuRayTracingInstance instanceDescriptions[] =
		{
			GpuRayTracingInstance(bottomLevel.get(), Matrix4::kIdentity, 0),
			GpuRayTracingInstance(bottomLevel.get(), Matrix4::Translation(Vector3(0.0f, 10.0f, 0.0f)), 1)
		};

		instanceDescriptions[1].HitGroupIndexOffset = 1;

		const TShared<render::GpuBuffer> instances = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(rayTracing.InstanceSize, 2, inputFlags, GpuBufferMemory::Mapped));
		B3D_TEST_ASSERT(bottomLevel != nullptr && instances != nullptr)
		if(bottomLevel == nullptr || instances == nullptr)
			return;

		{
			const render::GpuBufferMappedScope mapping = instances->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			B3D_TEST_ASSERT(device->WriteRayTracingInstances(TArrayView<const GpuRayTracingInstance>(instanceDescriptions, 2), mapping.GetMappedMemory()))
		}

		const GpuAccelerationStructureInputs topLevelInputs(instances, 2);
		GpuAccelerationStructureSizes topLevelSizes;
		B3D_TEST_ASSERT(device->GetAccelerationStructureSizes(topLevelInputs, topLevelSizes))
		const TShared<GpuAccelerationStructure> topLevel = device->CreateGpuAccelerationStructure(GpuAccelerationStructureCreateInformation(
			GpuAccelerationStructureType::TopLevel, topLevelSizes.AccelerationStructureSize, GpuAccelerationStructureFlag::None, "TopLevel"));

		const u32 scratchSize = std::max(bottomLevelSizes.BuildScratchSize, topLevelSizes.BuildScratchSize);
		const TShared<render::GpuBuffer> scratch = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(4, AlignUp(scratchSize, 4) / 4,
			GpuBufferFlag::GpuWrite));
		B3D_TEST_ASSERT(topLevel != nullptr && scratch != nullptr)
		if(topLevel == nullptr || scratch == nullptr)
			return;

		const TShared<GpuWorkContext> context = GpuWorkContext::Create(*device);
		const TShared<render::GpuCommandBufferPool> pool = GpuBarrierTestUtility::CreateCommandBufferPool(*device);

		// The bottom level build, then the top level build, both back to rest
		{
			const GpuAccessState buildWrite(GpuStageFlag::AccelerationStructureBuild, GpuAccessFlag::Write);
			const GpuAccessState scratchAccess(GpuStageFlag::AccelerationStructureBuild, GpuAccessFlag::Read | GpuAccessFlag::Write);
			const GpuAccessState structureRest = GpuBackendUtility::GetRestingState(*bottomLevel, GQT_GRAPHICS);
			const GpuAccessState scratchRest = GpuBackendUtility::GetRestingState(*scratch, GQT_GRAPHICS);

			const TShared<render::GpuCommandBuffer> commands = pool->Create(render::GpuCommandBufferCreateInformation::Create("Ray tracing pipeline builds"));
			const GpuBufferBarrier scratchBarrier(scratch, GpuAccessState(), scratchAccess);
			const GpuAccelerationStructureBarrier bottomLevelBarrier(bottomLevel, GpuAccessState(), buildWrite);
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(&scratchBarrier, 1), {}, {}, TArrayView<const GpuAccelerationStructureBarrier>(&bottomLevelBarrier, 1)));

			const GpuAccelerationStructureBuild bottomLevelBuild(bottomLevelInputs, bottomLevel, scratch);
			B3D_TEST_ASSERT(commands->BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(&bottomLevelBuild, 1)))

			const GpuBufferBarrier scratchReuseBarrier(scratch, scratchAccess, scratchAccess);
			const GpuAccelerationStructureBarrier topLevelBarriers[] =
			{
				GpuAccelerationStructureBarrier(bottomLevel, buildWrite, structureRest),
				GpuAccelerationStructureBarrier(topLevel, GpuAccessState(), buildWrite)
			};

			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(&scratchReuseBarrier, 1), {}, {}, TArrayView<const GpuAccelerationStructureBarrier>(topLevelBarriers, 2)));

			GpuAccelerationStructureBuild topLevelBuild(topLevelInputs, topLevel, scratch);
			topLevelBuild.BottomLevels = TArrayView<const TShared<GpuAccelerationStructure>>(&bottomLevel, 1);
			B3D_TEST_ASSERT(commands->BuildAccelerationStructures(TArrayView<const GpuAccelerationStructureBuild>(&topLevelBuild, 1)))

			const GpuBufferBarrier scratchRestBarrier(scratch, scratchAccess, scratchRest);
			const GpuAccelerationStructureBarrier topLevelRestBarrier(topLevel, buildWrite, structureRest);
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(&scratchRestBarrier, 1), {}, {}, TArrayView<const GpuAccelerationStructureBarrier>(&topLevelRestBarrier, 1)));
			context->SubmitCommandBuffer(commands);
			device->WaitUntilIdle();
		}

		// The record a ray runs is the instance's offset, plus the ray's hit group contribution, plus the geometry index times the ray's
		// multiplier. A miss runs the record of the ray's miss index.
		const PipelineTestRay rays[] =
		{
			PipelineTestRay(Vector3(0.25f, 0.25f, 0.0f), 0, 0, 0),
			PipelineTestRay(Vector3(0.25f, 10.25f, 0.0f), 0, 0, 0),
			PipelineTestRay(Vector3(0.25f, 0.25f, 0.0f), 1, 0, 0),
			PipelineTestRay(Vector3(2.25f, 0.25f, 0.0f), 0, 2, 0),
			PipelineTestRay(Vector3(2.25f, 0.25f, 0.0f), 1, 2, 0),
			PipelineTestRay(Vector3(2.25f, 10.25f, 0.0f), 0, 2, 0),
			PipelineTestRay(Vector3(5.0f, 5.0f, 0.0f), 0, 0, 0),
			PipelineTestRay(Vector3(5.0f, 5.0f, 0.0f), 0, 0, 1)
		};

		const u32 expectedResults[] =
		{
			10, // Record 0 of instance 0: ClosestHitA
			11, // Instance 1 starts at record 1: ClosestHitB
			11, // The hit group contribution adds 1
			1, // Geometry 1 times 2 is the empty record 2, which runs nothing
			12, // Plus contribution 1 is record 3: ClosestHitC
			12, // Instance 1 plus geometry 1 times 2 is record 3 too
			101, // Miss record 0 runs MissB
			100 // Miss record 1 runs MissA
		};

		static constexpr u32 kRayCount = sizeof(rays) / sizeof(rays[0]);
		static_assert(kRayCount == sizeof(expectedResults) / sizeof(expectedResults[0]), "Every ray needs an expected result.");

		const TShared<render::GpuBuffer> rayBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(PipelineTestRay), kRayCount,
			GpuBufferFlag::None, GpuBufferMemory::Mapped));
		const TShared<render::GpuBuffer> resultBuffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStructuredStorage(sizeof(u32), kRayCount,
			GpuBufferFlag::GpuWrite));
		const TShared<render::GpuBuffer> readback = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateStagingRead(kRayCount * sizeof(u32)));
		B3D_TEST_ASSERT(rayBuffer != nullptr && resultBuffer != nullptr && readback != nullptr)
		if(rayBuffer == nullptr || resultBuffer == nullptr || readback == nullptr)
			return;

		{
			const render::GpuBufferMappedScope mapping = rayBuffer->Map(GpuMapOption::Write);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(!mapping.IsValid())
				return;

			std::memcpy(mapping.GetMappedMemory(), rays, sizeof(rays));
		}

		const TShared<render::GpuParameterSet> parameterSet = context->GetParameterSetPool().Create(pipeline->GetParameterLayout()->GetSet(0), 0);
		B3D_TEST_ASSERT(parameterSet->SetAccelerationStructure("Scene", topLevel))
		parameterSet->SetStorageBuffer("Rays", rayBuffer);
		parameterSet->SetStorageBuffer("Results", resultBuffer);

		const GpuAccessState rayTracingWrite(GpuStageFlag::RayTracingShaderNonUniform, GpuAccessFlag::Write);
		const GpuAccessState transferWrite(GpuStageFlag::Transfer, GpuAccessFlag::Write);
		const GpuAccessState transferRead(GpuStageFlag::Transfer, GpuAccessFlag::Read);
		const GpuAccessState hostRead(GpuStageFlag::Host, GpuAccessFlag::Read);
		GpuAccessState resultState;
		GpuAccessState readbackState;

		// Runs ray generation record @p rayGenerationRecordIndex once per ray, and returns the results
		const auto fnDispatch = [&](const char* name, u32 rayGenerationRecordIndex)
		{
			Vector<u32> results(kRayCount, 0);

			const TShared<render::GpuCommandBuffer> commands = pool->Create(render::GpuCommandBufferCreateInformation::Create(name));
			commands->IssueBarriers(GpuBufferBarrier(resultBuffer, resultState, rayTracingWrite));
			commands->SetGpuParameterSet(parameterSet);
			B3D_TEST_ASSERT(commands->DispatchRays(table, rayGenerationRecordIndex, kRayCount, 1))

			const GpuBufferBarrier copyBarriers[] = { GpuBufferBarrier(resultBuffer, rayTracingWrite, transferRead), GpuBufferBarrier(readback, readbackState, transferWrite) };
			commands->IssueBarriers(GpuBarriers(TArrayView<const GpuBufferBarrier>(copyBarriers, 2)));
			commands->CopyBufferToBuffer(resultBuffer, readback, 0, 0, kRayCount * sizeof(u32));
			commands->IssueBarriers(GpuBufferBarrier(readback, transferWrite, hostRead));
			context->SubmitCommandBuffer(commands);
			device->WaitUntilIdle();

			resultState = transferRead;
			readbackState = hostRead;

			const render::GpuBufferMappedScope mapping = readback->Map(GpuMapOption::Read);
			B3D_TEST_ASSERT(mapping.IsValid())
			if(mapping.IsValid())
				std::memcpy(results.data(), mapping.GetMappedMemory(), kRayCount * sizeof(u32));

			return results;
		};

		const Vector<u32> results = fnDispatch("Ray tracing pipeline records", 0);
		for(u32 rayIndex = 0; rayIndex < kRayCount; rayIndex++)
		{
			B3D_TEST_ASSERT_MSG(results[rayIndex] == expectedResults[rayIndex], StringUtility::Format("Ray {0} wrote {1}, expected {2}.", rayIndex, results[rayIndex],
				expectedResults[rayIndex]))
		}

		// Ray generation record 1 runs WriteIndices
		const Vector<u32> indices = fnDispatch("Second ray generation record", 1);
		for(u32 rayIndex = 0; rayIndex < kRayCount; rayIndex++)
			B3D_TEST_ASSERT_MSG(indices[rayIndex] == 1000 + rayIndex, StringUtility::Format("Thread {0} wrote {1}.", rayIndex, indices[rayIndex]))
	}, "GpuRayTracingTestSuite::TestRayTracingPipelineRecords", true);
}
