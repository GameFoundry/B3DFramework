//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DD3D12Texture.h"
#include "B3DD3D12BarrierUtility.h"
#include "B3DD3D12GpuDevice.h"
#include "B3DD3D12ResourceManager.h"
#include "B3DD3D12Utility.h"
#include "Managers/B3DD3D12DescriptorManager.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "GpuBackend/B3DGpuVirtualMemory.h"
#include "Profiling/B3DRenderStats.h"
#include "Image/B3DPixelUtility.h"
#include <algorithm>
#include <numeric>

namespace b3d
{
	namespace render
	{
		namespace
		{
			/**
			 * Builds the layout of the pages of @p resource, a reserved texture created on @p device, from its tiling. Its packed mip levels are
			 * the tail of each array layer. Returns false if the tiles don't fit the page order of GpuVirtualTextureLayout.
			 */
			bool TryGetReservedTextureLayout(ID3D12Device* device, ID3D12Resource* resource, GpuVirtualTextureLayout& outLayout)
			{
				const D3D12_RESOURCE_DESC resourceDescription = resource->GetDesc();
				const bool is3D = resourceDescription.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D;

				UINT tileCount = 0;
				D3D12_PACKED_MIP_INFO packedMipInformation = {};
				D3D12_TILE_SHAPE tileShape = {};
				device->GetResourceTiling(resource, &tileCount, &packedMipInformation, &tileShape, nullptr, 0, nullptr);

				GpuVirtualTextureLayoutDescription layoutDescription;
				layoutDescription.Size = Vector3I((i32)resourceDescription.Width, (i32)resourceDescription.Height, is3D ? (i32)resourceDescription.DepthOrArraySize : 1);
				layoutDescription.MipLevelCount = resourceDescription.MipLevels;
				layoutDescription.ArrayLayerCount = is3D ? 1 : resourceDescription.DepthOrArraySize;
				layoutDescription.TileSize = Vector3I((i32)tileShape.WidthInTexels, (i32)tileShape.HeightInTexels, (i32)tileShape.DepthInTexels);
				layoutDescription.FirstTailMipLevel = packedMipInformation.NumStandardMips;
				layoutDescription.TailPageCount = packedMipInformation.NumPackedMips > 0 ? packedMipInformation.NumTilesForPackedMips : 0;

				// The engine's page order must cover the tiles of the resource
				const GpuVirtualTextureLayout layout(layoutDescription);
				if(layout.GetPageCount() != tileCount)
					return false;

				outLayout = layout;
				return true;
			}
		} // namespace

		D3D12Image::D3D12Image(D3D12ResourceManager* owner, const D3D12ImageCreateInformation& createInformation, const GpuVirtualTextureLayout* virtualLayout)
			: TD3D12Resource<IGpuImageResource>(owner, createInformation.Name, createInformation.FaceCount, createInformation.MipLevelCount, createInformation.Aspect), mResource(createInformation.Resource), mAllocation(createInformation.Allocation), mViewFormat(createInformation.ViewFormat), mAllowConcurrentQueueReads(createInformation.AllowConcurrentQueueReads), mIsPresentable(createInformation.IsPresentable)
		{
			if(virtualLayout != nullptr)
				SetVirtualLayout(*virtualLayout);

			for(GpuTextureAspectFlag aspect : kGpuTextureAspects)
			{
				if(!mFullRange.AspectMask.IsSet(aspect))
					continue;

				InitializeNativeLayout(aspect, (u32)createInformation.InitialLayout.GetLayout(aspect));
			}
		}

		D3D12Image::~D3D12Image()
		{
			mResource.Reset();
			GetDevice().GetMemoryManager().FreeMemory(mAllocation);
		}

		D3D12TextureLayout D3D12Image::GetTextureLayout(GpuImageLayout layout, GpuQueueType queueType, GpuQueueMask queues) const
		{
			D3D12TextureLayoutOptions options;
			options.AllowConcurrentQueueReads = mAllowConcurrentQueueReads;
			options.IsAccessedOnSeveralQueueTypes = !(queues & ~GpuQueueMask(GpuQueueId(queueType, 0))).IsEmpty();
			options.IsPresentable = mIsPresentable;

			return D3D12BarrierUtility::TranslateTextureLayout(layout, queueType, options);
		}

