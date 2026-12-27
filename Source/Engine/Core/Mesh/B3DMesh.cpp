//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Mesh/B3DMesh.h"

#include "B3DApplication.h"
#include "RTTI/B3DMeshRTTI.h"
#include "Mesh/B3DMeshData.h"
#include "Debug/B3DDebug.h"
#include "Managers/B3DMeshManager.h"
#include "CoreObject/B3DRenderThread.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/B3DGpuAsyncUploader.h"
#include "GpuBackend/B3DGpuBackend.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuDeviceCapabilities.h"
#include "GpuBackend/B3DVertexData.h"
#include "RayTracing/B3DRayTracingGeometry.h"
#include "RayTracing/B3DRayTracingManager.h"
#include "Animation/SkinCache/B3DMorphShapeBuffers.h"
#include "Threading/B3DAsyncOp.h"
#include "GpuBackend/B3DVertexDescription.h"
#include "Resources/B3DResources.h"
#include "Renderer/B3DRenderer.h"
#include "FileSystem/B3DDataStream.h"
#include "Utility/B3DUUID.h"

using namespace b3d;

namespace
{
	void SetMeshLayout(MeshCreateInformation& outInformation, const MeshData& data)
	{
		outInformation.VertexCount = data.GetVertexCount();
		outInformation.IndexCount = data.GetIndexCount();
		outInformation.VertexDescription = data.GetVertexDescription();
		outInformation.IndexType = data.GetIndexType();
	}
}

const MeshCreateInformation MeshCreateInformation::kDefault = MeshCreateInformation();

Mesh::Mesh(const MeshCreateInformation& meshCreateInformation)
	: MeshBase(meshCreateInformation.VertexCount, meshCreateInformation.IndexCount, meshCreateInformation.SubMeshes), mVertexDescription(meshCreateInformation.VertexDescription), mFlags(meshCreateInformation.Flags), mIndexType(meshCreateInformation.IndexType), mSkeleton(meshCreateInformation.Skeleton), mMorphShapes(meshCreateInformation.MorphShapes)
{
	SetName(meshCreateInformation.Name);
}

Mesh::Mesh()
	: MeshBase(0, 0, DOT_TRIANGLE_LIST)
{}

TAsyncOp<void> Mesh::WriteData(const TShared<const MeshData>& data, const TShared<const MorphShapeDeltas>& morphShapeDeltas, MeshBoundsMode boundsMode)
{
	TAsyncOp<void> operation;
	if(!B3D_ENSURE(data || morphShapeDeltas))
	{
		operation.CompleteOperation();
		return operation;
	}

	if(data && !B3D_ENSURE_LOG(data->GetVertexCount() == mProperties.VertexCount && data->GetIndexCount() == mProperties.IndexCount &&
		data->GetIndexType() == mIndexType && *data->GetVertexDescription() == *mVertexDescription, "The geometry must match the mesh layout."))
	{
		operation.CompleteOperation();
		return operation;
	}

	if(morphShapeDeltas && !B3D_ENSURE_LOG(mMorphShapes && morphShapeDeltas->GetVertexCount() == mProperties.VertexCount &&
		morphShapeDeltas->GetShapeCount() == mMorphShapes->GetShapeCount(), "The deltas must match the mesh's vertex and morph shape counts."))
	{
		operation.CompleteOperation();
		return operation;
	}

	if(data && !B3D_ENSURE_LOG(data->Lock(GpuResourceData::Access::Read), "Cannot upload data while it is locked for writing."))
	{
		operation.CompleteOperation();
		return operation;
	}

	if(morphShapeDeltas && !B3D_ENSURE_LOG(morphShapeDeltas->Lock(GpuResourceData::Access::Read), "Cannot upload morph deltas while they are locked for writing."))
	{
		if(data)
			data->Unlock();

		operation.CompleteOperation();
		return operation;
	}

	if(data && boundsMode == MeshBoundsMode::Recalculate)
		UpdateBounds(*data);

	if(mFlags.IsSet(MeshFlag::KeepCPUCopy))
	{
		if(data)
			mCPUMeshData = data;

		if(morphShapeDeltas)
			mCPUMorphShapeDeltas = morphShapeDeltas;
	}

	GetRenderThread().PostCommand([renderProxy = B3DGetRenderProxy(this), data, morphShapeDeltas, bounds = mProperties.Bounds, boundsMode, operation]() mutable
	{
		if(data)
		{
			renderProxy->WriteData(*data, MeshBoundsMode::Preserve);
			if(boundsMode == MeshBoundsMode::Recalculate)
				renderProxy->mProperties.Bounds = bounds;

			data->Unlock();
		}

		if(morphShapeDeltas)
		{
			renderProxy->CreateMorphShapeBuffers(*morphShapeDeltas);
			morphShapeDeltas->Unlock();
		}

		operation.CompleteOperation();
	}, "Mesh::WriteData", false, GetName());

	return operation;
}

