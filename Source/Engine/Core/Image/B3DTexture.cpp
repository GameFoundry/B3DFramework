//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Image/B3DTexture.h"

#include "B3DApplication.h"
#include "RTTI/B3DTextureRTTI.h"
#include "FileSystem/B3DDataStream.h"
#include "Debug/B3DDebug.h"
#include "CoreObject/B3DRenderThread.h"
#include "Threading/B3DAsyncOp.h"
#include "Resources/B3DResources.h"
#include "Image/B3DPixelUtility.h"
#include "GpuBackend/B3DGpuCommandBuffer.h"
#include "GpuBackend/B3DGpuAsyncUploader.h"
#include "GpuBackend/B3DGpuBackend.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuPageMappingQueue.h"
#include "Renderer/B3DRenderer.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "GpuBackend/B3DGpuDeviceCapabilities.h"
#include "FrameGraph/B3DFrameGraph.h"
#include "GpuBackend/B3DGpuTransferQueue.h"
#include "GpuBackend/Allocators/B3DGpuResource.h"
#include "Utility/B3DUUID.h"

using namespace b3d;

namespace
{
	bool MatchesMipLevel(const TextureProperties& properties, const PixelData& data, u32 mipLevel)
	{
		u32 width, height, depth;
		PixelUtility::GetSizeForMipLevel(properties.Width, properties.Height, properties.Depth, mipLevel, width, height, depth);

		return data.GetWidth() == width && data.GetHeight() == height && data.GetDepth() == depth && data.GetFormat() == properties.Format;
	}
}

TextureCreateInformation TextureCreateInformation::CreateFromPixelData(const PixelData& pixelData)
{
	TextureCreateInformation createInformation;
	createInformation.Type = pixelData.GetDepth() > 1 ? TEX_TYPE_3D : TEX_TYPE_2D;
	createInformation.Width = pixelData.GetWidth();
	createInformation.Height = pixelData.GetHeight();
	createInformation.Depth = pixelData.GetDepth();
	createInformation.Format = pixelData.GetFormat();

	return createInformation;
}

TextureCreateInformation TextureCreateInformation::Create2D(PixelFormat format, u32 width, u32 height, TextureUsageFlags usage)
{
	TextureCreateInformation createInformation;
	createInformation.Format = format;
	createInformation.Width = width;
	createInformation.Height = height;
	createInformation.Usage = usage;
	createInformation.SampleCount = 1;

	return createInformation;
}

const TextureCopyInformation TextureCopyInformation::kDefault = TextureCopyInformation();
const TextureBlitInformation TextureBlitInformation::kDefault = TextureBlitInformation();

TextureProperties::TextureProperties(const TextureCreateInformation& createInformation)
	:TextureInformation(createInformation)
{
}

bool TextureProperties::HasAlpha() const
{
	return PixelUtility::HasAlpha(Format);
}

u32 TextureProperties::GetFaceCount() const
{
	u32 facesPerSlice = Type == TEX_TYPE_CUBE_MAP ? 6 : 1;

	return facesPerSlice * ArraySliceCount;
}

TextureSurface TextureProperties::ResolveSurface(const TextureSurface& surface, TextureType type, u32 faceCount, u32 mipLevelCount, bool isStorage)
{
	TextureSurface output = surface;
	if(output.MipLevelCount == 0)
		output.MipLevelCount = mipLevelCount - std::min(surface.MipLevel, mipLevelCount);

	if(output.FaceCount == 0)
		output.FaceCount = faceCount - std::min(surface.Face, faceCount);

	if(output.ViewType == TextureViewType::Default)
	{
		switch(type)
		{
		case TEX_TYPE_1D:
			output.ViewType = faceCount > 1 ? TextureViewType::Texture1DArray : TextureViewType::Texture1D;
			break;
		case TEX_TYPE_3D:
			output.ViewType = TextureViewType::Texture3D;
			break;
		case TEX_TYPE_CUBE_MAP:
			if(isStorage)
				output.ViewType = TextureViewType::Texture2DArray;
			else
				output.ViewType = faceCount > 6 ? TextureViewType::TextureCubeArray : TextureViewType::TextureCube;
			break;
		case TEX_TYPE_2D:
		default:
			output.ViewType = faceCount > 1 ? TextureViewType::Texture2DArray : TextureViewType::Texture2D;
			break;
		}
	}

	return output;
}

bool TextureProperties::ValidateSurface(const TextureSurface& surface, bool isStorage) const
{
	const u32 faceCount = GetFaceCount();
	const u32 mipLevelCount = MipMapCount + 1;
	const TextureSurface view = ResolveSurface(surface, isStorage);

	const char* error = nullptr;
	if(view.MipLevel >= mipLevelCount || view.MipLevelCount > mipLevelCount - view.MipLevel || view.Face >= faceCount || view.FaceCount > faceCount - view.Face)
		error = "The surface is outside of the texture.";
	else if(SampleCount > 1 && view.ViewType != TextureViewType::Texture2D && view.ViewType != TextureViewType::Texture2DArray)
		error = "Textures with multiple samples can only have 2D views.";
	else
	{
		switch(view.ViewType)
		{
		case TextureViewType::Texture1D:
		case TextureViewType::Texture1DArray:
			if(Type != TEX_TYPE_1D)
				error = "1D views need a 1D texture.";
			break;
		case TextureViewType::Texture2D:
		case TextureViewType::Texture2DArray:
			if(Type != TEX_TYPE_2D && Type != TEX_TYPE_CUBE_MAP)
				error = "2D views need a 2D texture or a cube map.";
			break;
		case TextureViewType::Texture3D:
			if(Type != TEX_TYPE_3D)
				error = "3D views need a 3D texture.";
			break;
		case TextureViewType::TextureCube:
		case TextureViewType::TextureCubeArray:
			if(Type != TEX_TYPE_CUBE_MAP)
				error = "Cube views need a cube map.";
			else if(isStorage)
				error = "Cube views cannot be storage views.";
			else if(view.Face % 6 != 0 || view.FaceCount % 6 != 0)
				error = "Cube views must view whole cubes.";
			break;
		default:
			break;
		}

		if(error == nullptr)
		{
			const bool isSingleCube = view.ViewType == TextureViewType::TextureCube;
			const bool isSingleSlice = view.ViewType == TextureViewType::Texture1D || view.ViewType == TextureViewType::Texture2D;
			if((isSingleSlice && (view.Face != 0 || view.FaceCount != 1)) || (isSingleCube && (view.Face != 0 || view.FaceCount != 6)))
				error = "Non-array views can only view the first slice or cube. View the surface as an array instead.";
		}
	}

	if(error != nullptr)
	{
		B3D_LOG(Error, LogRenderBackend, "Invalid view of texture surface (mip {0}, count {1}, face {2}, count {3}, view type {4}). {5}", surface.MipLevel,
			surface.MipLevelCount, surface.Face, surface.FaceCount, (u32)view.ViewType, error);
		return false;
	}

	return true;
}

void TextureProperties::MapFromSubresourceIndex(u32 subresourceIndex, u32& outFace, u32& outMip) const
{
	u32 mipmapCount = MipMapCount + 1;

	outFace = Math::FloorToInt((subresourceIndex) / (float)mipmapCount);
	outMip = subresourceIndex % mipmapCount;
}

u32 TextureProperties::MapToSubresourceIndex(u32 face, u32 mip) const
{
	return face * (MipMapCount + 1) + mip;
}

TShared<PixelData> TextureProperties::AllocBuffer(u32 face, u32 mipLevel) const
{
	u32 width = Width;
	u32 height = Height;
	u32 depth = Depth;

	for(u32 mipIndex = 0; mipIndex < mipLevel; mipIndex++)
	{
		if(width != 1) width /= 2;
		if(height != 1) height /= 2;
		if(depth != 1) depth /= 2;
	}

	TShared<PixelData> dst = B3DMakeShared<PixelData>(width, height, depth, Format);
	dst->AllocateInternalBuffer();

	return dst;
}

Texture::Texture(const TextureCreateInformation& createInformation)
	: Resource(true, createInformation.Name), mProperties(createInformation)
{ }

