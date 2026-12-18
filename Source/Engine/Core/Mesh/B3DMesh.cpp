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

const MeshCreateInformation MeshCreateInformation::kDefault = MeshCreateInformation();

Mesh::Mesh(const MeshCreateInformation& meshCreateInformation)
	: MeshBase(meshCreateInformation.VertexCount, meshCreateInformation.IndexCount, meshCreateInformation.SubMeshes), mMorphShapeDeltas(meshCreateInformation.MorphShapeDeltas), mVertexDescription(meshCreateInformation.VertexDescription), mFlags(meshCreateInformation.Flags), mIndexType(meshCreateInformation.IndexType), mSkeleton(meshCreateInformation.Skeleton), mMorphShapes(meshCreateInformation.MorphShapes)
{
}

Mesh::Mesh(const TShared<MeshData>& initialMeshData, const MeshCreateInformation& meshCreateInformation)
	: MeshBase(initialMeshData->GetVertexCount(), initialMeshData->GetIndexCount(), meshCreateInformation.SubMeshes), mCPUData(initialMeshData), mMorphShapeDeltas(meshCreateInformation.MorphShapeDeltas), mVertexDescription(initialMeshData->GetVertexDescription()), mFlags(meshCreateInformation.Flags), mIndexType(initialMeshData->GetIndexType()), mSkeleton(meshCreateInformation.Skeleton), mMorphShapes(meshCreateInformation.MorphShapes)
{}

Mesh::Mesh()
	: MeshBase(0, 0, DOT_TRIANGLE_LIST)
{}

TAsyncOp<void> Mesh::WriteData(const TShared<MeshData>& data, bool discardEntireBuffer)
{
	UpdateBounds(*data);
	UpdateCpuBuffer(0, *data);

	data->LockInternal();

	auto fnWriteMeshData = [&](const TShared<render::Mesh>& mesh, const TShared<MeshData>& meshData, const Bounds& bounds, bool shouldDiscardEntireBuffer, TAsyncOp<void>& asyncOp)
	{
		mesh->WriteData(*meshData, shouldDiscardEntireBuffer, false);
		mesh->mProperties.Bounds = bounds;
		meshData->UnlockInternal();
		asyncOp.CompleteOperation();
	};

	TAsyncOp<void> asyncOp;
	GetRenderThread().PostCommand([fnWriteMeshData = std::move(fnWriteMeshData), renderProxy = B3DGetRenderProxy(this), data, bounds = mProperties.Bounds, discardEntireBuffer, asyncOp]() mutable { fnWriteMeshData(renderProxy, data, bounds, discardEntireBuffer, asyncOp); }, "Mesh::WriteData", false, GetName());

	return asyncOp;
}

TAsyncOp<void> Mesh::ReadData(const TShared<MeshData>& data)
{
	data->LockInternal();

	auto fnReadMeshData = [&](const TShared<render::Mesh>& mesh, const TShared<MeshData>& meshData, TAsyncOp<void>& asyncOp)
	{
		mesh->ReadData(*meshData);
		meshData->UnlockInternal();
		asyncOp.CompleteOperation();
	};

	TAsyncOp<void> asyncOp;
	GetRenderThread().PostCommand([fnReadMeshData = std::move(fnReadMeshData), renderProxy = B3DGetRenderProxy(this), data, asyncOp]() mutable { fnReadMeshData(renderProxy, data, asyncOp); }, "Mesh::ReadData", false, GetName());

	return asyncOp;
}

TShared<MeshData> Mesh::AllocBuffer() const
{
	TShared<MeshData> meshData = B3DMakeShared<MeshData>(mProperties.VertexCount, mProperties.IndexCount, mVertexDescription, mIndexType);

	return meshData;
}

void Mesh::Initialize()
{
	mNeedsInitialUpload = mNeedsInitialUpload && gGpuAsyncUploads && !mFlags.IsSet(MeshFlag::Dynamic) && GetApplication().GetPrimaryGpuDevice() != nullptr;

	if(mCPUData != nullptr)
		UpdateBounds(*mCPUData);

	MeshBase::Initialize();

	if(mFlags.IsSet(MeshFlag::KeepCPUCopy) && mCPUData == nullptr && !mNeedsInitialUpload)
		CreateCpuBuffer();
}