TAsyncOp<void> Mesh::ReadData(const TShared<MeshData>& data)
{
	TAsyncOp<void> operation;
	if(!B3D_ENSURE_LOG(data && data->Lock(GpuResourceData::Access::Write), "Readback requires an unused destination buffer."))
	{
		operation.CompleteOperation();
		return operation;
	}

	GetRenderThread().PostCommand([renderProxy = B3DGetRenderProxy(this), data, operation]() mutable
	{
		renderProxy->ReadData(*data);
		data->Unlock();
		operation.CompleteOperation();
	}, "Mesh::ReadData", false, GetName());

	return operation;
}

TShared<MeshData> Mesh::AllocBuffer() const
{
	TShared<MeshData> meshData = B3DMakeShared<MeshData>(mProperties.VertexCount, mProperties.IndexCount, mVertexDescription, mIndexType);

	return meshData;
}

void Mesh::UpdateBounds(const MeshData& meshData)
{
	mProperties.Bounds = meshData.CalculateBounds();

	MarkRenderProxyDataDirty();
}

TShared<render::RenderProxy> Mesh::CreateRenderProxy() const
{
	MeshCreateInformation meshCreateInformation;
	meshCreateInformation.Name = GetName();
	meshCreateInformation.VertexCount = mProperties.VertexCount;
	meshCreateInformation.IndexCount = mProperties.IndexCount;
	meshCreateInformation.VertexDescription = mVertexDescription;
	meshCreateInformation.SubMeshes = mProperties.SubMeshes;
	meshCreateInformation.Flags = mFlags;
	meshCreateInformation.IndexType = mIndexType;
	meshCreateInformation.Skeleton = mSkeleton;
	meshCreateInformation.MorphShapes = mMorphShapes;

	render::Mesh* renderProxy = new(B3DAllocate<render::Mesh>()) render::Mesh(meshCreateInformation, mProperties.Bounds);
	TShared<render::RenderProxy> renderProxyShared = B3DMakeSharedFromExisting<render::Mesh>(renderProxy);
	renderProxyShared->SetShared(renderProxyShared);

	return renderProxyShared;
}

HMesh Mesh::Dummy()
{
	return MeshManager::Instance().GetDummyMesh();
}

Vector<TShared<StreamingData>> Mesh::CreateStreamingData(const Vector<StreamingDataPackageEntry>& previousStreamingData)
{
	const TShared<MeshData> meshData = AllocBuffer();
	TShared<MorphShapeDeltas> morphShapeDeltas;

	// Read from the GPU even if there is a CPU copy, as that copy doesn't have what was written on the render thread
	GetRenderThread().PostCommand([renderProxy = B3DGetRenderProxy(this), &meshData, &morphShapeDeltas]
	{
		renderProxy->ReadData(*meshData);

		const TShared<render::MorphShapeBuffers>& morphShapeBuffers = renderProxy->GetMorphShapeBuffers();
		if(morphShapeBuffers != nullptr)
			morphShapeDeltas = morphShapeBuffers->ReadDeltas();
	}, "Mesh::CreateStreamingData", true, GetName());

	MeshLevelOfDetailByteCounts byteCounts;
	byteCounts.IndexByteCount = meshData->GetIndexBufferSize();

	for(u32 streamIndex = 0; streamIndex <= mVertexDescription->GetLargestStreamIndex(); streamIndex++)
		byteCounts.VertexStreamByteCounts.push_back(meshData->GetStreamSize(streamIndex));

	if(morphShapeDeltas != nullptr)
	{
		byteCounts.MorphVertexRangeByteCount = (u32)(morphShapeDeltas->GetVertexRanges().Size() * sizeof(u32));
		byteCounts.MorphDeltaByteCount = (u32)morphShapeDeltas->GetDeltas().Size();
	}

	const TShared<MemoryDataStream> bytes = B3DMakeShared<MemoryDataStream>(meshData->GetSize() + byteCounts.MorphVertexRangeByteCount + byteCounts.MorphDeltaByteCount);
	bytes->Write(meshData->GetData(), meshData->GetSize());

	if(morphShapeDeltas != nullptr)
		bytes->Write(morphShapeDeltas->GetData(), morphShapeDeltas->GetSize());

	bytes->Seek(0);

	const TShared<MeshStreamingMetaData> metaData = B3DMakeShared<MeshStreamingMetaData>();
	metaData->LevelsOfDetail.push_back(std::move(byteCounts));

	UUID id = UUID::kEmpty;
	for(const StreamingDataPackageEntry& previous : previousStreamingData)
	{
		const MeshStreamingMetaData* const previousMetaData = previous.MetaData != nullptr ? previous.MetaData->As<MeshStreamingMetaData>() : nullptr;
		if(previousMetaData != nullptr && previousMetaData->Format.IsGeneric() && previousMetaData->FirstLevelOfDetail == metaData->FirstLevelOfDetail &&
			previousMetaData->LevelsOfDetail.size() == metaData->LevelsOfDetail.size())
		{
			id = previous.Id;
		}
	}

	if(id.Empty())
		id = UUIDGenerator::GenerateRandom();

	const TShared<MeshStreamingData> streamingData = MeshStreamingData::CreateShared(metaData, bytes);
	streamingData->SetId(id);
	streamingData->SetName("LOD0");

	return { streamingData };
}