TShared<render::RenderProxy> Texture::CreateRenderProxy() const
{
	const TShared<GpuDevice>& gpuDevice = GetApplication().GetPrimaryGpuDevice();
	if(!gpuDevice)
		return nullptr;

	const GpuObjectCreateFlags flags = GpuObjectCreateFlag::DeferredInitialize | GpuObjectCreateFlag::RenderThreadDestroy;
	return gpuDevice->CreateTexture(mProperties, flags);
}

TAsyncOp<void> Texture::WriteData(const TShared<const PixelData>& data, u32 face, u32 mipLevel, bool discardEntireBuffer)
{
	TAsyncOp<void> operation;
	if(!B3D_ENSURE(data && face < mProperties.GetFaceCount() && mipLevel <= mProperties.MipMapCount))
	{
		operation.CompleteOperation();
		return operation;
	}

	const bool cachePixels = mProperties.Usage.IsSet(TextureUsageFlag::CPUCached);
	if(cachePixels && !B3D_ENSURE_LOG(MatchesMipLevel(mProperties, *data, mipLevel), "Cached pixels must match the mip level's dimensions and format."))
	{
		operation.CompleteOperation();
		return operation;
	}

	const TShared<render::Texture>& renderProxy = B3DGetRenderProxy(this);
	if(!B3D_ENSURE_LOG(data->Lock(GpuResourceData::Access::Read), "Cannot upload data while it is locked for writing."))
	{
		operation.CompleteOperation();
		return operation;
	}

	if(cachePixels)
		CacheCPUPixelData(data, face, mipLevel);

	if(!renderProxy)
	{
		data->Unlock();
		operation.CompleteOperation();
		return operation;
	}

	GetRenderThread().PostCommand([renderProxy, face, mipLevel, data, discardEntireBuffer, operation]() mutable
	{
		const render::TextureWriteFlags flags = discardEntireBuffer ? render::TextureWriteFlag::Discard : render::TextureWriteFlag::Normal;
		render::TextureUtility::Write(renderProxy, *data, mipLevel, face, flags);

		data->Unlock();
		operation.CompleteOperation();
	}, "Texture::WriteData", false, GetName());

	return operation;
}

TAsyncOp<void> Texture::ReadData(const TShared<PixelData>& data, u32 face, u32 mipLevel)
{
	TAsyncOp<void> operation;
	if(!B3D_ENSURE_LOG(data && data->Lock(GpuResourceData::Access::Write), "Readback requires an unused destination buffer."))
	{
		operation.CompleteOperation();
		return operation;
	}

	GetRenderThread().PostCommand([renderProxy = B3DGetRenderProxy(this), face, mipLevel, data, operation]() mutable
	{
		render::TextureUtility::Read(renderProxy, *data, mipLevel, face);
		data->Unlock();
		operation.CompleteOperation();
	}, "Texture::ReadData", false, GetName());

	return operation;
}

TAsyncOp<TShared<PixelData>> Texture::ReadData(u32 face, u32 mipLevel)
{
	TAsyncOp<TShared<PixelData>> op;

	auto fnReadDataAsync = [texture = B3DGetRenderProxy(this), face, mipLevel, op]() mutable
	{
		TShared<PixelData> output = texture->GetProperties().AllocBuffer(face, mipLevel);
		render::TextureUtility::Read(texture, *output, mipLevel, face);

		op.CompleteOperation(output);
	};

	GetRenderThread().PostCommand(fnReadDataAsync, "Texture::ReadData", false, GetName());
	return op;
}

u32 Texture::CalculateSize() const
{
	return mProperties.GetFaceCount() * PixelUtility::GetMemorySize(mProperties.Width, mProperties.Height, mProperties.Depth, mProperties.Format);
}

void Texture::CacheCPUPixelData(const TShared<const PixelData>& data, u32 face, u32 mipLevel)
{
	if(mCPUSubresourceData.empty())
		mCPUSubresourceData.resize(mProperties.GetFaceCount() * (mProperties.MipMapCount + 1));

	mCPUSubresourceData[mProperties.MapToSubresourceIndex(face, mipLevel)] = data;
}

TShared<const PixelData> Texture::GetCachedData(u32 face, u32 mipLevel) const
{
	if(mCPUSubresourceData.empty() || !B3D_ENSURE(face < mProperties.GetFaceCount() && mipLevel <= mProperties.MipMapCount))
		return nullptr;

	return mCPUSubresourceData[mProperties.MapToSubresourceIndex(face, mipLevel)];
}

void Texture::ReadCachedData(PixelData& data, u32 face, u32 mipLevel) const
{
	if(!B3D_ENSURE(mProperties.Usage.IsSet(TextureUsageFlag::CPUCached) && face < mProperties.GetFaceCount() && mipLevel <= mProperties.MipMapCount))
		return;

	if(!B3D_ENSURE_LOG(MatchesMipLevel(mProperties, data, mipLevel), "The destination must match the mip level's dimensions and format."))
		return;

	const TShared<const PixelData> pixels = GetCachedData(face, mipLevel);
	if(!pixels)
		memset(data.GetData(), 0, data.GetSize());
	else if(pixels.get() != &data)
		PixelUtility::BulkPixelConversion(*pixels, data);
}

Vector<TShared<StreamingData>> Texture::CreateStreamingData(const Vector<StreamingDataPackageEntry>& previousStreamingData)
{
	const u32 mipLevelCount = mProperties.MipMapCount + 1;
	const u32 mipTailFirstLevel = PixelUtility::GetMipTailFirstLevel(mProperties.Width, mProperties.Height, mProperties.Depth, mProperties.Format,
		mipLevelCount, kStreamingDataMipTailByteCountThreshold);
	const bool isCpuCached = mProperties.Usage.IsSetAny(TextureUsageFlag::CPUCached);

	Vector<TShared<StreamingData>> output;
	const u32 faceCount = mProperties.GetFaceCount();
	for(u32 face = 0; face < faceCount; face++)
	{
		// One entry for each mip level before the tail, and one for the tail
		u32 entryMipLevelCount = 0;
		for(u32 firstMipLevel = 0; firstMipLevel < mipLevelCount; firstMipLevel += entryMipLevelCount)
		{
			entryMipLevelCount = firstMipLevel < mipTailFirstLevel ? 1 : mipLevelCount - firstMipLevel;

			const u32 byteCount = PixelUtility::GetMipLevelRangeMemorySize(mProperties.Width, mProperties.Height, mProperties.Depth, mProperties.Format,
				firstMipLevel, entryMipLevelCount);
			const TShared<MemoryDataStream> bytes = B3DMakeShared<MemoryDataStream>(byteCount);

			u32 levelOffset = 0;
			for(u32 mipLevel = firstMipLevel; mipLevel < firstMipLevel + entryMipLevelCount; mipLevel++)
			{
				u32 mipWidth, mipHeight, mipDepth;
				PixelUtility::GetSizeForMipLevel(mProperties.Width, mProperties.Height, mProperties.Depth, mipLevel, mipWidth, mipHeight, mipDepth);

				const TShared<PixelData> levelPixels = B3DMakeShared<PixelData>(mipWidth, mipHeight, mipDepth, mProperties.Format);
				levelPixels->SetExternalBuffer(bytes->Data() + levelOffset);
				levelOffset += levelPixels->GetSize();

				if(isCpuCached)
					ReadCachedData(*levelPixels, face, mipLevel);
				else
					ReadData(levelPixels, face, mipLevel);
			}

			UUID id = UUID::kEmpty;
			for(const StreamingDataPackageEntry& previous : previousStreamingData)
			{
				const TextureStreamingMetaData* const previousMetaData = previous.MetaData != nullptr ? previous.MetaData->As<TextureStreamingMetaData>() : nullptr;
				if(previousMetaData != nullptr && previousMetaData->Format.IsGeneric() && previousMetaData->Face == face && previousMetaData->FirstMipLevel == firstMipLevel &&
					previousMetaData->MipLevelCount == entryMipLevelCount)
				{
					id = previous.Id;
				}
			}

			if(id.Empty())
				id = UUIDGenerator::GenerateRandom();

			const TShared<TextureStreamingMetaData> metaData = B3DMakeShared<TextureStreamingMetaData>(face, firstMipLevel, entryMipLevelCount, mProperties.Format);
			const TShared<TextureStreamingData> streamingData = TextureStreamingData::CreateShared(metaData, bytes);
			streamingData->SetId(id);

			// Named after the part of the texture it holds, which is unique among its StreamingData. A loaded resource is named after its
			// entry's file name, so the name holds no '/' or '.' to stay the same once loaded.
			if(entryMipLevelCount == 1)
				streamingData->SetName(StringUtility::Format("Face{0}-Mip{1}", face, firstMipLevel));
			else
				streamingData->SetName(StringUtility::Format("Face{0}-Mips{1}-{2}", face, firstMipLevel, firstMipLevel + entryMipLevelCount - 1));

			output.push_back(streamingData);
		}
	}

	// The render thread runs the reads in order, so once it runs this command every read has completed
	if(!isCpuCached)
		GetRenderThread().PostCommand([] {}, "Texture::CreateStreamingData", true, GetName());

	return output;
}