		D3D12Texture::D3D12Texture(const TextureCreateInformation& createInformation, GpuDevice& device, const GpuAllocation& allocation, GpuObjectCreateFlags flags)
			: Texture(createInformation, allocation, flags), mGpuDevice(device)
		{
		}

		D3D12Texture::~D3D12Texture()
		{
			ReleaseTexture();

			B3D_INCREMENT_RENDER_STATISTIC_CATEGORY(ResDestroyed, RenderStatObject_Texture);
		}

		void D3D12Texture::Initialize()
		{
			CreateTexture();

			B3D_INCREMENT_RENDER_STATISTIC_CATEGORY(ResCreated, RenderStatObject_Texture);
			Texture::Initialize();
		}

		void D3D12Texture::ReleaseTexture()
		{
			ReleaseViews();

			if(mImage == nullptr)
				return;

			SetCurrentAllocation(GpuAllocation());
			mImage->Destroy();
			mImage = nullptr;
		}

		void D3D12Texture::SwapInternalTexture(Texture& other)
		{
			D3D12Texture& d3d12Other = static_cast<D3D12Texture&>(other);

			Lock lock(mViewMutex);
			Lock otherLock(d3d12Other.mViewMutex);
			std::swap(mImage, d3d12Other.mImage);
			std::swap(mDefaultSRV, d3d12Other.mDefaultSRV);
			std::swap(mViews, d3d12Other.mViews);

			mResourceGeneration++;
			d3d12Other.mResourceGeneration++;
		}

		bool D3D12Texture::BuildResourceDescription(const TextureProperties& properties, D3D12_RESOURCE_DESC& outResourceDesc, DXGI_FORMAT& outViewFormat)
		{
			// Convert pixel format to DXGI format. sRGB variants cannot be used with UAVs, so unordered-access
			// textures keep the linear variant (mirroring the Vulkan backend's storage-image behavior).
			const bool useSRGB = properties.UseHardwareSRGB && !properties.Usage.IsSet(TextureUsageFlag::AllowUnorderedAccessOnTheGPU);
			outViewFormat = D3D12Utility::GetDXGIFormat(properties.Format, useSRGB);
			if (outViewFormat == DXGI_FORMAT_UNKNOWN)
			{
				B3D_LOG(Error, LogRenderBackend, "D3D12: Unsupported texture format");
				return false;
			}

			// Determine resource dimension. Array-ness is expressed through the face count rather than through
			// dedicated array texture types.
			D3D12_RESOURCE_DIMENSION dimension;
			switch (properties.Type)
			{
			case TEX_TYPE_1D:
				dimension = D3D12_RESOURCE_DIMENSION_TEXTURE1D;
				break;
			case TEX_TYPE_2D:
			case TEX_TYPE_CUBE_MAP:
				dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
				break;
			case TEX_TYPE_3D:
				dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
				break;
			default:
				B3D_LOG(Error, LogRenderBackend, "D3D12: Unsupported texture type");
				return false;
			}

			const u32 faceCount = properties.GetFaceCount();

			// Create resource description
			D3D12_RESOURCE_DESC& resourceDesc = outResourceDesc;
			resourceDesc = {};
			resourceDesc.Dimension = dimension;
			resourceDesc.Alignment = 0; // Let D3D12 choose appropriate alignment
			resourceDesc.Width = properties.Width;
			resourceDesc.Height = properties.Height;
			resourceDesc.DepthOrArraySize = (dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D) ? (u16)properties.Depth : (u16)faceCount;
			resourceDesc.MipLevels = (u16)(properties.MipMapCount + 1);
			resourceDesc.Format = D3D12Utility::GetTextureResourceFormat(outViewFormat);
			resourceDesc.SampleDesc.Count = properties.SampleCount > 0 ? properties.SampleCount : 1;
			resourceDesc.SampleDesc.Quality = 0;
			resourceDesc.Flags = D3D12_RESOURCE_FLAG_NONE;

			// Virtual textures are reserved resources, whose tiles must have the standard shape
			resourceDesc.Layout = properties.Usage.IsSet(TextureUsageFlag::Virtual) ? D3D12_TEXTURE_LAYOUT_64KB_UNDEFINED_SWIZZLE : D3D12_TEXTURE_LAYOUT_UNKNOWN;

			// Set resource flags based on usage
			if (properties.Usage.IsSet(TextureUsageFlag::RenderTarget))
			{
				if (PixelUtility::IsDepth(properties.Format))
					resourceDesc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
				else
					resourceDesc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
			}

			if (properties.Usage.IsSet(TextureUsageFlag::DepthStencil))
				resourceDesc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

			if (properties.Usage.IsSet(TextureUsageFlag::AllowUnorderedAccessOnTheGPU))
				resourceDesc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

			return true;
		}