TAsyncOp<Result> Mesh::LoadStreamingData(TArrayView<const StreamingDataSource> sources, StreamingDataLoadFlags flags)
{
	Vector<StreamingDataSource> validSources;
	for(const StreamingDataSource& source : sources)
	{
		const UUID& streamingDataId = source.PackageEntry.Id;
		const TShared<const StreamingMetaData>& metaData = source.PackageEntry.MetaData;
		const MeshStreamingMetaData* const meshMetaData = metaData != nullptr ? metaData->As<MeshStreamingMetaData>() : nullptr;
		if(meshMetaData == nullptr)
		{
			B3D_LOG(Error, LogMesh, "Cannot load streaming data {0} into mesh '{1}': its meta-data isn't mesh streaming meta-data.", streamingDataId, GetName());
			continue;
		}

		if(!meshMetaData->Format.IsGeneric())
		{
			B3D_LOG(Error, LogMesh, "Cannot load streaming data {0} into mesh '{1}': it is in format '{2}', and meshes only support the generic format.", streamingDataId,
				GetName(), meshMetaData->Format.Name.CStr());
			continue;
		}

		if(meshMetaData->FirstLevelOfDetail != 0 || meshMetaData->LevelsOfDetail.size() != 1)
		{
			B3D_LOG(Error, LogMesh, "Cannot load streaming data {0} into mesh '{1}': it holds {2} levels of detail from level {3}, and the mesh only has level 0.",
				streamingDataId, GetName(), meshMetaData->LevelsOfDetail.size(), meshMetaData->FirstLevelOfDetail);
			continue;
		}

		const MeshLevelOfDetailByteCounts& byteCounts = meshMetaData->LevelsOfDetail[0];

		MeshLevelOfDetailByteCounts expectedByteCounts;
		expectedByteCounts.IndexByteCount = mProperties.IndexCount * b3d::GpuBuffer::GetIndexSize(mIndexType);

		for(u32 streamIndex = 0; streamIndex <= mVertexDescription->GetLargestStreamIndex(); streamIndex++)
			expectedByteCounts.VertexStreamByteCounts.push_back(mProperties.VertexCount * mVertexDescription->GetVertexStride(streamIndex));

		// The mesh doesn't know how many deltas it has, or if it has any
		if(mMorphShapes != nullptr && byteCounts.MorphVertexRangeByteCount > 0)
		{
			expectedByteCounts.MorphVertexRangeByteCount = (mProperties.VertexCount + 1) * sizeof(u32);
			expectedByteCounts.MorphDeltaByteCount = byteCounts.MorphDeltaByteCount / MorphShapeDeltas::kDeltaSize * MorphShapeDeltas::kDeltaSize;
		}

		u64 expectedByteCount = (u64)expectedByteCounts.IndexByteCount + expectedByteCounts.MorphVertexRangeByteCount + expectedByteCounts.MorphDeltaByteCount;
		for(const u32 streamByteCount : expectedByteCounts.VertexStreamByteCounts)
			expectedByteCount += streamByteCount;

		if(byteCounts.IndexByteCount != expectedByteCounts.IndexByteCount || byteCounts.VertexStreamByteCounts != expectedByteCounts.VertexStreamByteCounts ||
			byteCounts.MorphVertexRangeByteCount != expectedByteCounts.MorphVertexRangeByteCount || byteCounts.MorphDeltaByteCount != expectedByteCounts.MorphDeltaByteCount ||
			source.Location.ByteCount != expectedByteCount)
		{
			B3D_LOG(Error, LogMesh, "Cannot load streaming data {0} into mesh '{1}': its {2} bytes don't match the mesh, which has {3} vertices and {4} indices.",
				streamingDataId, GetName(), source.Location.ByteCount, mProperties.VertexCount, mProperties.IndexCount);
			continue;
		}

		validSources.push_back(source);
	}

	TAsyncOp<Result> loadOperation;

	const bool streamIn = flags.IsSet(StreamingDataLoadFlag::StreamIn);
	if(streamIn && validSources.size() != 1)
	{
		loadOperation.CompleteOperation(Result::Fail("Expected one complete set of buffers for mesh level zero."));
		return loadOperation;
	}

	const bool useAsyncUploader = streamIn && gGpuAsyncUploads && GetApplication().GetPrimaryGpuDevice() != nullptr && !mFlags.IsSet(MeshFlag::Dynamic);
	const bool uploadFromFile = useAsyncUploader && !mFlags.IsSet(MeshFlag::KeepCPUCopy);
	TShared<MemoryDataStream> uploadBytes;

	if(!uploadFromFile)
	{
		const Vector<TShared<MemoryDataStream>> sourceBytes = StreamingData::TryReadSourceBytes(validSources);
		bool areAllSourcesRead = true;

		for(u32 sourceIndex = 0; sourceIndex < (u32)sourceBytes.size(); ++sourceIndex)
		{
			const TShared<MemoryDataStream>& bytes = sourceBytes[sourceIndex];
			if(bytes == nullptr)
			{
				areAllSourcesRead = false;
				continue;
			}

			// The geometry and morph data share the source bytes for as long as the upload or the CPU cache needs them.
			const TShared<MeshData> meshData = B3DMakeSharedFromExisting(
				new(B3DAllocate<MeshData>()) MeshData(mProperties.VertexCount, mProperties.IndexCount, mVertexDescription, mIndexType, bytes->Data()),
				[bytes](MeshData* data) { B3DDelete(data); });

			const MeshLevelOfDetailByteCounts& byteCounts = validSources[sourceIndex].PackageEntry.MetaData->As<MeshStreamingMetaData>()->LevelsOfDetail[0];

			TShared<MorphShapeDeltas> morphShapeDeltas;
			if(byteCounts.MorphVertexRangeByteCount > 0)
			{
				const u32 deltaCount = byteCounts.MorphDeltaByteCount / MorphShapeDeltas::kDeltaSize;
				const u32 shapeCount = mMorphShapes->GetShapeCount();
				u8* const morphBytes = bytes->Data() + meshData->GetSize();

				// An odd number of 16-bit indices can leave the vertex ranges unaligned.
				if(reinterpret_cast<size_t>(morphBytes) % alignof(u32) == 0)
				{
					morphShapeDeltas = B3DMakeSharedFromExisting(
						new(B3DAllocate<MorphShapeDeltas>()) MorphShapeDeltas(mProperties.VertexCount, deltaCount, shapeCount, morphBytes),
						[bytes](MorphShapeDeltas* deltas) { B3DDelete(deltas); });
				}
				else
				{
					morphShapeDeltas = B3DMakeSharedFromExisting(new(B3DAllocate<MorphShapeDeltas>()) MorphShapeDeltas(mProperties.VertexCount, deltaCount, shapeCount));
					morphShapeDeltas->AllocateInternalBuffer();
					memcpy(morphShapeDeltas->GetData(), morphBytes, morphShapeDeltas->GetSize());
				}
			}

			if(useAsyncUploader)
			{
				mCPUMeshData = meshData;
				mCPUMorphShapeDeltas = morphShapeDeltas;
				uploadBytes = bytes;
			}
			else
				WriteData(meshData, morphShapeDeltas, MeshBoundsMode::Preserve);
		}

		if(!areAllSourcesRead)
		{
			loadOperation.CompleteOperation(Result::Fail("Not all of its vertices and indices could be read."));
			return loadOperation;
		}

		if(!useAsyncUploader)
		{
			loadOperation.CompleteOperation(Result::Success());
			return loadOperation;
		}
	}

	const GpuUploadPriority priority = flags.IsSet(StreamingDataLoadFlag::Blocking) ? GpuUploadPriority::High : GpuUploadPriority::Normal;

	GetRenderThread().PostCommand([renderProxy = B3DGetRenderProxy(this), source = std::move(validSources.front()), uploadBytes = std::move(uploadBytes), priority, loadOperation]() mutable
	{
		GpuDevice& device = *GetApplication().GetPrimaryGpuDevice();
		const MeshLevelOfDetailByteCounts& counts = source.PackageEntry.MetaData->As<MeshStreamingMetaData>()->LevelsOfDetail[0];

		GpuAsyncUploadBatch batch;
		u32 offset = 0;

		auto fnAddBuffer = [&batch, &offset, &source, &uploadBytes](const TShared<render::GpuBuffer>& buffer, u32 size)
		{
			if(uploadBytes)
				batch.AddBufferUpload(buffer, 0, GpuUploadSource(TShared<const void>(uploadBytes, uploadBytes->Data() + offset), size));
			else
				batch.AddBufferUpload(buffer, 0, GpuUploadSource(source.Location.FilePath, source.Location.Offset + offset, size));

			offset += size;
		};

		if(counts.IndexByteCount > 0)
			fnAddBuffer(renderProxy->GetIndexBuffer(), counts.IndexByteCount);

		for(u32 streamIndex = 0; streamIndex < counts.VertexStreamByteCounts.size(); ++streamIndex)
		{
			const u32 size = counts.VertexStreamByteCounts[streamIndex];
			if(size > 0)
				fnAddBuffer(renderProxy->GetVertexData()->GetBuffer(streamIndex), size);
		}

		if(counts.MorphVertexRangeByteCount > 0)
		{
			const TShared<render::MorphShapeBuffers>& buffers = renderProxy->CreateMorphShapeBuffers(counts.MorphDeltaByteCount / MorphShapeDeltas::kDeltaSize);
			if(!buffers)
			{
				loadOperation.CompleteOperation(Result::Fail("Could not create morph shape buffers."));
				return;
			}

			fnAddBuffer(buffers->GetVertexRanges(), counts.MorphVertexRangeByteCount);

			if(counts.MorphDeltaByteCount > 0)
				fnAddBuffer(buffers->GetDeltas(), counts.MorphDeltaByteCount);
		}

		device.GetAsyncUploader().QueueBatch(std::move(batch), priority, [loadOperation](Result result) mutable { loadOperation.CompleteOperation(std::move(result)); });
	}, "Upload mesh", false, GetName());

	return loadOperation;
}