TAsyncOp<Result> Texture::LoadStreamingData(TArrayView<const StreamingDataSource> sources, StreamingDataLoadFlags flags)
{
	const u32 mipLevelCount = mProperties.MipMapCount + 1;

	u32 firstMipLevel = mipLevelCount;
	u32 endMipLevel = 0;
	bool areAllSourcesGeneric = true;
	Vector<StreamingDataSource> validSources;
	for(const StreamingDataSource& source : sources)
	{
		const UUID& streamingDataId = source.PackageEntry.Id;
		const TShared<const StreamingMetaData>& metaData = source.PackageEntry.MetaData;
		const TextureStreamingMetaData* const textureMetaData = metaData != nullptr ? metaData->As<TextureStreamingMetaData>() : nullptr;
		if(textureMetaData == nullptr)
		{
			B3D_LOG(Error, LogTexture, "Cannot load streaming data {0} into texture '{1}': its meta-data isn't texture streaming meta-data.", streamingDataId, GetName());
			continue;
		}

		if(textureMetaData->Face >= mProperties.GetFaceCount() || textureMetaData->MipLevelCount == 0 || textureMetaData->FirstMipLevel >= mipLevelCount ||
			textureMetaData->MipLevelCount > mipLevelCount - textureMetaData->FirstMipLevel)
		{
			B3D_LOG(Error, LogTexture, "Cannot load streaming data {0} into texture '{1}': it holds {2} mip levels from level {3} of face {4}, which the texture "
				"doesn't have.", streamingDataId, GetName(), textureMetaData->MipLevelCount, textureMetaData->FirstMipLevel, textureMetaData->Face);
			continue;
		}

		if(textureMetaData->PixelFormat <= PF_UNKNOWN || textureMetaData->PixelFormat >= PF_COUNT || (textureMetaData->PixelFormat != mProperties.Format && (PixelUtility::IsCompressed(textureMetaData->PixelFormat) || PixelUtility::IsCompressed(mProperties.Format))))
		{
			B3D_LOG(Error, LogTexture, "Cannot load streaming data {0} into texture '{1}' with an unsupported source format.", streamingDataId, GetName());
			continue;
		}

		// Only the loader knows how large the levels are in another format
		const u32 expectedByteCount = PixelUtility::GetMipLevelRangeMemorySize(mProperties.Width, mProperties.Height, mProperties.Depth, textureMetaData->PixelFormat,
			textureMetaData->FirstMipLevel, textureMetaData->MipLevelCount);
		if(textureMetaData->Format.IsGeneric() && source.Location.ByteCount != expectedByteCount)
		{
			B3D_LOG(Error, LogTexture, "Cannot load streaming data {0} into texture '{1}': it holds {2} bytes instead of {3}.", streamingDataId, GetName(),
				source.Location.ByteCount, expectedByteCount);
			continue;
		}

		firstMipLevel = std::min(firstMipLevel, textureMetaData->FirstMipLevel);
		endMipLevel = std::max(endMipLevel, textureMetaData->FirstMipLevel + textureMetaData->MipLevelCount);
		areAllSourcesGeneric &= textureMetaData->Format.IsGeneric();
		validSources.push_back(source);
	}

	TAsyncOp<Result> loadOperation;

	const bool streamIn = flags.IsSet(StreamingDataLoadFlag::StreamIn);
	if(streamIn && validSources.empty())
	{
		loadOperation.CompleteOperation(Result::Fail("Texture has no valid mip levels to stream in."));
		return loadOperation;
	}

	// Only loaders of the async uploader can read other formats, so they are used even if async uploads are turned off
	const bool useAsyncUploader = streamIn && (gGpuAsyncUploads || !areAllSourcesGeneric) && GetApplication().GetPrimaryGpuDevice() != nullptr &&
		mProperties.SampleCount <= 1 && GpuBackendUtility::IsSampleableOnly(mProperties.Usage);
	const bool uploadFromFile = useAsyncUploader && !mProperties.Usage.IsSet(TextureUsageFlag::CPUCached);
	if(!areAllSourcesGeneric && !uploadFromFile)
	{
		loadOperation.CompleteOperation(Result::Fail("Only textures that are streamed in, used only for sampling and not cached on the CPU can load data that isn't in the generic format."));
		return loadOperation;
	}

	const u32 uploadMipLevelCount = validSources.empty() ? 0 : endMipLevel - firstMipLevel;
	TShared<render::Texture> virtualTexture;
	if(streamIn && mProperties.Usage.IsSet(TextureUsageFlag::Virtual))
	{
		virtualTexture = B3DGetRenderProxy(this);
		if(!virtualTexture)
		{
			loadOperation.CompleteOperation(Result::Fail("Cannot stream into a virtual texture without a GPU texture."));
			return loadOperation;
		}

		// The sampling limit applies to every face. Advancing it must not expose any unwritten levels.
		TInlineArray<bool, 16> supplied(mProperties.GetFaceCount() * uploadMipLevelCount, false);
		for(const StreamingDataSource& source : validSources)
		{
			const TextureStreamingMetaData& description = *source.PackageEntry.MetaData->As<TextureStreamingMetaData>();
			const u32 start = description.Face * uploadMipLevelCount + (description.FirstMipLevel - firstMipLevel);
			std::fill_n(supplied.Begin() + start, description.MipLevelCount, true);
		}

		if(std::find(supplied.Begin(), supplied.End(), false) != supplied.End())
		{
			loadOperation.CompleteOperation(Result::Fail("A virtual texture needs consecutive mip levels on every face."));
			return loadOperation;
		}
	}

	GpuAsyncUploadBatch batch;

	if(uploadFromFile)
	{
		for(const StreamingDataSource& source : validSources)
		{
			const TextureStreamingMetaData& description = *source.PackageEntry.MetaData->As<TextureStreamingMetaData>();
			const StreamingDataLocation& location = source.Location;

			batch.AddTextureUpload(B3DGetRenderProxy(this), description.Face, description.FirstMipLevel, description.MipLevelCount, description.PixelFormat, GpuUploadSource(location.FilePath, location.Offset, location.ByteCount, description.Format));
		}
	}
	else
	{
		if(virtualTexture && !useAsyncUploader)
		{
			bool committed = false;
			GetRenderThread().PostCommand([&committed, virtualTexture, firstMipLevel, uploadMipLevelCount]
			{
				committed = render::TextureUtility::TryCommitMipLevels(*virtualTexture, firstMipLevel, uploadMipLevelCount);
			}, "Commit texture pages", true, GetName());

			if(!committed)
			{
				loadOperation.CompleteOperation(Result::Fail("Could not extend the texture's resident mip chain."));
				return loadOperation;
			}
		}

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

			const TextureStreamingMetaData& textureMetaData = *validSources[sourceIndex].PackageEntry.MetaData->As<TextureStreamingMetaData>();

			u32 levelOffset = 0;
			for(u32 mipLevel = textureMetaData.FirstMipLevel; mipLevel < textureMetaData.FirstMipLevel + textureMetaData.MipLevelCount; mipLevel++)
			{
				u32 mipWidth, mipHeight, mipDepth;
				PixelUtility::GetSizeForMipLevel(mProperties.Width, mProperties.Height, mProperties.Depth, mipLevel, mipWidth, mipHeight, mipDepth);

				// Points into the bytes that were read. Its deleter keeps them alive until the render thread has written the level.
				TShared<PixelData> levelPixels = B3DMakeSharedFromExisting(B3DNew<PixelData>(mipWidth, mipHeight, mipDepth, textureMetaData.PixelFormat),
					[bytes](PixelData* pixels) { B3DDelete(pixels); });
				levelPixels->SetExternalBuffer(bytes->Data() + levelOffset);
				levelOffset += levelPixels->GetSize();

				if(textureMetaData.PixelFormat != mProperties.Format)
				{
					const TShared<PixelData> convertedPixels = PixelData::Create(mipWidth, mipHeight, mipDepth, mProperties.Format);
					PixelUtility::BulkPixelConversion(*levelPixels, *convertedPixels);
					levelPixels = convertedPixels;
				}

				if(useAsyncUploader)
				{
					CacheCPUPixelData(levelPixels, textureMetaData.Face, mipLevel);
					batch.AddTextureUpload(B3DGetRenderProxy(this), textureMetaData.Face, mipLevel, 1, mProperties.Format, GpuUploadSource(TShared<const void>(levelPixels, levelPixels->GetData()), levelPixels->GetSize()));
				}
				else
					WriteData(levelPixels, textureMetaData.Face, mipLevel);
			}
		}

		if(!areAllSourcesRead)
		{
			loadOperation.CompleteOperation(Result::Fail("Not all of its pixels could be read."));
			return loadOperation;
		}

		if(!useAsyncUploader)
		{
			if(virtualTexture)
			{
				GetRenderThread().PostCommand([virtualTexture, firstMipLevel, loadOperation]() mutable
				{
					virtualTexture->SetResidentMipLevel(firstMipLevel);
					loadOperation.CompleteOperation(Result::Success());
				}, "Make uploaded mip levels resident", false, GetName());
			}
			else
				loadOperation.CompleteOperation(Result::Success());

			return loadOperation;
		}
	}

	const GpuUploadPriority priority = flags.IsSet(StreamingDataLoadFlag::Blocking) ? GpuUploadPriority::High : GpuUploadPriority::Normal;
	const TShared<GpuAsyncUploadBatch> pending = B3DMakeShared<GpuAsyncUploadBatch>(std::move(batch));

	GetRenderThread().PostCommand([pending, priority, loadOperation, virtualTexture, firstMipLevel, uploadMipLevelCount]() mutable
	{
		if(virtualTexture && !render::TextureUtility::TryCommitMipLevels(*virtualTexture, firstMipLevel, uploadMipLevelCount))
		{
			loadOperation.CompleteOperation(Result::Fail("Could not extend the texture's resident mip chain."));
			return;
		}

		GpuAsyncUploader& uploader = GetApplication().GetPrimaryGpuDevice()->GetAsyncUploader();
		uploader.QueueBatch(std::move(*pending), priority, [loadOperation, virtualTexture, firstMipLevel](Result result) mutable
		{
			if(virtualTexture && result.IsSuccessful())
				virtualTexture->SetResidentMipLevel(firstMipLevel);

			loadOperation.CompleteOperation(std::move(result));
		});
	}, "Upload texture", false, GetName());

	return loadOperation;
}