void Mesh::UpdateBounds(const MeshData& meshData)
{
	mProperties.Bounds = meshData.CalculateBounds();

	MarkRenderProxyDataDirty();
}

TShared<render::RenderProxy> Mesh::CreateRenderProxy() const
{
	MeshCreateInformation meshCreateInformation;
	meshCreateInformation.VertexCount = mProperties.VertexCount;
	meshCreateInformation.IndexCount = mProperties.IndexCount;
	meshCreateInformation.VertexDescription = mVertexDescription;
	meshCreateInformation.SubMeshes = mProperties.SubMeshes;
	meshCreateInformation.Flags = mFlags;
	meshCreateInformation.IndexType = mIndexType;
	meshCreateInformation.Skeleton = mSkeleton;
	meshCreateInformation.MorphShapes = mMorphShapes;
	meshCreateInformation.MorphShapeDeltas = mMorphShapeDeltas;

	render::Mesh* renderProxy = new(B3DAllocate<render::Mesh>()) render::Mesh(mCPUData, meshCreateInformation, mProperties.Bounds, mNeedsInitialUpload ? GpuObjectCreateFlag::AsyncInitialUpload : GpuObjectCreateFlag::None);

	TShared<render::RenderProxy> renderProxyShared = B3DMakeSharedFromExisting<render::Mesh>(renderProxy);
	renderProxyShared->SetShared(renderProxyShared);

	if(!mFlags.IsSet(MeshFlag::KeepCPUCopy))
	{
		mCPUData = nullptr;
		mMorphShapeDeltas = nullptr;
	}

	return renderProxyShared;
}

void Mesh::UpdateCpuBuffer(u32 subresourceIndex, const MeshData& pixelData)
{
	if(!mFlags.IsSet(MeshFlag::KeepCPUCopy))
		return;

	if(subresourceIndex > 0)
	{
		B3D_LOG(Error, LogMesh, "Invalid subresource index: {0}. Supported range: 0 .. 1.", subresourceIndex);
		return;
	}

	if(pixelData.GetIndexCount() != mProperties.IndexCount ||
	   pixelData.GetVertexCount() != mProperties.VertexCount ||
	   pixelData.GetIndexType() != mIndexType ||
	   pixelData.GetVertexDescription()->GetVertexStride() != mVertexDescription->GetVertexStride())
	{
		B3D_LOG(Error, LogMesh, "Provided buffer is not of valid dimensions or format in order to update this mesh.");
		return;
	}

	if(!B3D_ENSURE_LOG(mCPUData->GetSize() == pixelData.GetSize(), "Buffer sizes don't match."))
		return;

	u8* dest = mCPUData->GetData();
	u8* src = pixelData.GetData();

	memcpy(dest, src, pixelData.GetSize());
}

