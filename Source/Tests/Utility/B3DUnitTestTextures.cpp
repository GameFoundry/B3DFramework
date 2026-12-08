//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DUnitTestTextures.h"

#include "Image/B3DTexture.h"
#include "Image/B3DPixelData.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuDeviceCapabilities.h"
#include "CoreObject/B3DRenderThread.h"
#include "Threading/B3DAsyncOp.h"
#include "Testing/B3DTestSuite.h"
#include "B3DApplication.h"

#include <cstring>

namespace b3d
{
	Vector<TShared<PixelData>> WriteTexturePattern(Texture& texture)
	{
		const TextureProperties& properties = texture.GetProperties();
		const u32 faceCount = properties.GetFaceCount();
		const u32 mipLevelCount = properties.MipMapCount + 1;

		Vector<TShared<PixelData>> writtenPixels(faceCount * mipLevelCount);
		for(u32 face = 0; face < faceCount; face++)
		{
			for(u32 mipLevel = 0; mipLevel < mipLevelCount; mipLevel++)
			{
				const TShared<PixelData> levelPixels = properties.AllocBuffer(face, mipLevel);
				u8* const levelBytes = levelPixels->GetData();
				for(u32 byteIndex = 0; byteIndex < levelPixels->GetSize(); byteIndex++)
					levelBytes[byteIndex] = (u8)(face * 61 + mipLevel * 17 + byteIndex * 7);

				texture.WriteData(levelPixels, face, mipLevel);
				writtenPixels[properties.MapToSubresourceIndex(face, mipLevel)] = levelPixels;
			}
		}

		// The render thread runs the writes in order, and keeps their pixels locked until it has
		GetRenderThread().PostCommand([] {}, "WriteTexturePattern", true);

		return writtenPixels;
	}

	void CheckTextureHoldsPixels(TestSuite& testSuite, Texture& texture, const Vector<TShared<PixelData>>& expectedPixels)
	{
		const TShared<GpuDevice> device = GetApplication().GetPrimaryGpuDevice();
		if(device == nullptr || device->GetCapabilities().BackendName == "Null")
			return;

		const TextureProperties& properties = texture.GetProperties();
		const u32 faceCount = properties.GetFaceCount();
		const u32 mipLevelCount = properties.MipMapCount + 1;
		B3D_TEST_ASSERT_EXTERNAL(testSuite, expectedPixels.size() == faceCount * mipLevelCount)
		if(expectedPixels.size() != faceCount * mipLevelCount)
			return;

		for(u32 face = 0; face < faceCount; face++)
		{
			for(u32 mipLevel = 0; mipLevel < mipLevelCount; mipLevel++)
			{
				TAsyncOp<TShared<PixelData>> readOp = texture.ReadData(face, mipLevel);
				readOp.BlockUntilComplete();

				const TShared<PixelData> readPixels = readOp.GetReturnValue();
				const TShared<PixelData>& levelPixels = expectedPixels[properties.MapToSubresourceIndex(face, mipLevel)];
				B3D_TEST_ASSERT_EXTERNAL(testSuite, readPixels != nullptr && levelPixels != nullptr && readPixels->GetSize() == levelPixels->GetSize())
				if(readPixels != nullptr && levelPixels != nullptr && readPixels->GetSize() == levelPixels->GetSize())
					B3D_TEST_ASSERT_EXTERNAL(testSuite, memcmp(readPixels->GetData(), levelPixels->GetData(), levelPixels->GetSize()) == 0)
			}
		}
	}
} // namespace b3d