/************************************************************************/
/* 								SERIALIZATION                      		*/
/************************************************************************/

RTTIType* Texture::GetRttiStatic()
{
	return TextureRTTI::Instance();
}

RTTIType* Texture::GetRtti() const
{
	return Texture::GetRttiStatic();
}

RTTIType* TextureStreamingData::GetRttiStatic()
{
	return TextureStreamingDataRTTI::Instance();
}

RTTIType* TextureStreamingData::GetRtti() const
{
	return TextureStreamingData::GetRttiStatic();
}

RTTIType* TextureStreamingMetaData::GetRttiStatic()
{
	return TextureStreamingMetaDataRTTI::Instance();
}

RTTIType* TextureStreamingMetaData::GetRtti() const
{
	return TextureStreamingMetaData::GetRttiStatic();
}

/************************************************************************/
/* 								STATICS	                      			*/
/************************************************************************/
HTexture Texture::Create(const TextureCreateInformation& createInformation, const TShared<const PixelData>& initialData)
{
	TShared<Texture> texture = CreateShared(createInformation, initialData);

	return B3DStaticResourceCast<Texture>(GetResources().CreateResourceHandle(texture));
}

HTexture Texture::Create(const TShared<const PixelData>& initialData)
{
	return Create(TextureCreateInformation::CreateFromPixelData(*initialData), initialData);
}

TShared<Texture> Texture::CreateShared(const TextureCreateInformation& createInformation, const TShared<const PixelData>& initialData)
{
	if(!B3D_ENSURE_LOG(!initialData || !createInformation.Usage.IsSet(TextureUsageFlag::Virtual), "Virtual textures must have memory committed before writing data."))
		return nullptr;

	Texture* const texture = new(B3DAllocate<Texture>()) Texture(createInformation);
	TShared<Texture> shared = B3DMakeSharedFromExisting<Texture>(texture);

	shared->SetShared(shared);
	shared->Initialize();

	if(initialData)
		shared->WriteData(initialData);

	return shared;
}

TShared<Texture> Texture::CreateShared(const TShared<const PixelData>& initialData)
{
	return CreateShared(TextureCreateInformation::CreateFromPixelData(*initialData), initialData);
}

TShared<Texture> Texture::CreateEmpty()
{
	Texture* const texture = new(B3DAllocate<Texture>()) Texture();
	TShared<Texture> shared = B3DMakeSharedFromExisting<Texture>(texture);

	shared->SetShared(shared);
	return shared;
}

TextureStreamingMetaData::TextureStreamingMetaData(u32 face, u32 firstMipLevel, u32 mipLevelCount, b3d::PixelFormat pixelFormat)
	: Face(face), FirstMipLevel(firstMipLevel), MipLevelCount(mipLevelCount), PixelFormat(pixelFormat)
{ }

TextureStreamingData::TextureStreamingData(TShared<TextureStreamingMetaData> metaData, TShared<MemoryDataStream> data)
	: StreamingData(std::move(metaData), std::move(data))
{ }

TShared<TextureStreamingData> TextureStreamingData::CreateShared(TShared<TextureStreamingMetaData> metaData, TShared<MemoryDataStream> data)
{
	TShared<TextureStreamingData> streamingData = B3DMakeSharedFromExisting<TextureStreamingData>(new(B3DAllocate<TextureStreamingData>())
		TextureStreamingData(std::move(metaData), std::move(data)));
	streamingData->SetShared(streamingData);
	streamingData->Initialize();

	return streamingData;
}

namespace b3d { namespace render
{
namespace
{
	/** Visits each page range needed to make @p mipLevel resident. Stops and returns false if @p fnVisit returns false. */
	template<class F>
	bool ForEachResidentPageRange(const GpuVirtualTextureLayout& layout, u32 mipLevel, F&& fnVisit)
	{
		if(mipLevel == 0)
			return fnVisit(GpuPageRange(0, layout.GetPageCount()));

		// A shared tail occupies one range outside the individual array layers.
		if(layout.HasSharedTail())
		{
			if(!fnVisit(layout.GetTailPages()))
				return false;

			if(mipLevel >= layout.GetFirstTailMipLevel())
				return true;
		}

		for(u32 layer = 0; layer < layout.GetArrayLayerCount(); ++layer)
		{
			if(!fnVisit(layout.GetMipChainPages(layer, mipLevel)))
				return false;
		}

		return true;
	}