/************************************************************************/
/* 								SERIALIZATION                      		*/
/************************************************************************/

RTTIType* Mesh::GetRttiStatic()
{
	return MeshRTTI::Instance();
}

RTTIType* Mesh::GetRtti() const
{
	return Mesh::GetRttiStatic();
}

RTTIType* MeshStreamingData::GetRttiStatic()
{
	return MeshStreamingDataRTTI::Instance();
}

RTTIType* MeshStreamingData::GetRtti() const
{
	return MeshStreamingData::GetRttiStatic();
}

RTTIType* MeshStreamingMetaData::GetRttiStatic()
{
	return MeshStreamingMetaDataRTTI::Instance();
}

RTTIType* MeshStreamingMetaData::GetRtti() const
{
	return MeshStreamingMetaData::GetRttiStatic();
}

/************************************************************************/
/* 								STATICS		                     		*/
/************************************************************************/

HMesh Mesh::Create(u32 vertexCount, u32 indexCount, const TShared<VertexDescription>& vertexDescription, MeshFlags flags, DrawOperationType primitiveType, IndexType indexType)
{
	MeshCreateInformation meshCreateInformation;
	meshCreateInformation.VertexCount = vertexCount;
	meshCreateInformation.IndexCount = indexCount;
	meshCreateInformation.VertexDescription = vertexDescription;
	meshCreateInformation.Flags = flags;
	meshCreateInformation.SubMeshes.push_back(SubMesh(0, indexCount, primitiveType));
	meshCreateInformation.IndexType = indexType;

	return Create(meshCreateInformation);
}