		void D3D12Texture::CreateTexture()
		{
			mResourceGeneration++;

			D3D12GpuDevice& device = static_cast<D3D12GpuDevice&>(mGpuDevice);

			const TextureProperties& properties = GetProperties();

			D3D12_RESOURCE_DESC resourceDesc;
			if (!BuildResourceDescription(properties, resourceDesc, mViewFormat))
				return;

			const u32 faceCount = properties.GetFaceCount();

			// Determine clear value for render targets / depth-stencil targets
			D3D12_CLEAR_VALUE clearValue = {};
			D3D12_CLEAR_VALUE* optimizedClearValue = nullptr;

			if (properties.Usage.IsSet(TextureUsageFlag::RenderTarget) || properties.Usage.IsSet(TextureUsageFlag::DepthStencil))
			{
				clearValue.Format = mViewFormat;
				if (PixelUtility::IsDepth(properties.Format))
				{
					clearValue.DepthStencil.Depth = properties.ClearDepth;
					clearValue.DepthStencil.Stencil = properties.ClearStencil;
				}
				else
				{
					clearValue.Color[0] = properties.ClearColor.R;
					clearValue.Color[1] = properties.ClearColor.G;
					clearValue.Color[2] = properties.ClearColor.B;
					clearValue.Color[3] = properties.ClearColor.A;
				}

				optimizedClearValue = &clearValue;
			}

			const bool allowConcurrentQueueReads = GpuBackendUtility::IsConcurrentlyReadable(properties.Usage);

			D3D12TextureLayout initialLayout = D3D12TextureLayout::Undefined();
			// A texture that starts at rest is created in its resting layout, so it needs no transition. Textures that are not shared between
			// queues rest on the graphics queue. Placed render and depth-stencil targets must have their compression metadata initialized
			// first, which a transition from the undefined layout does, so the submit thread brings those to rest instead.
			const bool startsAtRest = StartsAtRest();
			const bool isTarget = properties.Usage.IsSetAny(TextureUsageFlag::RenderTarget | TextureUsageFlag::DepthStencil);
			if(startsAtRest && !isTarget)
			{
				D3D12TextureLayoutOptions layoutOptions;
				layoutOptions.AllowConcurrentQueueReads = allowConcurrentQueueReads;

				initialLayout = D3D12BarrierUtility::TranslateTextureLayout(GpuImageLayout::ShaderReadOnly, GQT_GRAPHICS, layoutOptions);
			}

			// A virtual texture is a reserved resource, whose tiles get memory through the page table
			const bool isVirtual = properties.Usage.IsSet(TextureUsageFlag::Virtual);
			ComPtr<ID3D12Resource> resource;
			GpuAllocation allocation;
			HRESULT hr;
			if(isVirtual)
				hr = device.GetD3D12Device10()->CreateReservedResource2(&resourceDesc, initialLayout.GetLayout(GpuTextureAspectFlag::Color), nullptr, nullptr, 0, nullptr, IID_PPV_ARGS(&resource));
			else
				hr = device.GetMemoryManager().CreateResource(resourceDesc, mRequestedAllocation, initialLayout.GetLayout(GpuTextureAspectFlag::Color), optimizedClearValue, resource, allocation);

			if (FAILED(hr))
			{
				B3D_LOG(Error, LogRenderBackend, "D3D12: Failed to create texture resource");
				return;
			}

			// Set debug name if available
			if (!properties.Name.empty())
			{
				const WString wideName = ToWideString(properties.Name);
				resource->SetName(wideName.c_str());
			}

			// The pages of a virtual texture are its tiles
			GpuVirtualTextureLayout pageLayout;
			if(isVirtual && !TryGetReservedTextureLayout(device.GetD3D12Device(), resource.Get(), pageLayout))
			{
				B3D_LOG(Error, LogRenderBackend, "D3D12: The tiles of virtual texture '{0}' don't fit the page order of virtual textures.", properties.Name);
				return;
			}

			// Texture arrays with mip levels smaller than a tile need tiled resources tier 4
			const bool isMipmappedArray = isVirtual && pageLayout.GetArrayLayerCount() > 1 && pageLayout.HasTail();
			if(isMipmappedArray && !device.GetCapabilities().VirtualMemory.SupportsMipmappedTextureArrays)
			{
				B3D_LOG(Error, LogRenderBackend, "D3D12: The device cannot create virtual texture array '{0}' with mip levels smaller than a tile.", properties.Name);
				return;
			}

			GpuTextureAspectFlags aspect = GpuTextureAspectFlag::Color;
			if (PixelUtility::IsDepth(properties.Format))
			{
				const bool hasStencil = mViewFormat == DXGI_FORMAT_D24_UNORM_S8_UINT || mViewFormat == DXGI_FORMAT_D32_FLOAT_S8X24_UINT;

				aspect = hasStencil ? (GpuTextureAspectFlag::Depth | GpuTextureAspectFlag::Stencil) : GpuTextureAspectFlags(GpuTextureAspectFlag::Depth);
			}

			D3D12ImageCreateInformation imageCreateInformation;
			imageCreateInformation.Resource = std::move(resource);
			imageCreateInformation.Allocation = allocation;
			imageCreateInformation.ViewFormat = mViewFormat;
			imageCreateInformation.InitialLayout = initialLayout;
			imageCreateInformation.FaceCount = faceCount;
			imageCreateInformation.MipLevelCount = properties.MipMapCount + 1;
			imageCreateInformation.Aspect = aspect;
			imageCreateInformation.AllowConcurrentQueueReads = allowConcurrentQueueReads;
			imageCreateInformation.Name = properties.Name;

			mImage = device.GetResourceManager().Create<D3D12Image>(imageCreateInformation, isVirtual ? &pageLayout : nullptr);
			SetCurrentAllocation(allocation);


			if(startsAtRest && isTarget)
				mImage->RequestRestingTransition(GpuImageLayout::ShaderReadOnly);
			if(UsesDefaultSRV())
				mDefaultSRV = CreateView(TextureSurface::kComplete, ViewType::SRV, 0);

			B3D_LOG(Verbose, LogRenderBackend, "D3D12: Created texture '{0}': {1}x{2}, format={3}, mips={4}", properties.Name, properties.Width, properties.Height, (u32)mViewFormat, properties.MipMapCount + 1);
		}