void Mesh::CreateCpuBuffer()
{
	mCPUData = AllocBuffer();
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
	{
		bytes->Write(morphShapeDeltas->GetVertexRanges().Data(), byteCounts.MorphVertexRangeByteCount);
		bytes->Write(morphShapeDeltas->GetDeltas().Data(), byteCounts.MorphDeltaByteCount);
	}

	bytes->Seek(0);

	const TShared<MeshStreamingMetaData> metaData = B3DMakeShared<MeshStreamingMetaData>();
	metaData->LevelsOfDetail.push_back(std::move(byteCounts));

	UUID id = UUID::kEmpty;
	for(const StreamingDataPackageEntry& previous : previousStreamingData)
	{
		const MeshStreamingMetaData* const previousMetaData = previous.MetaData != nullptr ? previous.MetaData->As<MeshStreamingMetaData>() : nullptr;
		if(previousMetaData != nullptr && previousMetaData->FirstLevelOfDetail == metaData->FirstLevelOfDetail &&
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

	if(mNeedsInitialUpload && validSources.size() != 1)
	{
		loadOperation.CompleteOperation(Result::Fail("Expected one complete set of buffers for mesh level zero."));
		return loadOperation;
	}

	const bool uploadFromFile = mNeedsInitialUpload && !mFlags.IsSet(MeshFlag::KeepCPUCopy);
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

			// Points into the bytes that were read. Its deleter keeps them alive until the render thread has written them.
			const TShared<MeshData> meshData = B3DMakeSharedFromExisting(
				new(B3DAllocate<MeshData>()) MeshData(mProperties.VertexCount, mProperties.IndexCount, mVertexDescription, mIndexType, bytes->Data()),
				[bytes](MeshData* data) { B3DDelete(data); });

			const MeshLevelOfDetailByteCounts& byteCounts = validSources[sourceIndex].PackageEntry.MetaData->As<MeshStreamingMetaData>()->LevelsOfDetail[0];

			TShared<MorphShapeDeltas> morphShapeDeltas;
			if(byteCounts.MorphVertexRangeByteCount > 0)
			{
				morphShapeDeltas = MorphShapeDeltas::Create(mProperties.VertexCount, byteCounts.MorphDeltaByteCount / MorphShapeDeltas::kDeltaSize, mMorphShapes->GetShapeCount());

				const u8* const vertexRangeBytes = bytes->Data() + meshData->GetSize();
				memcpy(morphShapeDeltas->GetVertexRanges().Data(), vertexRangeBytes, byteCounts.MorphVertexRangeByteCount);
				memcpy(morphShapeDeltas->GetDeltas().Data(), vertexRangeBytes + byteCounts.MorphVertexRangeByteCount, byteCounts.MorphDeltaByteCount);
			}

			if(mNeedsInitialUpload)
			{
				mCPUData = meshData;
				mMorphShapeDeltas = morphShapeDeltas;
				uploadBytes = bytes;
			}
			else
			{
				if(mFlags.IsSet(MeshFlag::KeepCPUCopy))
				{
					UpdateCpuBuffer(0, *meshData);
					mMorphShapeDeltas = morphShapeDeltas;
				}

				GetRenderThread().PostCommand([renderProxy = B3DGetRenderProxy(this), meshData, morphShapeDeltas, isDynamic = mFlags.IsSet(MeshFlag::Dynamic)]
				{
					renderProxy->WriteData(*meshData, isDynamic, false);

					if(morphShapeDeltas != nullptr)
						renderProxy->CreateMorphShapeBuffers(*morphShapeDeltas);
				}, "Mesh::LoadStreamingData", false, GetName());
			}
		}

		if(!areAllSourcesRead)
		{
			loadOperation.CompleteOperation(Result::Fail("Not all of its vertices and indices could be read."));
			return loadOperation;
		}

		if(!mNeedsInitialUpload)
		{
			loadOperation.CompleteOperation(Result::Success());
			return loadOperation;
		}
	}

	mNeedsInitialUpload = false;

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

	TShared<Mesh> meshPtr = CreateShared(meshCreateInformation);
	return B3DStaticResourceCast<Mesh>(GetResources().CreateResourceHandle(meshPtr));
}

HMesh Mesh::Create(const MeshCreateInformation& meshCreateInformation)
{
	TShared<Mesh> meshPtr = CreateShared(meshCreateInformation);
	return B3DStaticResourceCast<Mesh>(GetResources().CreateResourceHandle(meshPtr));
}

HMesh Mesh::Create(const TShared<MeshData>& initialMeshData, const MeshCreateInformation& meshCreateInformation)
{
	TShared<Mesh> meshPtr = CreateShared(initialMeshData, meshCreateInformation);
	return B3DStaticResourceCast<Mesh>(GetResources().CreateResourceHandle(meshPtr));
}

HMesh Mesh::Create(const TShared<MeshData>& initialMeshData, MeshFlags flags, DrawOperationType primitiveType)
{
	TShared<Mesh> meshPtr = CreateShared(initialMeshData, flags, primitiveType);
	return B3DStaticResourceCast<Mesh>(GetResources().CreateResourceHandle(meshPtr));
}

TShared<Mesh> Mesh::CreateShared(const MeshCreateInformation& meshCreateInformation)
{
	TShared<Mesh> mesh = B3DMakeSharedFromExisting<Mesh>(new(B3DAllocate<Mesh>()) Mesh(meshCreateInformation));
	mesh->SetShared(mesh);
	mesh->Initialize();

	return mesh;
}