HMesh Mesh::Create(const MeshCreateInformation& meshCreateInformation, const TShared<const MeshData>& initialData, const TShared<const MorphShapeDeltas>& initialMorphShapeDeltas)
{
	const TShared<Mesh> mesh = CreateShared(meshCreateInformation, initialData, initialMorphShapeDeltas);
	return B3DStaticResourceCast<Mesh>(GetResources().CreateResourceHandle(mesh));
}

HMesh Mesh::Create(const TShared<const MeshData>& initialMeshData, MeshFlags flags, DrawOperationType primitiveType)
{
	TShared<Mesh> meshPtr = CreateShared(initialMeshData, flags, primitiveType);
	return B3DStaticResourceCast<Mesh>(GetResources().CreateResourceHandle(meshPtr));
}

TShared<Mesh> Mesh::CreateShared(MeshCreateInformation meshCreateInformation, const TShared<const MeshData>& initialData, const TShared<const MorphShapeDeltas>& initialMorphShapeDeltas)
{
	if(initialData)
		SetMeshLayout(meshCreateInformation, *initialData);

	const TShared<Mesh> mesh = B3DMakeSharedFromExisting<Mesh>(new(B3DAllocate<Mesh>()) Mesh(meshCreateInformation));
	mesh->SetShared(mesh);
	mesh->Initialize();

	if(initialData || initialMorphShapeDeltas)
		mesh->WriteData(initialData, initialMorphShapeDeltas);

	return mesh;
}

TShared<Mesh> Mesh::CreateShared(const TShared<const MeshData>& initialMeshData, MeshFlags flags, DrawOperationType primitiveType)
{
	MeshCreateInformation meshCreateInformation;
	meshCreateInformation.Flags = flags;
	meshCreateInformation.SubMeshes.push_back(SubMesh(0, initialMeshData->GetIndexCount(), primitiveType));

	return CreateShared(std::move(meshCreateInformation), initialMeshData);
}

TShared<Mesh> Mesh::CreateEmptyShared()
{
	TShared<Mesh> mesh = B3DMakeSharedFromExisting<Mesh>(new(B3DAllocate<Mesh>()) Mesh());
	mesh->SetShared(mesh);

	return mesh;
}

MeshStreamingData::MeshStreamingData(TShared<MeshStreamingMetaData> metaData, TShared<MemoryDataStream> data)
	: StreamingData(std::move(metaData), std::move(data))
{ }

TShared<MeshStreamingData> MeshStreamingData::CreateShared(TShared<MeshStreamingMetaData> metaData, TShared<MemoryDataStream> data)
{
	TShared<MeshStreamingData> streamingData = B3DMakeSharedFromExisting<MeshStreamingData>(new(B3DAllocate<MeshStreamingData>())
		MeshStreamingData(std::move(metaData), std::move(data)));
	streamingData->SetShared(streamingData);
	streamingData->Initialize();

	return streamingData;
}