		void D3D12Texture::RecreateInternalTexture()
		{
			ReleaseTexture();
			CreateTexture();
		}

		u32 D3D12Texture::GetStagingRowPitchInBytes(u32 mipLevel) const
		{
			u32 mipWidth, mipHeight, mipDepth;
			PixelUtility::GetSizeForMipLevel(mProperties.Width, mProperties.Height, mProperties.Depth, mipLevel, mipWidth, mipHeight, mipDepth);

			u32 rowPitch, depthPitch;
			PixelUtility::GetPitch(mipWidth, mipHeight, mipDepth, mProperties.Format, rowPitch, depthPitch);

			const u32 blockSize = PixelUtility::GetBlockSize(mProperties.Format);
			B3D_ASSERT(blockSize != 0);

			// The generic staging pitch is expressed in whole pixels/blocks, so align to a multiple satisfying both D3D12 and the format block size.
			const u32 rowPitchAlignment = std::lcm((u32)D3D12_TEXTURE_DATA_PITCH_ALIGNMENT, blockSize);
			return Math::CeilToMultiple(rowPitch, rowPitchAlignment);
		}

		ImageSubresourcePitch D3D12Texture::GetStagingBufferPitchForSubresource(u32 face, u32 mipLevel) const
		{
			u32 mipWidth, mipHeight, mipDepth;
			PixelUtility::GetSizeForMipLevel(mProperties.Width, mProperties.Height, mProperties.Depth, mipLevel, mipWidth, mipHeight, mipDepth);

			const u32 blockSize = PixelUtility::GetBlockSize(mProperties.Format);
			u32 rowPitchInPixels = GetStagingRowPitchInBytes(mipLevel) / blockSize;

			// Depth slices within a placed footprint are always RowPitch * rows apart, so the slice height stays at the
			// subresource's actual row count.
			u32 sliceHeight = mipHeight;
			if (PixelUtility::IsCompressed(mProperties.Format))
			{
				// For compressed formats the pitch is expressed in blocks
				const Vector2I blockDimension = PixelUtility::GetBlockDimensions(mProperties.Format);
				rowPitchInPixels *= blockDimension.X;
				sliceHeight = Math::DivideAndRoundUp(mipHeight, (u32)blockDimension.Y) * blockDimension.Y;
			}

			return ImageSubresourcePitch(rowPitchInPixels, sliceHeight);
		}