	bool AreMipLevelsCommitted(const GpuVirtualTextureLayout& layout, const GpuPageTable& pageTable, u32 mipLevel)
	{
		return ForEachResidentPageRange(layout, mipLevel, [&pageTable](const GpuPageRange& pages) { return pageTable.IsCommitted(pages); });
	}
}

TShared<Texture> Texture::kWhite;
TShared<Texture> Texture::kBlack;
TShared<Texture> Texture::kPink;
TShared<Texture> Texture::kNormal;

Texture::Texture(const TextureCreateInformation& createInformation, const GpuAllocation& allocation, GpuObjectCreateFlags flags)
	: mName(createInformation.Name), mProperties(createInformation), mRequestedAllocation(allocation), mIsAliased(flags.IsSet(GpuObjectCreateFlag::Aliased))
{}

void Texture::SetAllocation(const GpuAllocation& allocation, GpuObjectCreateFlags flags)
{
	if(!B3D_ENSURE_LOG(!IsRelocationLocked(), "Cannot move texture '{0}' while a relocation lock is held.", mName))
		return;

	if(!B3D_ENSURE_LOG(!mProperties.Usage.IsSet(TextureUsageFlag::Bindless), "Cannot move bindless texture '{0}' to an allocation. Bindless textures keep their contents when they move.", mName))
		return;

	if(!B3D_ENSURE_LOG(!mProperties.Usage.IsSet(TextureUsageFlag::Virtual), "Cannot move virtual texture '{0}' to an allocation. Its memory is mapped by page.", mName))
		return;

	if(!B3D_ENSURE_LOG(allocation.HasMemory() || allocation.IsPending(), "Cannot move texture '{0}' to an empty allocation.", mName))
		return;

	if(!B3D_ENSURE_LOG(!flags.IsSet(GpuObjectCreateFlag::Aliased) || allocation.HasMemory(), "Only a texture moved to a fixed memory location can be aliased. Texture: '{0}'.", mName))
		return;

	// Transient textures, the only ones placed this way while initialized, are written through command buffers
	B3D_ASSERT((GetGpuResource() == nullptr || !GetGpuResource()->HasQueuedTransfers()) && "Cannot move a texture with transfers queued on GpuTransferQueue.");

	mRequestedAllocation = allocation;
	mIsAliased = flags.IsSet(GpuObjectCreateFlag::Aliased);

	if(IsInitialized())
	{
		RecreateInternalTexture();
		NotifyDescriptorsChanged(GpuDescriptorChangeFlag::NativeResource);
	}
}

void Texture::Relocate(Texture& target)
{
	B3D_ASSERT(!HasFixedLocation() && target.HasFixedLocation());

	IGpuResource* const previousNativeResource = GetGpuResource();
	const GpuAllocation allocation = target.mCurrentAllocation;
	const GpuAllocation targetAllocation = mCurrentAllocation;

	// The registration of the old allocation goes before the target can free it
	SetCurrentAllocation(GpuAllocation());
	SwapInternalTexture(target);
	SetCurrentAllocation(allocation);
	target.SetCurrentAllocation(targetAllocation);

	NotifyDescriptorsChanged(GpuDescriptorChangeFlag::NativeResource, previousNativeResource);
	target.NotifyDescriptorsChanged(GpuDescriptorChangeFlag::NativeResource);
}

void Texture::NotifyDescriptorsChanged(GpuDescriptorChangeFlags flags, IGpuResource* previousNativeResource)
{
	mChangeStamp++;

	if(flags.IsSet(GpuDescriptorChangeFlag::ViewProperties))
		mBindlessSlots.Refresh();

	IGpuResource* const nativeResource = GetGpuResource();
	if(flags.IsSet(GpuDescriptorChangeFlag::NativeResource) && previousNativeResource != nullptr && nativeResource != nullptr)
		mBindlessSlots.Retarget(*previousNativeResource, *nativeResource);
}

const GpuVirtualTextureLayout* Texture::GetVirtualLayout() const
{
	IGpuResource* const resource = GetGpuResource();
	return resource != nullptr && resource->AsImage() != nullptr ? resource->AsImage()->GetVirtualLayout() : nullptr;
}

void Texture::SetResidentMipLevel(u32 mipLevel)
{
	ASSERT_IF_NOT_RENDER_THREAD;

	if(!B3D_ENSURE_LOG(mPageTable != nullptr || mipLevel == 0, "Cannot set resident mip level {0} of texture '{1}', which isn't virtual.", mipLevel, mName))
		return;

	if(!B3D_ENSURE_LOG(mipLevel <= mProperties.MipMapCount, "Resident mip level {0} of texture '{1}' is out of range. Valid range is [0, {2}].", mipLevel, mName, mProperties.MipMapCount))
		return;

#if B3D_BUILD_TYPE_DEVELOPMENT
	if(mPageTable != nullptr)
	{
		if(!B3D_ENSURE_LOG(AreMipLevelsCommitted(*GetVirtualLayout(), *mPageTable, mipLevel),
			"Cannot make mip level {0} of the virtual texture '{1}' resident, since some pages of it or of coarser mip levels have no memory. Commit them first.", mipLevel, mName))
			return;
	}
#endif

	if(mipLevel == mResidentMipLevel)
		return;

	mFinestSampledMipLevel = std::min(GetFinestSampledMipLevel(), mipLevel);
	mFinestSampledMipLevelFrameIndex = GetDevice().GetFrameIndex();
	mResidentMipLevel = mipLevel;
	NotifyDescriptorsChanged(GpuDescriptorChangeFlag::ViewProperties);
}

u32 Texture::GetFinestSampledMipLevel() const
{
	return mFinestSampledMipLevelFrameIndex == GetDevice().GetFrameIndex() ? mFinestSampledMipLevel : mResidentMipLevel;
}

#if B3D_BUILD_TYPE_DEVELOPMENT
void Texture::ValidateResidentMipLevel(const TextureSurface& surface) const
{
	const u32 lastMipLevel = surface.MipLevel + surface.MipLevelCount - 1;
	if(mResidentMipLevel > lastMipLevel)
		B3D_LOG(Error, LogTexture, "A view of mip levels [{0}, {1}] of the virtual texture '{2}' samples mip levels without memory, since its resident mip level is {3}.", surface.MipLevel, lastMipLevel, mName, mResidentMipLevel);
}

bool Texture::ValidateCommitted(u32 mipLevel, u32 firstArrayLayer, u32 arrayLayerCount, const PixelVolume& volume) const
{
	if(mPageTable == nullptr)
		return true;

	const GpuVirtualTextureLayout& layout = *GetVirtualLayout();
	bool isCommitted = true;
	for(u32 arrayLayer = firstArrayLayer; arrayLayer < firstArrayLayer + arrayLayerCount && isCommitted; arrayLayer++)
	{
		if(mipLevel >= layout.GetFirstTailMipLevel())
		{
			isCommitted = mPageTable->IsCommitted(layout.GetMipLevelPages(arrayLayer, mipLevel));
			continue;
		}

		// The tiles the volume touches. Within a row of tiles, pages are consecutive.
		const Vector3I& tileSize = layout.GetTileSize();
		const Vector3I firstTile((i32)volume.Left / tileSize.X, (i32)volume.Top / tileSize.Y, (i32)volume.Front / tileSize.Z);
		const Vector3I endTile(((i32)volume.Right + tileSize.X - 1) / tileSize.X, ((i32)volume.Bottom + tileSize.Y - 1) / tileSize.Y, ((i32)volume.Back + tileSize.Z - 1) / tileSize.Z);
		for(i32 tileZ = firstTile.Z; tileZ < endTile.Z && isCommitted; tileZ++)
		{
			for(i32 tileY = firstTile.Y; tileY < endTile.Y && isCommitted; tileY++)
			{
				const u32 firstPageIndex = layout.GetPageIndex(arrayLayer, mipLevel, Vector3I(firstTile.X, tileY, tileZ));
				isCommitted = mPageTable->IsCommitted(GpuPageRange(firstPageIndex, (u32)(endTile.X - firstTile.X)));
			}
		}
	}

	return B3D_ENSURE_LOG(isCommitted, "Cannot access mip level {0} of array layers [{1}, {2}] of the virtual texture '{3}', since some of its pages have no memory. Commit them first.", mipLevel,
		firstArrayLayer, firstArrayLayer + arrayLayerCount - 1, mName);
}

bool Texture::ValidateCommitted(u32 mipLevel, u32 arrayLayer) const
{
	u32 width, height, depth;
	PixelUtility::GetSizeForMipLevel(mProperties.Width, mProperties.Height, mProperties.Depth, mipLevel, width, height, depth);
	return ValidateCommitted(mipLevel, arrayLayer, 1, PixelVolume(0, 0, 0, width, height, depth));
}
#endif

void Texture::SetCurrentAllocation(const GpuAllocation& allocation)
{
	if(mIsAllocationOwner)
		mCurrentAllocation.Allocator->SetAllocationOwner(mCurrentAllocation, GpuAllocationOwner());

	mCurrentAllocation = allocation;
	mIsAllocationOwner = !HasFixedLocation() && allocation.IsOwned() && allocation.Allocator->SupportsDefragmentation();

	if(mIsAllocationOwner)
		allocation.Allocator->SetAllocationOwner(allocation, GpuAllocationOwner(*this));
}

bool Texture::StartsAtRest() const
{
	return !mIsAliased && mFrameGraphResourceIndex == ~0u;
}

void Texture::Initialize()
{
	// Before the bindless slots, since shaders may read the texture through them as soon as they exist
	if(mProperties.Usage.IsSet(TextureUsageFlag::Virtual) && GetGpuResource() != nullptr)
	{
		const GpuVirtualTextureLayout* layout = GetVirtualLayout();
		if(B3D_ENSURE(layout != nullptr))
		{
			GpuDevice& device = GetDevice();
			GpuMemoryManager& memoryManager = device.GetMemoryManager();
			IGpuPagePool* pagePool = memoryManager.GetPagePool(memoryManager.GetMemoryRequirements(TextureCreateInformation(mProperties)).MemoryType);
			if(B3D_ENSURE_LOG(pagePool != nullptr, "The GPU device has no page pool for virtual texture '{0}'.", mName))
			{
				const GpuPageTableFlags pageTableFlags = mProperties.Usage.IsSet(TextureUsageFlag::Bindless) ? GpuPageTableFlag::Bindless : GpuPageTableFlag::None;
				mPageTable = B3DMakeUnique<GpuPageTable>(device.GetPageMappingQueue(), *GetGpuResource(), layout->GetPageCount(), *pagePool, pageTableFlags);
				mResidentMipLevel = mProperties.MipMapCount;
				mFinestSampledMipLevel = mResidentMipLevel;
			}
		}
	}

	NotifyDescriptorsChanged(GpuDescriptorChangeFlag::NativeResource);

	if(mProperties.Usage.IsSet(TextureUsageFlag::Bindless) && B3D_ENSURE(GetGpuResource() != nullptr))
		mBindlessSlots.Register(GetDevice(), *GetGpuResource(), GpuBindlessResourceView(*this, TextureSurface::kComplete));

	RenderProxy::Initialize();
}

void Texture::Destroy()
{
	// The pin moves with the native resource when the texture is relocated, so the current one is pinned
	if(IGpuResource* nativeResource = GetGpuResource())
		mBindlessSlots.Unregister(*nativeResource);

	// Before the native resource is destroyed, which may free its allocation
	SetCurrentAllocation(GpuAllocation());
	mPageTable = nullptr;

	RenderProxy::Destroy();
}

/************************************************************************/
/* 								TEXTURE VIEW                      		*/
/************************************************************************/

TShared<TextureView> Texture::CreateView(const TextureViewInformation& desc)
{
	return B3DMakeSharedFromExisting<TextureView>(new(B3DAllocate<TextureView>()) TextureView(desc));
}

void Texture::ClearBufferViews()
{
	mTextureViews.clear();
}

TShared<TextureView> Texture::RequestView(const TextureSurface& surface, GpuViewUsage usage)
{
	ASSERT_IF_NOT_RENDER_THREAD;

	TextureViewInformation key;
	key.Surface = surface;
	key.Usage = usage;

	auto found = mTextureViews.find(key);
	if(found == mTextureViews.end())
	{
		mTextureViews[key] = CreateView(key);

		found = mTextureViews.find(key);
	}

	return found->second;
}

TShared<Texture> Texture::Create(const PixelData& initialData)
{
	ASSERT_IF_NOT_RENDER_THREAD;

	const TShared<GpuDevice>& gpuDevice = GetApplication().GetPrimaryGpuDevice();
	if(!gpuDevice)
		return nullptr;

	const TShared<Texture> texture = gpuDevice->CreateTexture(TextureCreateInformation::CreateFromPixelData(initialData));
	if(texture)
		TextureUtility::Write(texture, initialData, 0, 0, TextureWriteFlag::Discard);

	return texture;
}

ImageSubresourcePitch Texture::GetStagingBufferPitchForSubresource(u32 face, u32 mipLevel) const
{
	u32 mipWidth, mipHeight, mipDepth;
	PixelUtility::GetSizeForMipLevel(mProperties.Width, mProperties.Height, mProperties.Depth, mipLevel, mipWidth, mipHeight, mipDepth);

	u32 rowPitch, depthPitch;
	PixelUtility::GetPitch(mipWidth, mipHeight, mipDepth, mProperties.Format, rowPitch, depthPitch);

	const u32 blockSize = PixelUtility::GetBlockSize(mProperties.Format);

	B3D_ASSERT(rowPitch % blockSize == 0);
	B3D_ASSERT(depthPitch % blockSize == 0);

	u32 rowPitchInPixels = rowPitch / blockSize;
	u32 depthPitchInPixels = depthPitch / blockSize;

	if(PixelUtility::IsCompressed(mProperties.Format))
	{
		// For compressed formats the pitch is expressed in blocks and we need to convert it to pixels
		const Vector2I blockDimension = PixelUtility::GetBlockDimensions(mProperties.Format);
		rowPitchInPixels *= blockDimension.X;
		depthPitchInPixels *= blockDimension.X * blockDimension.Y;
	}

	return ImageSubresourcePitch(rowPitchInPixels, rowPitchInPixels != 0 ? depthPitchInPixels / rowPitchInPixels : 0);
}

namespace
{
	/**
	 * Applies a subresource staging pitch (in blocks) to a PixelData object as byte pitches. Must be called before
	 * the pixel data buffer is allocated or assigned.
	 */
	void ApplyRowAndSlicePitch(const ImageSubresourcePitch& pitch, PixelData& inOutPixelData)
	{
		u32 rowPitchBytes;
		u32 slicePitchBytes;
		TextureUtility::GetPitchInBytes(pitch, inOutPixelData.GetFormat(), rowPitchBytes, slicePitchBytes);

		inOutPixelData.SetRowPitch(rowPitchBytes);
		inOutPixelData.SetSlicePitch(slicePitchBytes);
	}