namespace b3d { namespace render
{
Mesh::Mesh(const MeshCreateInformation& meshCreateInformation, const Bounds& bounds)
	: MeshBase(meshCreateInformation.VertexCount, meshCreateInformation.IndexCount, meshCreateInformation.SubMeshes), mName(meshCreateInformation.Name), mVertexData(nullptr), mIndexBuffer(nullptr), mVertexDescription(meshCreateInformation.VertexDescription), mFlags(meshCreateInformation.Flags), mIndexType(meshCreateInformation.IndexType), mSkeleton(meshCreateInformation.Skeleton), mMorphShapes(meshCreateInformation.MorphShapes)
{
	mProperties.Bounds = bounds;
}

Mesh::~Mesh()
{
	ASSERT_IF_NOT_RENDER_THREAD;

	mRayTracingGeometry = nullptr;
	mVertexData = nullptr;
	mIndexBuffer = nullptr;
	mVertexDescription = nullptr;
}

void Mesh::Initialize()
{
	ASSERT_IF_NOT_RENDER_THREAD;

	// Dynamic meshes are rewritten often, so they are mapped, unless the GPU writes them
	GpuBufferFlags flags;
	GpuBufferMemory memory = GpuBufferMemory::Device;
	if(mFlags.IsSet(MeshFlag::UnorderedAccess))
		flags = GpuBufferFlag::GpuWrite;
	else if(mFlags.IsSet(MeshFlag::Dynamic))
		memory = GpuBufferMemory::Mapped;

	const TShared<GpuDevice>& gpuDevice = GetApplication().GetPrimaryGpuDevice();

	mSupportsRayTracing = mFlags.IsSet(MeshFlag::SupportsRayTracing) && !mFlags.IsSet(MeshFlag::Dynamic) &&
		gpuDevice->GetCapabilities().HasCapability(RSC_ACCELERATION_STRUCTURES);

	if(mSupportsRayTracing && !RayTracingGeometry::IsSupportedFormat(*mVertexDescription, mIndexType))
	{
		B3D_LOG(Warning, LogMesh, "A mesh with MeshFlag::SupportsRayTracing has vertices or indices in formats ray tracing doesn't support, so it "
			"can't be ray traced. Convert its data with RendererMeshData::Convert() and use 32-bit indices, or create it without the flag.");
		mSupportsRayTracing = false;
	}

	if(mSupportsRayTracing)
	{
		flags |= GpuBufferFlag::AccelerationStructureInput;

		if(gpuDevice->GetBindlessHeaps() != nullptr)
			flags |= GpuBufferFlag::Bindless;
	}

	GpuBufferInformation indexBufferCreateInformation;
	indexBufferCreateInformation.Type = GpuBufferType::Index;
	indexBufferCreateInformation.Flags = flags;
	indexBufferCreateInformation.Memory = memory;
	indexBufferCreateInformation.Index.Type = mIndexType;
	indexBufferCreateInformation.Index.Count = mProperties.IndexCount;

	const String bufferNamePrefix = mName.empty() ? String("Unnamed mesh") : mName;

	mIndexBuffer = gpuDevice->CreateGpuBuffer(indexBufferCreateInformation);
	if(mIndexBuffer != nullptr)
		mIndexBuffer->SetName(StringUtility::Format("{0} indices", bufferNamePrefix));

	mVertexData = B3DMakeShared<VertexData>();
	mVertexData->VertexCount = mProperties.VertexCount;
	mVertexData->VertexDescription = mVertexDescription;

	// Only the position stream is used as acceleration structure input. Skip the flag on other streams, as it can increase their alignment requirements.
	const VertexElement* positionElement = mVertexDescription->FindElement(VES_POSITION);
	for(u32 streamIndex = 0; streamIndex <= mVertexDescription->GetLargestStreamIndex(); streamIndex++)
	{
		if(!mVertexDescription->HasStream(streamIndex))
			continue;

		GpuBufferFlags vertexBufferFlags = flags;
		if(positionElement == nullptr || positionElement->GetStreamIndex() != streamIndex)
			vertexBufferFlags.Unset(GpuBufferFlag::AccelerationStructureInput);

		GpuBufferCreateInformation vertexBufferCreateInformation;
		vertexBufferCreateInformation.Type = GpuBufferType::Vertex;
		vertexBufferCreateInformation.Flags = vertexBufferFlags;
		vertexBufferCreateInformation.Memory = memory;
		vertexBufferCreateInformation.Vertex.ElementSize = mVertexData->VertexDescription->GetVertexStride(streamIndex);
		vertexBufferCreateInformation.Vertex.Count = mVertexData->VertexCount;

		TShared<GpuBuffer> vertexBuffer = gpuDevice->CreateGpuBuffer(vertexBufferCreateInformation);
		if(vertexBuffer != nullptr)
			vertexBuffer->SetName(StringUtility::Format("{0} vertices {1}", bufferNamePrefix, streamIndex));

		mVertexData->SetBuffer(streamIndex, vertexBuffer);
	}

	MeshBase::Initialize();
}

TShared<VertexData> Mesh::GetVertexData() const
{
	ASSERT_IF_NOT_RENDER_THREAD;

	return mVertexData;
}

TShared<GpuBuffer> Mesh::GetIndexBuffer() const
{
	ASSERT_IF_NOT_RENDER_THREAD;

	return mIndexBuffer;
}

TShared<VertexDescription> Mesh::GetVertexDescription() const
{
	ASSERT_IF_NOT_RENDER_THREAD;

	return mVertexDescription;
}

const TShared<RayTracingGeometry>& Mesh::GetOrCreateRayTracingGeometry()
{
	ASSERT_IF_NOT_RENDER_THREAD;

	if(mRayTracingGeometry == nullptr && mSupportsRayTracing)
	{
		const RayTracingGeometryFlags flags = gRenderRayTracingCompaction ? RayTracingGeometryFlag::AllowCompaction : RayTracingGeometryFlag::None;
		mRayTracingGeometry = RayTracingGeometry::Create(*GetApplication().GetPrimaryGpuDevice(), *mVertexData, mIndexBuffer, mProperties.SubMeshes, flags);

		// A mesh that has no geometry now never will, so later calls don't try again
		mSupportsRayTracing = mRayTracingGeometry != nullptr;
	}

	return mRayTracingGeometry;
}

const TShared<MorphShapeBuffers>& Mesh::GetMorphShapeBuffers() const
{
	ASSERT_IF_NOT_RENDER_THREAD;

	return mMorphShapeBuffers;
}

void Mesh::WriteData(const MeshData& meshData, MeshBoundsMode boundsMode, const TShared<GpuCommandBuffer>& commandBuffer)
{
	ASSERT_IF_NOT_RENDER_THREAD;

	const GpuBufferWriteFlags writeFlags = mFlags.IsSet(MeshFlag::Dynamic) && !mFlags.IsSet(MeshFlag::UnorderedAccess) ? GpuBufferWriteFlag::Discard : GpuBufferWriteFlag::Normal;

	// Indices
	const GpuBufferInformation& indexBufferInformation = mIndexBuffer->GetInformation();

	B3D_ENSURE(indexBufferInformation.Type == GpuBufferType::Index);
	const u32 indexBufferIndexSize = b3d::GpuBuffer::GetIndexSize(indexBufferInformation.Index.Type);

	u32 indicesSize = meshData.GetIndexBufferSize();
	u8* sourceIndexData = meshData.GetIndexData();

	if(meshData.GetIndexElementSize() != indexBufferIndexSize)
	{
		B3D_LOG(Error, LogMesh, "Provided index size doesn't match meshes index size. Needed: {0}. Got: {1}", indexBufferIndexSize, meshData.GetIndexElementSize());

		return;
	}

	if(indicesSize > mIndexBuffer->GetTotalSize())
	{
		indicesSize = mIndexBuffer->GetTotalSize();
		B3D_LOG(Error, LogMesh, "Index buffer values are being written out of valid range.");
	}

	GpuBufferUtility::Write(mIndexBuffer, 0, indicesSize, sourceIndexData, writeFlags, commandBuffer);

	// Vertices
	for(u32 streamIndex = 0; streamIndex <= mVertexDescription->GetLargestStreamIndex(); streamIndex++)
	{
		if(!mVertexDescription->HasStream(streamIndex))
			continue;

		if(!meshData.GetVertexDescription()->HasStream(streamIndex))
			continue;

		// Ensure both have the same sized vertices
		u32 myVertexSize = mVertexDescription->GetVertexStride(streamIndex);
		u32 otherVertexSize = meshData.GetVertexDescription()->GetVertexStride(streamIndex);
		if(myVertexSize != otherVertexSize)
		{
			B3D_LOG(Error, LogMesh, "Provided vertex size for stream {0} doesn't match meshes vertex size. "
								"Needed: {1}. Got: {2}",
				   streamIndex, myVertexSize, otherVertexSize);

			continue;
		}

		TShared<GpuBuffer> vertexBuffer = mVertexData->GetBuffer(streamIndex);

		u32 bufferSize = meshData.GetStreamSize(streamIndex);
		u8* sourceVertexBufferData = meshData.GetStreamData(streamIndex);

		if(bufferSize > vertexBuffer->GetTotalSize())
		{
			bufferSize = vertexBuffer->GetTotalSize();
			B3D_LOG(Error, LogMesh, "Vertex buffer values for stream \"{0}\" are being written out of valid range.", streamIndex);
		}

		GpuBufferUtility::Write(vertexBuffer, 0, bufferSize, sourceVertexBufferData, writeFlags, commandBuffer);
	}

	// The bottom level structure holds the old triangles until it is built again
	if(mRayTracingGeometry != nullptr)
		mRayTracingGeometry->MarkOutOfDate();

	if(boundsMode == MeshBoundsMode::Recalculate)
		UpdateBounds(meshData);
}

void Mesh::ReadData(MeshData& meshData, const TShared<GpuCommandBuffer>& commandBuffer)
{
	ASSERT_IF_NOT_RENDER_THREAD;

	const GpuBufferInformation& indexBufferInformation = mIndexBuffer->GetInformation();
	B3D_ENSURE(indexBufferInformation.Type == GpuBufferType::Index);

	IndexType indexType = IT_32BIT;
	if(mIndexBuffer)
		indexType = indexBufferInformation.Index.Type;

	const u32 indexBufferIndexSize = b3d::GpuBuffer::GetIndexSize(indexType);

	if(mIndexBuffer)
	{
		if(meshData.GetIndexElementSize() != indexBufferIndexSize)
		{
			B3D_LOG(Error, LogMesh, "Provided index size doesn't match meshes index size. Needed: {0}. Got: {1}", indexBufferIndexSize, meshData.GetIndexElementSize());
			return;
		}

		u32 indexElementSize = indexBufferIndexSize;

		u8* indices = nullptr;
		if(indexType == IT_16BIT)
			indices = (u8*)meshData.GetIndices16();
		else
			indices = (u8*)meshData.GetIndices32();

		u32 indexCountToCopy = std::min(mProperties.IndexCount, meshData.GetIndexCount());

		u32 indicesSize = indexCountToCopy * indexElementSize;
		if(indicesSize > meshData.GetIndexBufferSize())
		{
			B3D_LOG(Error, LogMesh, "Provided buffer doesn't have enough space to store mesh indices.");
			return;
		}

		GpuBufferUtility::Read(mIndexBuffer, 0, indicesSize, indices);
	}

	if(mVertexData)
	{
		// The buffers are in an unordered map, so each is read into the stream its key names, not the one its position would suggest
		for(const auto& [streamIndex, vertexBuffer] : mVertexData->GetBuffers())
		{
			if(!meshData.GetVertexDescription()->HasStream(streamIndex))
				continue;

			const GpuBufferInformation& vertexBufferInformation = vertexBuffer->GetInformation();
			B3D_ENSURE(vertexBufferInformation.Type == GpuBufferType::Vertex);

			// Ensure both have the same sized vertices
			u32 myVertexSize = mVertexDescription->GetVertexStride(streamIndex);
			u32 otherVertexSize = meshData.GetVertexDescription()->GetVertexStride(streamIndex);
			if(myVertexSize != otherVertexSize)
			{
				B3D_LOG(Error, LogMesh, "Provided vertex size for stream {0} doesn't match meshes vertex size. "
									"Needed: {1}. Got: {2}",
					   streamIndex, myVertexSize, otherVertexSize);

				continue;
			}

			u32 vertexCountToCopy = meshData.GetVertexCount();
			u32 bufferSize = vertexBufferInformation.Vertex.ElementSize * vertexCountToCopy;

			if(bufferSize > vertexBuffer->GetTotalSize())
			{
				B3D_LOG(Error, LogMesh, "Vertex buffer values for stream \"{0}\" are being read out of valid range.", streamIndex);
				continue;
			}

			u8* destination = meshData.GetStreamData(streamIndex);
			GpuBufferUtility::Read(vertexBuffer, 0, bufferSize, destination);
		}
	}
}

void Mesh::UpdateBounds(const MeshData& meshData)
{
	mProperties.Bounds = meshData.CalculateBounds();

	// TODO - Sync this to main-thread possibly?
}

void Mesh::CreateMorphShapeBuffers(const MorphShapeDeltas& deltas)
{
	// Deltas that don't match the mesh would make the deformation shader read out of bounds
	if(deltas.GetVertexCount() == mProperties.VertexCount && deltas.GetShapeCount() == mMorphShapes->GetShapeCount())
		mMorphShapeBuffers = MorphShapeBuffers::Create(*GetApplication().GetPrimaryGpuDevice(), deltas);
	else
	{
		B3D_LOG(Error, LogMesh, "The morph shape deltas of a mesh with {0} vertices and {1} morph shapes have {2} vertices and {3} shapes. The "
			"mesh's morph shapes won't animate.", mProperties.VertexCount, mMorphShapes->GetShapeCount(), deltas.GetVertexCount(), deltas.GetShapeCount());
	}
}

const TShared<MorphShapeBuffers>& Mesh::CreateMorphShapeBuffers(u32 deltaCount)
{
	ASSERT_IF_NOT_RENDER_THREAD;
	B3D_ASSERT(mMorphShapes);

	mMorphShapeBuffers = MorphShapeBuffers::Create(*GetApplication().GetPrimaryGpuDevice(), mProperties.VertexCount, deltaCount, mMorphShapes->GetShapeCount());

	return mMorphShapeBuffers;
}

TShared<Mesh> Mesh::Create(u32 vertexCount, u32 indexCount, const TShared<VertexDescription>& vertexDescription, MeshFlags flags, DrawOperationType primitiveType, IndexType indexType)
{
	MeshCreateInformation meshCreateInformation;
	meshCreateInformation.VertexCount = vertexCount;
	meshCreateInformation.IndexCount = indexCount;
	meshCreateInformation.VertexDescription = vertexDescription;
	meshCreateInformation.SubMeshes.push_back(SubMesh(0, indexCount, primitiveType));
	meshCreateInformation.Flags = flags;
	meshCreateInformation.IndexType = indexType;

	return Create(std::move(meshCreateInformation));
}

TShared<Mesh> Mesh::Create(MeshCreateInformation meshCreateInformation, const TShared<const MeshData>& initialData, const TShared<const MorphShapeDeltas>& initialMorphShapeDeltas)
{
	if(initialData)
		SetMeshLayout(meshCreateInformation, *initialData);

	const TShared<Mesh> mesh = B3DMakeSharedFromExisting<Mesh>(new(B3DAllocate<Mesh>()) Mesh(meshCreateInformation));
	mesh->SetShared(mesh);
	mesh->Initialize();

	if(initialData)
		mesh->WriteData(*initialData);

	if(initialMorphShapeDeltas && meshCreateInformation.MorphShapes)
		mesh->CreateMorphShapeBuffers(*initialMorphShapeDeltas);

	return mesh;
}

TShared<Mesh> Mesh::Create(const TShared<const MeshData>& initialMeshData, MeshFlags flags, DrawOperationType drawOp)
{
	MeshCreateInformation meshCreateInformation;
	meshCreateInformation.SubMeshes.push_back(SubMesh(0, initialMeshData->GetIndexCount(), drawOp));
	meshCreateInformation.Flags = flags;

	return Create(std::move(meshCreateInformation), initialMeshData);
}
}}