		GpuTextureMappedScope D3D12Texture::Map(u32, u32, GpuMapOptions)
		{
			// D3D12 textures use GPU-local heaps and are not directly mappable
			return GpuTextureMappedScope();
		}

		void D3D12Texture::ReleaseViews()
		{
			D3D12DescriptorManager& descriptorManager = static_cast<D3D12GpuDevice&>(mGpuDevice).GetDescriptorManager();
			if(mDefaultSRV.ptr != 0)
			{
				descriptorManager.FreeCPUDescriptor(D3D12DescriptorHeapType::CBV_SRV_UAV, mDefaultSRV);
				mDefaultSRV = {};
			}

			Lock lock(mViewMutex);
			for(const ViewEntry& entry : mViews)
			{
				if(entry.Handle.ptr != 0)
					descriptorManager.FreeCPUDescriptor(D3D12DescriptorHeapType::CBV_SRV_UAV, entry.Handle);
			}

			mViews.clear();
		}

		D3D12_CPU_DESCRIPTOR_HANDLE D3D12Texture::GetSRVHandle(const TextureSurface& surface)
		{
			if(GetPageTable() != nullptr)
			{
				const TextureSurface resolvedSurface = mProperties.ResolveSurface(surface, false);
#if B3D_BUILD_TYPE_DEVELOPMENT
				ValidateResidentMipLevel(resolvedSurface);
#endif

				// Views whose first mip level is resident don't clamp, and are cached with zero
				const u32 residentMipLevel = GetResidentMipLevel();
				return GetOrCreateView(resolvedSurface, ViewType::SRV, residentMipLevel > resolvedSurface.MipLevel ? residentMipLevel : 0);
			}

			if(UsesDefaultSRV() && surface == TextureSurface::kComplete)
				return mDefaultSRV;

			return GetOrCreateView(surface, ViewType::SRV, 0);
		}

		D3D12_CPU_DESCRIPTOR_HANDLE D3D12Texture::GetUAVHandle(const TextureSurface& surface)
		{
			if(!GetProperties().Usage.IsSet(TextureUsageFlag::AllowUnorderedAccessOnTheGPU))
				return D3D12_CPU_DESCRIPTOR_HANDLE{ 0 };

			return GetOrCreateView(surface, ViewType::UAV, 0);
		}

		D3D12_CPU_DESCRIPTOR_HANDLE D3D12Texture::GetOrCreateView(const TextureSurface& surface, ViewType type, u32 residentMipLevel)
		{
			Lock lock(mViewMutex);

			for(const ViewEntry& entry : mViews)
			{
				if(entry.Type == type && entry.Surface == surface && entry.ResidentMipLevel == residentMipLevel)
					return entry.Handle;
			}

			const D3D12_CPU_DESCRIPTOR_HANDLE handle = CreateView(surface, type, residentMipLevel);
			if(handle.ptr != 0)
				mViews.Add(ViewEntry(surface, type, residentMipLevel, handle));

			return handle;
		}