TShared<Mesh> Mesh::CreateShared(const TShared<MeshData>& initialMeshData, const MeshCreateInformation& meshCreateInformation)
{
	TShared<Mesh> mesh = B3DMakeSharedFromExisting<Mesh>(new(B3DAllocate<Mesh>()) Mesh(initialMeshData, meshCreateInformation));
	mesh->SetShared(mesh);
	mesh->Initialize();

	return mesh;
}

TShared<Mesh> Mesh::CreateShared(const TShared<MeshData>& initialMeshData, MeshFlags flags, DrawOperationType primitiveType)
{
	MeshCreateInformation meshCreateInformation;
	meshCreateInformation.Flags = flags;
	meshCreateInformation.SubMeshes.push_back(SubMesh(0, initialMeshData->GetIndexCount(), primitiveType));

	TShared<Mesh> mesh = B3DMakeSharedFromExisting<Mesh>(new(B3DAllocate<Mesh>()) Mesh(initialMeshData, meshCreateInformation));
	mesh->SetShared(mesh);
	mesh->Initialize();

	return mesh;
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
Mesh::Mesh(const TShared<MeshData>& initialMeshData, const MeshCreateInformation& meshCreateInformation, const Bounds& bounds, GpuObjectCreateFlags flags)
	: MeshBase(meshCreateInformation.VertexCount, meshCreateInformation.IndexCount, meshCreateInformation.SubMeshes), mVertexData(nullptr), mIndexBuffer(nullptr), mVertexDescription(meshCreateInformation.VertexDescription), mFlags(meshCreateInformation.Flags), mIndexType(meshCreateInformation.IndexType), mBufferCreateFlags(flags), mTempInitialMeshData(initialMeshData), mTempInitialMorphShapeDeltas(meshCreateInformation.MorphShapeDeltas), mSkeleton(meshCreateInformation.Skeleton), mMorphShapes(meshCreateInformation.MorphShapes)
{
	B3D_ASSERT(!flags.IsSet(GpuObjectCreateFlag::AsyncInitialUpload) || (initialMeshData == nullptr && meshCreateInformation.MorphShapeDeltas == nullptr));
	mProperties.Bounds = bounds;
}

Mesh::~Mesh()
{
	ASSERT_IF_NOT_RENDER_THREAD;

	mRayTracingGeometry = nullptr;
	mVertexData = nullptr;
	mIndexBuffer = nullptr;
	mVertexDescription = nullptr;
	mTempInitialMeshData = nullptr;
	mTempInitialMorphShapeDeltas = nullptr;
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

	GpuObjectCreateFlags indexBufferFlags = mBufferCreateFlags;
	if(mProperties.IndexCount == 0)
		indexBufferFlags.Unset(GpuObjectCreateFlag::AsyncInitialUpload);

	mIndexBuffer = gpuDevice->CreateGpuBuffer(indexBufferCreateInformation, indexBufferFlags);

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

		TShared<GpuBuffer> vertexBuffer = gpuDevice->CreateGpuBuffer(vertexBufferCreateInformation, mBufferCreateFlags);

		mVertexData->SetBuffer(streamIndex, vertexBuffer);
	}

	// TODO Low priority - DX11 (and maybe OpenGL)? allow an optimization that allows you to set
	// buffer data upon buffer construction, instead of setting it in a second step like I do here
	if(mTempInitialMeshData != nullptr)
	{
		WriteData(*mTempInitialMeshData, mFlags.IsSet(MeshFlag::Dynamic));
		mTempInitialMeshData = nullptr;
	}

	// Uploaded like the vertex data
	if(mMorphShapes != nullptr && mTempInitialMorphShapeDeltas != nullptr)
	{
		CreateMorphShapeBuffers(*mTempInitialMorphShapeDeltas);
		mTempInitialMorphShapeDeltas = nullptr;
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

void Mesh::WriteData(const MeshData& meshData, bool discardEntireBuffer, bool performUpdateBounds, const TShared<GpuCommandBuffer>& commandBuffer)
{
	ASSERT_IF_NOT_RENDER_THREAD;

	if(discardEntireBuffer)
	{
		if(mFlags.IsSet(MeshFlag::Static))
		{
			B3D_LOG(Warning, LogMesh, "Buffer discard is enabled but buffer was not created as dynamic. Disabling discard.");
			discardEntireBuffer = false;
		}
	}
	else
	{
		if(mFlags.IsSet(MeshFlag::Dynamic))
		{
			B3D_LOG(Warning, LogMesh, "Buffer discard is not enabled but buffer was created as dynamic. Enabling discard.");
			discardEntireBuffer = true;
		}
	}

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

	GpuBufferUtility::Write(mIndexBuffer, 0, indicesSize, sourceIndexData, discardEntireBuffer ? GpuBufferWriteFlag::Discard : GpuBufferWriteFlag::Normal, commandBuffer);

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

		GpuBufferUtility::Write(vertexBuffer, 0, bufferSize, sourceVertexBufferData, discardEntireBuffer ? GpuBufferWriteFlag::Discard : GpuBufferWriteFlag::Normal, commandBuffer);
	}

	// The bottom level structure holds the old triangles until it is built again
	if(mRayTracingGeometry != nullptr)
		mRayTracingGeometry->MarkOutOfDate();

	if(performUpdateBounds)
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
	B3D_ASSERT(mMorphShapes && mBufferCreateFlags.IsSet(GpuObjectCreateFlag::AsyncInitialUpload));

	mMorphShapeBuffers = MorphShapeBuffers::Create(*GetApplication().GetPrimaryGpuDevice(), mProperties.VertexCount, deltaCount, mMorphShapes->GetShapeCount(), mBufferCreateFlags);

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

	TShared<Mesh> mesh = B3DMakeSharedFromExisting<Mesh>(new(B3DAllocate<Mesh>()) Mesh(nullptr, meshCreateInformation));
	mesh->SetShared(mesh);
	mesh->Initialize();

	return mesh;
}

TShared<Mesh> Mesh::Create(const MeshCreateInformation& meshCreateInformation)
{
	TShared<Mesh> mesh = B3DMakeSharedFromExisting<Mesh>(new(B3DAllocate<Mesh>()) Mesh(nullptr, meshCreateInformation));

	mesh->SetShared(mesh);
	mesh->Initialize();

	return mesh;
}

TShared<Mesh> Mesh::Create(const TShared<MeshData>& initialMeshData, const MeshCreateInformation& meshCreateInformation)
{
	MeshCreateInformation meshCreateInformationCopy = meshCreateInformation;
	meshCreateInformationCopy.VertexCount = initialMeshData->GetVertexCount();
	meshCreateInformationCopy.IndexCount = initialMeshData->GetIndexCount();
	meshCreateInformationCopy.VertexDescription = initialMeshData->GetVertexDescription();
	meshCreateInformationCopy.IndexType = initialMeshData->GetIndexType();

	TShared<Mesh> mesh =
		B3DMakeSharedFromExisting<Mesh>(new(B3DAllocate<Mesh>()) Mesh(initialMeshData, meshCreateInformationCopy));

	mesh->SetShared(mesh);
	mesh->Initialize();

	return mesh;
}

TShared<Mesh> Mesh::Create(const TShared<MeshData>& initialMeshData, MeshFlags flags, DrawOperationType drawOp)
{
	MeshCreateInformation meshCreateInformation;
	meshCreateInformation.VertexCount = initialMeshData->GetVertexCount();
	meshCreateInformation.IndexCount = initialMeshData->GetIndexCount();
	meshCreateInformation.VertexDescription = initialMeshData->GetVertexDescription();
	meshCreateInformation.IndexType = initialMeshData->GetIndexType();
	meshCreateInformation.SubMeshes.push_back(SubMesh(0, initialMeshData->GetIndexCount(), drawOp));
	meshCreateInformation.Flags = flags;

	TShared<Mesh> mesh =
		B3DMakeSharedFromExisting<Mesh>(new(B3DAllocate<Mesh>()) Mesh(initialMeshData, meshCreateInformation));

	mesh->SetShared(mesh);
	mesh->Initialize();

	return mesh;
}
}}