	/**
	 * Completes @p operation with a copy of @p stagingBuffer's contents once @p commandBuffer completes, or with null if the command buffer
	 * is destroyed without being submitted. Releases the staging buffer after either.
	 */
	void CompleteReadOnCompletion(GpuCommandBuffer& commandBuffer, const TShared<GpuStagingBuffer>& stagingBuffer, const TShared<PixelData>& pixelData, TAsyncOp<TShared<PixelData>> operation)
	{
		auto fnOnCommandBufferCompleted = [stagingBuffer, operation, pixelData]() mutable
		{
			{
				GpuBufferMappedScope mapping = stagingBuffer->GetBuffer()->Map(GpuMapOption::Read);

				pixelData->AllocateInternalBuffer();
				memcpy(pixelData->GetData(), mapping.GetMappedMemory(), pixelData->GetSize());

				operation.CompleteOperation(pixelData);
			}

			*stagingBuffer = GpuStagingBuffer();
		};

		auto fnOnCommandBufferDestroyed = [stagingBuffer, operation](bool isSubmitted) mutable
		{
			// In this case the completion callback will trigger.
			if(isSubmitted)
				return;

			operation.CompleteOperation(nullptr);
			*stagingBuffer = GpuStagingBuffer();
		};

		commandBuffer.OnDidComplete.Connect(fnOnCommandBufferCompleted);
		commandBuffer.OnDestroyed.Connect(fnOnCommandBufferDestroyed);
	}
}

TShared<PixelData> TextureUtility::CreateStagingPixelData(const TShared<Texture>& texture, u32 mipLevel, u32 arrayLayer)
{
	const TextureProperties& textureProperties = texture->GetProperties();
	const u32 mipWidth = Math::Max(1u, textureProperties.Width >> mipLevel);
	const u32 mipHeight = Math::Max(1u, textureProperties.Height >> mipLevel);
	const u32 mipDepth = Math::Max(1u, textureProperties.Depth >> mipLevel);

	const TShared<PixelData> pixelData = B3DMakeShared<PixelData>(mipWidth, mipHeight, mipDepth, texture->GetSupportedFormat());
	ApplyRowAndSlicePitch(texture->GetStagingBufferPitchForSubresource(arrayLayer, mipLevel), *pixelData);
	return pixelData;
}

GpuImageCopyInformation TextureUtility::GetImageCopyInformation(const Texture& texture, u32 mipLevel, u32 arrayLayer)
{
	const TextureProperties& textureProperties = texture.GetProperties();

	GpuImageCopyInformation information;
	information.MipLevel = mipLevel;
	information.ArrayLayer = arrayLayer;
	PixelUtility::GetSizeForMipLevel(textureProperties.Width, textureProperties.Height, textureProperties.Depth, mipLevel, information.Width, information.Height, information.Depth);
	information.Format = texture.GetSupportedFormat();
	information.Type = textureProperties.Type;
	information.SampleCount = textureProperties.SampleCount;
	information.BufferPitch = texture.GetStagingBufferPitchForSubresource(arrayLayer, mipLevel);

	return information;
}

void TextureUtility::GetPitchInBytes(const ImageSubresourcePitch& pitch, PixelFormat format, u32& outRowPitch, u32& outSlicePitch)
{
	const u32 blockSize = PixelUtility::GetBlockSize(format);
	if(PixelUtility::IsCompressed(format))
	{
		const Vector2I blockDimension = PixelUtility::GetBlockDimensions(format);
		outRowPitch = pitch.RowPitch / blockDimension.X * blockSize;
		outSlicePitch = outRowPitch * (pitch.SliceHeight / blockDimension.Y);
	}
	else
	{
		outRowPitch = pitch.RowPitch * blockSize;
		outSlicePitch = outRowPitch * pitch.SliceHeight;
	}
}

void TextureUtility::GetBufferCopyPitchInBytes(const ImageSubresourcePitch& pitch, PixelFormat format, u32& outRowPitch, u32& outSlicePitch)
{
	// The depth of PF_D24S8 shares its pixel with stencil, so only PF_D32_S8X24 transfers less than a full pixel
	GetPitchInBytes(pitch, format == PF_D32_S8X24 ? PF_D32 : format, outRowPitch, outSlicePitch);
}

bool TextureUtility::TryCommitMipLevels(Texture& texture, u32 firstMipLevel, u32 mipLevelCount)
{
	ASSERT_IF_NOT_RENDER_THREAD;

	GpuPageTable* pageTable = texture.GetPageTable();
	const u32 residentMipLevel = texture.GetResidentMipLevel();
	if(!pageTable || firstMipLevel > residentMipLevel || mipLevelCount == 0)
		return false;

	const GpuVirtualTextureLayout& layout = *texture.GetVirtualLayout();
	const u64 endMipLevel = (u64)firstMipLevel + mipLevelCount;
	if(endMipLevel != layout.GetMipLevelCount())
	{
		// A new texture starts clamped to its coarsest level even before that level has memory.
		if(endMipLevel != residentMipLevel || !AreMipLevelsCommitted(layout, *pageTable, residentMipLevel))
			return false;
	}

	GpuPageMappingQueue& mappings = texture.GetDevice().GetPageMappingQueue();
	return ForEachResidentPageRange(layout, firstMipLevel, [pageTable, &mappings](const GpuPageRange& pages)
	{
		return mappings.TryCommit(*pageTable, pages);
	});
}

void TextureUtility::Write(const TShared<Texture>& texture, const PixelData& source, u32 mipLevel, u32 arrayLayer, TextureWriteFlags flags, const TShared<GpuCommandBuffer>& commandBuffer)
{
	ASSERT_IF_NOT_RENDER_THREAD
	B3D_ASSERT(texture != nullptr);

	if(source.GetSize() == 0)
		return;

	const TextureProperties& textureProperties = texture->GetProperties();
	if(textureProperties.SampleCount > 1)
	{
		B3D_LOG(Error, LogRenderBackend, "Multisampled textures cannot be written to from the CPU.");
		return;
	}

	mipLevel = Math::Clamp(mipLevel, 0u, textureProperties.MipMapCount);
	arrayLayer = Math::Clamp(arrayLayer, 0u, textureProperties.GetFaceCount() - 1);

	if(arrayLayer > 0 && textureProperties.Type == TEX_TYPE_3D)
	{
		B3D_LOG(Error, LogRenderBackend, "3D texture arrays are not supported.");
		return;
	}

	const bool canDiscardContents = flags.IsSet(TextureWriteFlag::Discard) && !texture->HasFixedLocation() && !textureProperties.Usage.IsSet(TextureUsageFlag::Bindless);
	const bool noOverwrite = flags.IsSet(TextureWriteFlag::NoOverwrite);
	const bool supportsGPUWrites = textureProperties.Usage.IsSetAny(TextureUsageFlag::AllowUnorderedAccessOnTheGPU);

	GpuMapOptions mapOptions = GpuMapOption::Write;
	if(noOverwrite)
		mapOptions |= GpuMapOption::NoOverwrite;

	GpuTransferQueue& transferQueue = texture->GetDevice().GetTransferQueue();

	// Uploads queued earlier would overwrite a direct write once they run. Read before the counts, see GpuBufferUtility::Write().
	IGpuResource* const gpuResource = texture->GetGpuResource();
	const bool hasQueuedTransfers = gpuResource != nullptr && gpuResource->HasQueuedTransfers();

	// Pages committed since mappings of a virtual texture were queued may have no memory yet
	const bool hasQueuedPageMappingAdds = gpuResource != nullptr && gpuResource->HasQueuedPageMappingAdds();

	// Check is the GPU currently reading or writing from the image
	const u32 subresourceIndex = textureProperties.MapToSubresourceIndex(arrayLayer, mipLevel);
	const u32 subresourceUseCount = texture->GetUseCount(subresourceIndex);
	const u32 subresourceBoundCount = texture->GetBoundCount(subresourceIndex);

	// We don't track bindless heap reads, so we must assume if the resource was written at least once, it is being used by the GPU.
	// This is a conservative assumption, but it is safe. Most bindless resources are expected to be written just once.
	const bool mayHaveUntrackedReads = textureProperties.Usage.IsSet(TextureUsageFlag::Bindless) && gpuResource != nullptr && gpuResource->AsImage()->HasSubresourceBeenWritten(arrayLayer, mipLevel);

	// Try direct mapping if texture supports it
	if(texture->IsMappable() && !hasQueuedTransfers && !hasQueuedPageMappingAdds)
	{
		const bool isBound = subresourceBoundCount > 0;

		// Recreate the internal image if it is bound to a command buffer, to avoid overwriting the old data. But only if the user
		// allows discard via a flag. In case the user provided an explicit command buffer, perfer a staging buffer over discard
		// (it still costs us creation of a new buffer, and the original buffer bindings remain valid). Finally, if no-overwrite is
		// specified, we never recreate the buffer as the user guarantees he won't touch the previously bound region.
		const bool recreateImage = isBound && commandBuffer == nullptr && canDiscardContents && !noOverwrite;

		// Even if the texture is directly mappable we might wish to avoid mapping it directly in these situations:
		const bool shouldMapDirectly =
			recreateImage // A freshly recreated backing resource is unreferenced by the GPU, so mapping it is always safe
			|| (!isBound && !supportsGPUWrites && !mayHaveUntrackedReads) // Image isn't bound, has no pending GPU writes, and no reads through the bindless heap to wait for
			|| noOverwrite; // If no-overwrite flag is set, user guarantees he won't touch the memory the GPU is using

		if(shouldMapDirectly && (!recreateImage || transferQueue.TryRecreateNativeResource(*texture)))
		{
			GpuTextureMappedScope scope = texture->Map(mipLevel, arrayLayer, mapOptions);
			PixelUtility::BulkPixelConversion(source, scope.GetPixelData());

			return;
		}
	}

	// Fall back to staging buffer approach

	// A command buffer recorded but not submitted yet that uses the image pulls in the queued upload when it is submitted, so it would see
	// this write instead of the contents it was recorded after. Recreating the internal image leaves the old one to that command buffer.
	// With uploads already queued that command buffer also expects those, so the image isn't recreated. QueueUpload() warns about writes
	// that the command buffer would see. With an explicit command buffer, the caller orders the copy.
	const bool isBoundWithoutUse = subresourceBoundCount > subresourceUseCount;
	if(isBoundWithoutUse && commandBuffer == nullptr && !hasQueuedTransfers && canDiscardContents)
		transferQueue.TryRecreateNativeResource(*texture);

	// Create staging buffer
	const TShared<PixelData> stagingPixelData = CreateStagingPixelData(texture, mipLevel, arrayLayer);
	GpuStagingBuffer stagingBuffer = transferQueue.CreateStagingWriteBuffer(stagingPixelData->GetSize());
	if(!B3D_ENSURE(stagingBuffer.GetBuffer() != nullptr))
		return;

	// Copy data to staging buffer
	{
		GpuBufferMappedScope bufferScope = stagingBuffer.GetBuffer()->Map(GpuMapOption::Write);
		stagingPixelData->SetExternalBuffer(static_cast<u8*>(bufferScope.GetMappedMemory()));
		PixelUtility::BulkPixelConversion(source, *stagingPixelData);
	}

	// The submission of the copy waits for the earlier uses of the subresource on other queues, as it tracks the subresource as written
	if(commandBuffer == nullptr)
	{
		// No work samples mip levels that aren't resident, so overwriting one doesn't need to wait
		if(mipLevel < texture->GetFinestSampledMipLevel())
			flags |= TextureWriteFlag::NoOverwrite;

		transferQueue.QueueUpload(std::move(stagingBuffer), texture, mipLevel, arrayLayer, flags);
		return;
	}

	transferQueue.RecordUpload(std::move(stagingBuffer), texture, mipLevel, arrayLayer, *commandBuffer);
}

void TextureUtility::Read(const TShared<Texture>& texture, PixelData& destination, u32 mipLevel, u32 arrayLayer)
{
	B3D_ASSERT(texture != nullptr);

	const TextureProperties& textureProperties = texture->GetProperties();

	u32 mipWidth, mipHeight, mipDepth;
	PixelUtility::GetSizeForMipLevel(textureProperties.Width, textureProperties.Height, textureProperties.Depth, mipLevel, mipWidth, mipHeight, mipDepth);

	if(destination.GetWidth() != mipWidth || destination.GetHeight() != mipHeight ||
	   destination.GetDepth() != mipDepth || destination.GetFormat() != textureProperties.Format)
	{
		B3D_LOG(Error, LogTexture, "Provided buffer is not of valid dimensions or format in order to read from this texture.");
		return;
	}

	if(textureProperties.SampleCount > 1)
	{
		B3D_LOG(Error, LogRenderBackend, "Multisampled textures cannot be accessed from the CPU directly.");
		return;
	}

	const bool supportsGPUWrites = textureProperties.Usage.IsSetAny(TextureUsageFlag::AllowUnorderedAccessOnTheGPU);

	GpuTransferQueue& transferQueue = texture->GetDevice().GetTransferQueue();

	// The transfer queue runs the uploads queued to the texture before the read
	const IGpuResource* const gpuResource = texture->GetGpuResource();
	const bool hasQueuedTransfers = gpuResource != nullptr && gpuResource->HasQueuedTransfers();

	// Pages committed since mappings of a virtual texture were queued may have no memory yet
	const bool hasQueuedPageMappingAdds = gpuResource != nullptr && gpuResource->HasQueuedPageMappingAdds();

	// Check is the GPU currently writing to the texture
	const GpuQueueMask subresourceWriteUseMask = texture->GetUseMask(mipLevel, arrayLayer, GpuAccessFlag::Write);

	// If memory is host visible try mapping it directly
	if(texture->IsMappable() && !hasQueuedPageMappingAdds)
	{
		// Note: Even if GPU isn't currently using the buffer, but the buffer supports GPU writes, we consider it as
		// being used because the write could have completed yet still not visible, so we need to wait for any
		// GPU operations to complete.
		const bool isUsedOnGPU = !subresourceWriteUseMask.IsEmpty() || supportsGPUWrites || hasQueuedTransfers;

		// If used on the GPU, wait until all write operations complete and are visible to the CPU before mapping it
		if(isUsedOnGPU)
			transferQueue.WaitUntilHostReadable(texture, mipLevel, arrayLayer);

		// Skip the usage check, as writes that finished on other queues can still be reported as in use after the wait
		GpuTextureMappedScope mappedScope = texture->Map(mipLevel, arrayLayer, GpuMapOption::Read | GpuMapOption::NoOverwrite);
		PixelUtility::BulkPixelConversion(mappedScope.GetPixelData(), destination);

		return;
	}

	// Can't use direct mapping, so use a staging buffer

	// Allocate a staging buffer
	const TShared<PixelData> pixelData = CreateStagingPixelData(texture, mipLevel, arrayLayer);
	const GpuStagingBuffer stagingBuffer = transferQueue.CreateStagingReadBuffer(pixelData->GetSize());
	if(!B3D_ENSURE(stagingBuffer.GetBuffer() != nullptr))
		return;

	transferQueue.CopyToStagingAndWait(texture, mipLevel, arrayLayer, stagingBuffer);

	GpuBufferMappedScope mapping = stagingBuffer.GetBuffer()->Map(GpuMapOption::Read);
	pixelData->SetExternalBuffer((u8*)mapping.GetMappedMemory());
	PixelUtility::BulkPixelConversion(*pixelData, destination);
}

TAsyncOp<TShared<PixelData>> TextureUtility::ReadAsync(const TShared<Texture>& texture, GpuCommandBuffer& commandBuffer, u32 mipLevel, u32 arrayLayer)
{
	if(texture == nullptr)
		return {};

	TAsyncOp<TShared<PixelData>> op;

	const TShared<PixelData> pixelData = CreateStagingPixelData(texture, mipLevel, arrayLayer);

	// TODO - Staging buffer might not be necessary if he texture is directly mappable
	const TShared<GpuStagingBuffer> stagingBuffer = B3DMakeShared<GpuStagingBuffer>(texture->GetDevice().GetTransferQueue().CreateStagingReadBuffer(pixelData->GetSize()));
	if(!B3D_ENSURE(stagingBuffer->GetBuffer() != nullptr))
	{
		op.CompleteOperation(nullptr);
		return op;
	}

	GpuBackendUtility::CopyToStagingBuffer(commandBuffer, texture, mipLevel, arrayLayer, stagingBuffer->GetBuffer());
	CompleteReadOnCompletion(commandBuffer, stagingBuffer, pixelData, op);

	return op;
}

TAsyncOp<TShared<PixelData>> TextureUtility::ReadAsync(FrameGraph& graph, const TShared<Texture>& texture, u32 mipLevel, u32 arrayLayer)
{
	if(texture == nullptr)
		return {};

	TAsyncOp<TShared<PixelData>> op;

	const TShared<PixelData> pixelData = CreateStagingPixelData(texture, mipLevel, arrayLayer);

	const TShared<GpuStagingBuffer> stagingBuffer = B3DMakeShared<GpuStagingBuffer>(texture->GetDevice().GetTransferQueue().CreateStagingReadBuffer(pixelData->GetSize()));
	if(!B3D_ENSURE(stagingBuffer->GetBuffer() != nullptr))
	{
		op.CompleteOperation(nullptr);
		return op;
	}

	graph.ImportBuffer(stagingBuffer->GetBuffer());

	FrameGraphCopyPass pass;
	pass.AddSource(texture, TextureSurface(mipLevel, 1, arrayLayer, 1));
	pass.AddDestination(stagingBuffer->GetBuffer());

	graph.AddCopyPass("Readback", std::move(pass), [texture, mipLevel, arrayLayer, stagingBuffer, pixelData, op](FrameGraphPassContext& passContext)
	{
		GpuCommandBuffer& commandBuffer = passContext.GetCommandBuffer();
		commandBuffer.CopyTextureToBuffer(texture, stagingBuffer->GetBuffer(), mipLevel, arrayLayer, 0);
		CompleteReadOnCompletion(commandBuffer, stagingBuffer, pixelData, op);
	});

	return op;
}

void TextureUtility::Clear(const TShared<Texture>& texture, const Color& value, u32 mipLevel, u32 arrayLayer, const TShared<GpuCommandBuffer>& commandBuffer)
{
	ASSERT_IF_NOT_RENDER_THREAD

	const TextureProperties& textureProperties = texture->GetProperties();
	if(arrayLayer >= textureProperties.GetFaceCount())
	{
		B3D_LOG(Error, LogTexture, "Invalid array index.");
		return;
	}

	if(mipLevel > textureProperties.MipMapCount)
	{
		B3D_LOG(Error, LogTexture, "Mip level out of range. Valid range is [0, {0}].", textureProperties.MipMapCount);
		return;
	}

	TShared<PixelData> data = textureProperties.AllocBuffer(arrayLayer, mipLevel);
	data->SetColors(value);

	Write(texture, *data, mipLevel, arrayLayer, TextureWriteFlag::Discard, commandBuffer);
}
}}