		D3D12_CPU_DESCRIPTOR_HANDLE D3D12Texture::CreateView(const TextureSurface& surface, ViewType type, u32 residentMipLevel)
		{
			ID3D12Resource* nativeResource = GetD3D12Resource();
			if(nativeResource == nullptr)
				return D3D12_CPU_DESCRIPTOR_HANDLE{ 0 };

			D3D12GpuDevice& device = static_cast<D3D12GpuDevice&>(mGpuDevice);
			ID3D12Device* d3d12Device = device.GetD3D12Device();
			D3D12DescriptorManager& descriptorManager = device.GetDescriptorManager();

			const TextureProperties& properties = GetProperties();
			const TextureSurface view = properties.ResolveSurface(surface, type == ViewType::UAV);

			const u32 baseMip = view.MipLevel;
			const u32 selectedMipCount = view.MipLevelCount;
			const u32 baseFace = view.Face;
			const u32 selectedFaceCount = view.FaceCount;

			D3D12_CPU_DESCRIPTOR_HANDLE handle = descriptorManager.AllocateCPUDescriptor(D3D12DescriptorHeapType::CBV_SRV_UAV);
			if(handle.ptr == 0)
			{
				B3D_LOG(Error, LogRenderBackend, "D3D12: Failed to allocate descriptor for texture view");
				return handle;
			}

			if(type == ViewType::SRV)
			{
				D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
				srvDesc.Format = D3D12Utility::GetShaderResourceViewFormat(mViewFormat);
				srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;

				// The minimum level of detail counts from the resource's first mip level, not the view's, and can't be past the view's last mip
				// level
				const float minimumLod = (float)std::min(residentMipLevel, baseMip + selectedMipCount - 1);
				const D3D12_RESOURCE_DESC resourceDescription = nativeResource->GetDesc();
				srvDesc.ViewDimension = D3D12Utility::GetShaderResourceViewDimension(view.ViewType, resourceDescription.SampleDesc.Count > 1);
				switch(srvDesc.ViewDimension)
				{
				case D3D12_SRV_DIMENSION_TEXTURE1D:
					srvDesc.Texture1D.MostDetailedMip = baseMip;
					srvDesc.Texture1D.MipLevels = selectedMipCount;
					srvDesc.Texture1D.ResourceMinLODClamp = minimumLod;
					break;
				case D3D12_SRV_DIMENSION_TEXTURE1DARRAY:
					srvDesc.Texture1DArray.MostDetailedMip = baseMip;
					srvDesc.Texture1DArray.MipLevels = selectedMipCount;
					srvDesc.Texture1DArray.FirstArraySlice = baseFace;
					srvDesc.Texture1DArray.ArraySize = selectedFaceCount;
					srvDesc.Texture1DArray.ResourceMinLODClamp = minimumLod;
					break;
				case D3D12_SRV_DIMENSION_TEXTURE3D:
					srvDesc.Texture3D.MostDetailedMip = baseMip;
					srvDesc.Texture3D.MipLevels = selectedMipCount;
					srvDesc.Texture3D.ResourceMinLODClamp = minimumLod;
					break;
				case D3D12_SRV_DIMENSION_TEXTURECUBE:
					srvDesc.TextureCube.MostDetailedMip = baseMip;
					srvDesc.TextureCube.MipLevels = selectedMipCount;
					srvDesc.TextureCube.ResourceMinLODClamp = minimumLod;
					break;
				case D3D12_SRV_DIMENSION_TEXTURECUBEARRAY:
					srvDesc.TextureCubeArray.MostDetailedMip = baseMip;
					srvDesc.TextureCubeArray.MipLevels = selectedMipCount;
					srvDesc.TextureCubeArray.First2DArrayFace = baseFace;
					srvDesc.TextureCubeArray.NumCubes = selectedFaceCount / 6;
					srvDesc.TextureCubeArray.ResourceMinLODClamp = minimumLod;
					break;
				case D3D12_SRV_DIMENSION_TEXTURE2DARRAY:
					srvDesc.Texture2DArray.MostDetailedMip = baseMip;
					srvDesc.Texture2DArray.MipLevels = selectedMipCount;
					srvDesc.Texture2DArray.FirstArraySlice = baseFace;
					srvDesc.Texture2DArray.ArraySize = selectedFaceCount;
					srvDesc.Texture2DArray.ResourceMinLODClamp = minimumLod;
					break;
				case D3D12_SRV_DIMENSION_TEXTURE2D:
					srvDesc.Texture2D.MostDetailedMip = baseMip;
					srvDesc.Texture2D.MipLevels = selectedMipCount;
					srvDesc.Texture2D.ResourceMinLODClamp = minimumLod;
					break;
				case D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY:
					B3D_ASSERT(resourceDescription.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D);
					B3D_ASSERT(baseMip == 0 && selectedMipCount == 1);
					srvDesc.Texture2DMSArray.FirstArraySlice = baseFace;
					srvDesc.Texture2DMSArray.ArraySize = selectedFaceCount;
					break;
				case D3D12_SRV_DIMENSION_TEXTURE2DMS:
					B3D_ASSERT(resourceDescription.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D);
					B3D_ASSERT(baseMip == 0 && selectedMipCount == 1);
					break;
				default:
					B3D_ASSERT(false);
					break;
				}

				d3d12Device->CreateShaderResourceView(nativeResource, &srvDesc, handle);
			}
			else
			{
				D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
				uavDesc.Format = mViewFormat;

				uavDesc.ViewDimension = D3D12Utility::GetUnorderedAccessViewDimension(view.ViewType);
				switch(uavDesc.ViewDimension)
				{
				case D3D12_UAV_DIMENSION_TEXTURE1D:
					uavDesc.Texture1D.MipSlice = baseMip;
					break;
				case D3D12_UAV_DIMENSION_TEXTURE1DARRAY:
					uavDesc.Texture1DArray.MipSlice = baseMip;
					uavDesc.Texture1DArray.FirstArraySlice = baseFace;
					uavDesc.Texture1DArray.ArraySize = selectedFaceCount;
					break;
				case D3D12_UAV_DIMENSION_TEXTURE3D:
					uavDesc.Texture3D.MipSlice = baseMip;
					uavDesc.Texture3D.FirstWSlice = 0;
					uavDesc.Texture3D.WSize = std::max(1u, properties.Depth >> baseMip);
					break;
				case D3D12_UAV_DIMENSION_TEXTURE2DARRAY:
					uavDesc.Texture2DArray.MipSlice = baseMip;
					uavDesc.Texture2DArray.FirstArraySlice = baseFace;
					uavDesc.Texture2DArray.ArraySize = selectedFaceCount;
					break;
				case D3D12_UAV_DIMENSION_TEXTURE2D:
					uavDesc.Texture2D.MipSlice = baseMip;
					break;
				default:
					B3D_ASSERT(false);
					break;
				}

				d3d12Device->CreateUnorderedAccessView(nativeResource, nullptr, &uavDesc, handle);
			}

			return handle;
		}

		void D3D12Texture::NotifyResidentMipLevelChanged()
		{
			// Parameter sets resolve their views again when the generation changes
			mResourceGeneration++;
		}

		bool D3D12Texture::UsesDefaultSRV() const
		{
			// Views of virtual textures depend on the resident mip level
			const TextureUsageFlags usage = GetProperties().Usage;
			return !usage.IsSetAny(TextureUsageFlag::RenderTarget | TextureUsageFlag::DepthStencil | TextureUsageFlag::AllowUnorderedAccessOnTheGPU | TextureUsageFlag::Virtual);
		}

		GpuQueueMask D3D12Texture::GetUseMask(u32 mipLevel, u32 arrayLayer, GpuAccessFlags accessFlags) const
		{
			if(mImage == nullptr)
				return GpuQueueMask();

			return mImage->GetSubresourceUseInfo(arrayLayer, mipLevel, accessFlags);
		}

		u32 D3D12Texture::GetBoundCount(u32 subresourceIndex) const
		{
			if(mImage == nullptr)
				return 0;

			u32 face, mipLevel;
			mProperties.MapFromSubresourceIndex(subresourceIndex, face, mipLevel);
			return mImage->GetSubresourceBoundCount(face, mipLevel);
		}

		u32 D3D12Texture::GetUseCount(u32 subresourceIndex) const
		{
			if(mImage == nullptr)
				return 0;

			u32 face, mipLevel;
			mProperties.MapFromSubresourceIndex(subresourceIndex, face, mipLevel);
			return mImage->GetSubresourceUseCount(face, mipLevel);
		}

	} // namespace render
} // namespace b3d
