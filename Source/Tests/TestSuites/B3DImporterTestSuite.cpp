//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DImporterTestSuite.h"

#include "Importer/B3DImporter.h"
#include "Importer/B3DTextureImportOptions.h"
#include "Audio/B3DAudioClipImportOptions.h"
#include "Image/B3DTexture.h"
#include "Mesh/B3DMesh.h"
#include "Mesh/B3DMeshData.h"
#include "Animation/B3DMorphShapes.h"
#include "GpuBackend/B3DVertexDescription.h"
#include "Image/B3DPixelUtility.h"
#include "Image/B3DTextureCompressor.h"
#include "Image/B3DGenerateMipmap.h"
#include "Image/B3DPixelData.h"
#include "Image/B3DColor.h"
#include "Audio/B3DAudioClip.h"
#include "Resources/B3DBuiltinResources.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuDeviceCapabilities.h"
#include "GpuBackend/B3DGpuBackend.h"
#include "GpuBackend/B3DGpuBackendUtility.h"
#include "Utility/B3DGpuBarrierTestUtility.h"

// Dependencies of the GPU hardware-decode oracle (DecodeToFloatOnGpu) below.
#include "Renderer/B3DRenderer.h"
#include "Renderer/B3DRendererMaterial.h"
#include "Renderer/B3DGpuUniformBuffer.h"
#include "GpuBackend/B3DGpuCommandBuffer.h"
#include "GpuBackend/B3DGpuBuffer.h"
#include "GpuBackend/B3DGpuParameterSet.h"
#include "GpuBackend/B3DGpuPipelineState.h"
#include "CoreObject/B3DRenderThread.h"
#include "Threading/B3DAsyncOp.h"

// B3D primitives for test inputs (config variables / command line) and file output (data streams).
#include "Utility/B3DConfigVariable.h"
#include "Utility/B3DCommandLine.h"
#include "Utility/B3DTimer.h"
#include "FileSystem/B3DFileSystem.h"
#include "FileSystem/B3DDataStream.h"
#include "Serialization/B3DBinaryCloner.h"
#include "Serialization/B3DBinarySerializer.h"
#include "Serialization/B3DSerializedObject.h"
#include "Localization/B3DStringTable.h"
#include "Material/B3DMaterial.h"
#include "Image/B3DSpriteTexture.h"
#include "Resources/B3DResources.h"
#include "Resources/B3DPackage.h"
#include "Resources/B3DPackageManager.h"
#include "Resources/B3DPlainText.h"
#include "Managers/B3DResourceListenerManager.h"
#include "Script/B3DIScriptObjectWrapper.h"
#include "Utility/B3DPersistentCache.h"
#include "Utility/B3DScopeGuard.h"
#include "B3DApplication.h"
#include "B3DUnitTestSerializableObjects.h"
#include "B3DUnitTestTextures.h"
#include "Particles/B3DVectorField.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>

using namespace b3d;

namespace b3d::render
{
	namespace
	{
		/** Per-dispatch constants for the GPU block-decode kernel (maps to the TextureDecompress.bsl `cbuffer Parameters`). */
		B3D_UNIFORM_BUFFER_BEGIN(TextureDecompressParameterDefinition)
			B3D_UNIFORM_BUFFER_MEMBER(Vector2I, gSize)  // Decoded output size in pixels
		B3D_UNIFORM_BUFFER_END

		TextureDecompressParameterDefinition gTextureDecompressParameters;
	}
}

namespace
{
	// ---- Test configuration ----

	/** 
	 * Comparison images and raw block/source dumps are written only when this is enabled (the tests are otherwise
	 * purely numeric). Set via the command line: --test.dumpCompressedImages=true.
	 */
	TConfigVariable<bool> gDumpCompressedImages("test.dumpCompressedImages",
		"Write side-by-side [source | decoded] comparison images and raw block dumps to the working directory during the "
		"GPU texture-compression tests.", false, ConfigVariableFlag::ReadOnly);

	// By default the compression tests run on the small built-in image (or a synthesized gradient for BC6H). These
	// command-line parameters point a test at a larger external asset instead. 
	//   --test.ldrImage=<path>   LDR source for TestGpuCompress_Psnr (any importer-loadable image; dims floored to /4).
	//   --test.bc6hImage=<path>  HDR source for TestGpuCompress_BC6H_Psnr (imported as RGBA32F).
	//   --test.perfImage=<path>  LDR source for TestGpuCompress_Perf (also gates whether that test runs at all).
	//   --test.perfFormats=<list> Comma-separated formats TestGpuCompress_Perf measures (e.g. BC7,BC1); all if not set.
	Path GetImagePathParameter(const String& name)
	{
		const String value = CommandLine::GetParameterValue(name);
		return value.empty() ? Path() : Path(value);
	}

	/**
	 * Unloads unused resources until none of the resources with @p resourceIds are loaded. Returns false if any of them is still loaded after a
	 * timeout. A thread that finished a load may hold its handles for a moment after the load is reported, during which nothing unloads.
	 */
	bool UnloadUnusedResources(std::initializer_list<UUID> resourceIds)
	{
		const auto fnIsAnyLoaded = [&resourceIds]()
		{
			return std::any_of(resourceIds.begin(), resourceIds.end(), [](const UUID& resourceId) { return GetResources().IsLoaded(resourceId); });
		};

		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while(fnIsAnyLoaded() && std::chrono::steady_clock::now() < deadline)
		{
			ResourceListenerManager::Instance().Update();
			GetResources().UnloadAllUnused();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}

		return !fnIsAnyLoaded();
	}

	// ---- CPU reference BCn decoders ----

	// These mirror the hardware BCn decoder bit-for-bit and are used only to measure encoder PSNR. They are the software
	// model the GPU hardware-decoder (below) is cross-checked against.

	// Expands a 565-packed colour to 8-bit per channel by bit replication, matching the hardware BCn decoder.
	void Expand565(u16 c, i32& r, i32& g, i32& b)
	{
		const i32 r5 = (c >> 11) & 0x1F;
		const i32 g6 = (c >> 5) & 0x3F;
		const i32 b5 = c & 0x1F;

		r = (r5 << 3) | (r5 >> 2);
		g = (g6 << 2) | (g6 >> 4);
		b = (b5 << 3) | (b5 >> 2);
	}

	// Reads len bits at absolute bit position start, LSB-first (matching the encoder's bit packing).
	u32 BC6GetBits(const u8* block, u32 start, u32 len)
	{
		u32 v = 0;
		for(u32 i = 0; i < len; ++i)
		{
			const u32 p = start + i;
			v |= (u32)((block[p >> 3] >> (p & 7)) & 1u) << i;
		}
		return v;
	}

	i32 BC6SignExtend(i32 w, i32 bits)
	{
		return (w & (1 << (bits - 1))) ? (w | (~0 << bits)) : w;
	}

	i32 BC6Unquantize(i32 q, i32 prec) // UF16
	{
		if(prec >= 15) return q;
		if(q == 0) return 0;
		if(q == (1 << prec) - 1) return 0xFFFF;
		return ((q << 16) + 0x8000) >> prec;
	}

	i32 BC6Finish(i32 u) { return (u * 31) >> 6; } // UF16 magnitude scale

	i32 BC6Lerp(i32 a, i32 b, i32 i, i32 denom)
	{
		static const i32 w4[16] = { 0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64 };
		static const i32 w3[8] = { 0, 9, 18, 27, 37, 46, 55, 64 };
		const i32* w = (denom == 15) ? w4 : w3;
		return (a * w[denom - i] + b * w[i]) >> 6;
	}

	// Converts a 16-bit half-float bit pattern to a 32-bit float.
	float BC6HalfToFloat(u16 h)
	{
		const u32 sign = (h >> 15) & 1u;
		const u32 exp = (h >> 10) & 0x1Fu;
		const u32 man = h & 0x3FFu;
		u32 out;
		if(exp == 0)
		{
			if(man == 0)
				out = sign << 31; // +/- zero
			else
			{
				// Subnormal half -> normalized float.
				i32 e = -1;
				u32 m = man;
				do { e++; m <<= 1; } while((m & 0x400u) == 0);
				m &= 0x3FFu;
				out = (sign << 31) | ((u32)(127 - 15 - e) << 23) | (m << 13);
			}
		}
		else if(exp == 0x1F)
			out = (sign << 31) | 0x7F800000u | (man << 13); // inf / nan
		else
			out = (sign << 31) | ((exp - 15 + 127) << 23) | (man << 13);

		float f;
		std::memcpy(&f, &out, sizeof(f));

		return f;
	}

	// Decodes a BC1 colour block (8 bytes) into 16 RGBA quads (row-major). With fourColorOnly the 3-colour/punch-through
	// mode is disabled, as required for the BC2/BC3 colour sub-block (whose hardware decode is always 4-colour).
	void DecodeBC1(const u8* block, bool fourColorOnly, u8 outRGBA[64])
	{
		const u16 c0 = (u16)(block[0] | (block[1] << 8));
		const u16 c1 = (u16)(block[2] | (block[3] << 8));

		i32 pal[4][3];
		Expand565(c0, pal[0][0], pal[0][1], pal[0][2]);
		Expand565(c1, pal[1][0], pal[1][1], pal[1][2]);

		bool transparentBlack = false;
		if(c0 > c1 || fourColorOnly)
		{
			for(i32 channelIndex = 0; channelIndex < 3; ++channelIndex)
			{
				pal[2][channelIndex] = (2 * pal[0][channelIndex] + pal[1][channelIndex] + 1) / 3;
				pal[3][channelIndex] = (pal[0][channelIndex] + 2 * pal[1][channelIndex] + 1) / 3;
			}
		}
		else
		{
			for(i32 channelIndex = 0; channelIndex < 3; ++channelIndex)
			{
				pal[2][channelIndex] = (pal[0][channelIndex] + pal[1][channelIndex]) / 2;
				pal[3][channelIndex] = 0;
			}

			transparentBlack = true;
		}

		const u32 indices = block[4] | (block[5] << 8) | (block[6] << 16) | (block[7] << 24);
		for(i32 texelIndex = 0; texelIndex < 16; ++texelIndex)
		{
			const u32 idx = (indices >> (texelIndex * 2)) & 0x3;
			outRGBA[texelIndex * 4 + 0] = (u8)pal[idx][0];
			outRGBA[texelIndex * 4 + 1] = (u8)pal[idx][1];
			outRGBA[texelIndex * 4 + 2] = (u8)pal[idx][2];
			outRGBA[texelIndex * 4 + 3] = (transparentBlack && idx == 3) ? 0 : 255;
		}
	}

	// Decodes a BC4 block (8 bytes) into 16 single-channel values.
	void DecodeBC4(const u8* block, u8 out[16])
	{
		const i32 r0 = block[0];
		const i32 r1 = block[1];

		i32 pal[8];
		pal[0] = r0;
		pal[1] = r1;
		if(r0 > r1)
		{
			for(i32 k = 1; k < 7; ++k)
				pal[k + 1] = ((7 - k) * r0 + k * r1) / 7;
		}
		else
		{
			for(i32 k = 1; k < 5; ++k)
				pal[k + 1] = ((5 - k) * r0 + k * r1) / 5;
			pal[6] = 0;
			pal[7] = 255;
		}

		u64 bits = 0;
		for(i32 i = 0; i < 6; ++i)
			bits |= (u64)block[2 + i] << (i * 8);

		for(i32 texelIndex = 0; texelIndex < 16; ++texelIndex)
		{
			const u32 idx = (u32)((bits >> (texelIndex * 3)) & 0x7);
			out[texelIndex] = (u8)pal[idx];
		}
	}

	// Decodes a BC7 block (16 bytes) into 16 RGBA quads (row-major). Drives every field width off the standard BC7
	// per-mode descriptor table, so enabling a new encoder mode needs no decoder change. Matches the hardware decoder:
	// the P-bit is appended as the endpoint LSB, then the endpoint is bit-replicated up to 8 bits.
	void DecodeBC7(const u8* block, u8 outRGBA[64])
	{
		struct ModeDesc { u8 ns, pb, rb, isb, cb, ab, epb, spb, ib, ib2; };

		// ns=subsets, pb=partition bits, rb=rotation bits, isb=index-selector bits, cb=colour bits, ab=alpha bits,
		// epb=per-endpoint P-bits, spb=shared (per-subset) P-bits, ib=primary index bits, ib2=secondary index bits.
		static const ModeDesc kModes[8] = {
			{ 3, 4, 0, 0, 4, 0, 1, 0, 3, 0 }, // 0
			{ 2, 6, 0, 0, 6, 0, 0, 1, 3, 0 }, // 1
			{ 3, 6, 0, 0, 5, 0, 0, 0, 2, 0 }, // 2
			{ 2, 6, 0, 0, 7, 0, 1, 0, 2, 0 }, // 3
			{ 1, 0, 2, 1, 5, 6, 0, 0, 2, 3 }, // 4
			{ 1, 0, 2, 0, 7, 8, 0, 0, 2, 2 }, // 5
			{ 1, 0, 0, 0, 7, 7, 1, 0, 4, 0 }, // 6
			{ 2, 6, 0, 0, 5, 5, 1, 0, 2, 0 }, // 7
		};

		static const u32 kPart2[64] = {
			0x0000CCCCu, 0x00008888u, 0x0000EEEEu, 0x0000ECC8u, 0x0000C880u, 0x0000FEECu, 0x0000FEC8u, 0x0000EC80u,
			0x0000C800u, 0x0000FFECu, 0x0000FE80u, 0x0000E800u, 0x0000FFE8u, 0x0000FF00u, 0x0000FFF0u, 0x0000F000u,
			0x0000F710u, 0x0000008Eu, 0x00007100u, 0x000008CEu, 0x0000008Cu, 0x00007310u, 0x00003100u, 0x00008CCEu,
			0x0000088Cu, 0x00003110u, 0x00006666u, 0x0000366Cu, 0x000017E8u, 0x00000FF0u, 0x0000718Eu, 0x0000399Cu,
			0x0000AAAAu, 0x0000F0F0u, 0x00005A5Au, 0x000033CCu, 0x00003C3Cu, 0x000055AAu, 0x00009696u, 0x0000A55Au,
			0x000073CEu, 0x000013C8u, 0x0000324Cu, 0x00003BDCu, 0x00006996u, 0x0000C33Cu, 0x00009966u, 0x00000660u,
			0x00000272u, 0x000004E4u, 0x00004E40u, 0x00002720u, 0x0000C936u, 0x0000936Cu, 0x000039C6u, 0x0000639Cu,
			0x00009336u, 0x00009CC6u, 0x0000817Eu, 0x0000E718u, 0x0000CCF0u, 0x00000FCCu, 0x00007744u, 0x0000EE22u
		};

		static const u8 kAnchor2[64] = {
			15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
			15,  2,  8,  2,  2,  8,  8, 15,  2,  8,  2,  2,  8,  8,  2,  2,
			15, 15,  6,  8,  2,  8, 15, 15,  2,  8,  2,  2,  2, 15, 15,  6,
			 6,  2,  6,  8, 15, 15,  2,  2, 15, 15, 15, 15, 15,  2,  2, 15
		};

		static const u32 kPart3[64] = {
			0xF60008CCu, 0x73008CC8u, 0x3310CC80u, 0x00CEEC00u, 0xCC003300u, 0xCC0000CCu, 0x00CCFF00u, 0x3300CCCCu,
			0xF0000F00u, 0xF0000FF0u, 0xFF0000F0u, 0x88884444u, 0x88886666u, 0xCCCC2222u, 0xEC80136Cu, 0x7310008Cu,
			0xC80036C8u, 0x310008CEu, 0xCCC03330u, 0x0CCCF000u, 0xEE0000EEu, 0x77008888u, 0xCC0022C0u, 0x33004430u,
			0x00CC0C22u, 0xFC880344u, 0x06606996u, 0x66009960u, 0xC88C0330u, 0xF9000066u, 0x0CC0C22Cu, 0x73108C00u,
			0xEC801300u, 0x08CEC400u, 0xEC80004Cu, 0x44442222u, 0x0F0000F0u, 0x49242492u, 0x42942942u, 0x0C30C30Cu,
			0x03C0C03Cu, 0xFF0000AAu, 0x5500AA00u, 0xCCCC3030u, 0x0C0CC0C0u, 0x66669090u, 0x0FF0A00Au, 0x5550AAA0u,
			0xF0000AAAu, 0x0E0EE0E0u, 0x88887070u, 0x99906660u, 0xE00E0EE0u, 0x88880770u, 0xF0000666u, 0x99006600u,
			0xFF000066u, 0xC00C0CC0u, 0xCCCC0330u, 0x90006000u, 0x08088080u, 0xEEEE1010u, 0xFFF0000Au, 0x731008CEu
		};

		static const u8 kAnchor3a[64] = {
			 3,  3, 15, 15,  8,  3, 15, 15,  8,  8,  6,  6,  6,  5,  3,  3,
			 3,  3,  8, 15,  3,  3,  6, 10,  5,  8,  8,  6,  8,  5, 15, 15,
			 8, 15,  3,  5,  6, 10,  8, 15, 15,  3, 15,  5, 15, 15, 15, 15,
			 3, 15,  5,  5,  5,  8,  5, 10,  5, 10,  8, 13, 15, 12,  3,  3
		};

		static const u8 kAnchor3b[64] = {
			15,  8,  8,  3, 15, 15,  3,  8, 15, 15, 15, 15, 15, 15, 15,  8,
			15,  8, 15,  3, 15,  8, 15,  8,  3, 15,  6, 10, 15, 15, 10,  8,
			15,  3, 15, 10, 10,  8,  9, 10,  6, 15,  8, 15,  3,  6,  6,  8,
			15,  3, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,  8
		};

		static const i32 kWt[5][16] = {
			{ 0 },
			{ 0, 64 },
			{ 0, 21, 43, 64 },
			{ 0, 9, 18, 27, 37, 46, 55, 64 },
			{ 0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64 }
		};

		u32 pos = 0;
		auto getBits = [&](u32 count) -> u32
		{
			u32 v = 0;
			for(u32 i = 0; i < count; ++i)
			{
				const u32 p = pos + i;
				v |= ((block[p >> 3] >> (p & 7)) & 1u) << i;
			}
			pos += count;
			return v;
		};

		u32 mode = 0;
		while(mode < 8 && getBits(1) == 0)
			++mode;

		if(mode >= 8)
		{
			for(i32 i = 0; i < 64; ++i)
				outRGBA[i] = 0;

			return;
		}
		const ModeDesc& m = kModes[mode];

		const u32 rotation = m.rb ? getBits(m.rb) : 0;
		const u32 idxSel = m.isb ? getBits(m.isb) : 0;
		const u32 partition = m.pb ? getBits(m.pb) : 0;
		const u32 numEnd = m.ns * 2u;

		// Endpoints are stored channel-major: all R, then all G, all B, then (if present) all A.
		i32 ep[6][4] = {};
		for(u32 e = 0; e < numEnd; ++e) ep[e][0] = (i32)getBits(m.cb);
		for(u32 e = 0; e < numEnd; ++e) ep[e][1] = (i32)getBits(m.cb);
		for(u32 e = 0; e < numEnd; ++e) ep[e][2] = (i32)getBits(m.cb);
		if(m.ab)
			for(u32 e = 0; e < numEnd; ++e) ep[e][3] = (i32)getBits(m.ab);

		i32 pbit[6] = { -1, -1, -1, -1, -1, -1 };
		if(m.epb)
			for(u32 e = 0; e < numEnd; ++e) pbit[e] = (i32)getBits(1);
		else if(m.spb)
			for(u32 s = 0; s < m.ns; ++s) { const i32 b = (i32)getBits(1); pbit[2 * s] = b; pbit[2 * s + 1] = b; }

		const i32 cbits = m.cb + ((m.epb || m.spb) ? 1 : 0);
		const i32 abits = m.ab ? (m.ab + ((m.epb || m.spb) ? 1 : 0)) : 0;
		auto expand = [](i32 v, i32 bits) -> i32 { return (v << (8 - bits)) | (v >> (2 * bits - 8)); };

		i32 R8[6], G8[6], B8[6], A8[6];
		for(u32 e = 0; e < numEnd; ++e)
		{
			const i32 p = pbit[e];
			const i32 r = (p >= 0) ? ((ep[e][0] << 1) | p) : ep[e][0];
			const i32 g = (p >= 0) ? ((ep[e][1] << 1) | p) : ep[e][1];
			const i32 b = (p >= 0) ? ((ep[e][2] << 1) | p) : ep[e][2];
			R8[e] = expand(r, cbits);
			G8[e] = expand(g, cbits);
			B8[e] = expand(b, cbits);
			if(m.ab)
			{
				const i32 a = (p >= 0) ? ((ep[e][3] << 1) | p) : ep[e][3];
				A8[e] = expand(a, abits);
			}
			else
				A8[e] = 255;
		}

		u32 anchor[3] = { 0, 0, 0 };
		if(m.ns == 2)
			anchor[1] = kAnchor2[partition];
		else if(m.ns == 3)
		{
			anchor[1] = kAnchor3a[partition];
			anchor[2] = kAnchor3b[partition];
		}

		u32 idx[16] = {};
		u32 idx2[16] = {};
		for(u32 t = 0; t < 16; ++t)
		{
			const bool isAnchor = (t == anchor[0]) || (m.ns >= 2 && t == anchor[1]) || (m.ns >= 3 && t == anchor[2]);
			idx[t] = getBits(isAnchor ? (u32)(m.ib - 1) : m.ib);
		}
		if(m.ib2)
			for(u32 t = 0; t < 16; ++t)
				idx2[t] = getBits((t == 0) ? (u32)(m.ib2 - 1) : m.ib2);

		for(u32 t = 0; t < 16; ++t)
		{
			u32 subset = 0;
			if(m.ns == 2)
				subset = (kPart2[partition] >> t) & 1u;
			else if(m.ns == 3)
			{
				const u32 pv = kPart3[partition];
				subset = ((pv >> (16u + t)) & 1u) ? 2u : (((pv >> t) & 1u) ? 1u : 0u);
			}
			const u32 e0 = 2 * subset, e1 = 2 * subset + 1;

			u32 ci, cw, ai, aw;
			if(m.ib2 == 0) { ci = idx[t]; cw = m.ib; ai = idx[t]; aw = m.ib; }
			else if(idxSel == 0) { ci = idx[t]; cw = m.ib; ai = idx2[t]; aw = m.ib2; }
			else { ci = idx2[t]; cw = m.ib2; ai = idx[t]; aw = m.ib; }

			const i32 wc = kWt[cw][ci];
			const i32 wa = kWt[aw][ai];
			i32 R = ((64 - wc) * R8[e0] + wc * R8[e1] + 32) >> 6;
			i32 G = ((64 - wc) * G8[e0] + wc * G8[e1] + 32) >> 6;
			i32 B = ((64 - wc) * B8[e0] + wc * B8[e1] + 32) >> 6;
			i32 A = ((64 - wa) * A8[e0] + wa * A8[e1] + 32) >> 6;

			if(rotation == 1) { const i32 tmp = R; R = A; A = tmp; }
			else if(rotation == 2) { const i32 tmp = G; G = A; A = tmp; }
			else if(rotation == 3) { const i32 tmp = B; B = A; A = tmp; }

			outRGBA[t * 4 + 0] = (u8)R;
			outRGBA[t * 4 + 1] = (u8)G;
			outRGBA[t * 4 + 2] = (u8)B;
			outRGBA[t * 4 + 3] = (u8)A;
		}
	}

	// Decodes a BC6H block in the unsigned (UF16) variant (16 bytes) into 16 RGB float triplets. Handles all 14 modes;
	// an unrecognised mode lead outputs zero.
	void DecodeBC6H_UF16(const u8* block, float out[16][3])
	{
		const u32 lead = (block[0] & 0x02) ? (block[0] & 0x1F) : (block[0] & 0x01);

		i32 wBits = 0;
		i32 tBits[3] = { 0, 0, 0 };
		bool oneRegion = true;
		bool transformed = false;
		i32 shape = 0;
		// Endpoint codes: ecA[endpoint A/B for subset 0][channel] and ecB for subset 1 (two-region).
		i32 ecA[2][3] = { {0, 0, 0}, {0, 0, 0} }; // [subset][ch] endpoint A (w / y)
		i32 ecB[2][3] = { {0, 0, 0}, {0, 0, 0} }; // [subset][ch] endpoint B (x / z)

		if(lead == 0x03) // mode 11: one region, 10:10, no transform
		{
			wBits = 10; oneRegion = true; transformed = false;
			tBits[0] = tBits[1] = tBits[2] = 10;
			ecA[0][0] = BC6GetBits(block, 5, 10);  // rw
			ecA[0][1] = BC6GetBits(block, 15, 10); // gw
			ecA[0][2] = BC6GetBits(block, 25, 10); // bw
			ecB[0][0] = BC6GetBits(block, 35, 10); // rx
			ecB[0][1] = BC6GetBits(block, 45, 10); // gx
			ecB[0][2] = BC6GetBits(block, 55, 10); // bx
		}
		else if(lead == 0x07) // mode 12: one region, 11-bit base, 9-bit delta (transform)
		{
			wBits = 11; oneRegion = true; transformed = true;
			tBits[0] = tBits[1] = tBits[2] = 9;
			ecA[0][0] = BC6GetBits(block, 5, 10) | (BC6GetBits(block, 44, 1) << 10);
			ecA[0][1] = BC6GetBits(block, 15, 10) | (BC6GetBits(block, 54, 1) << 10);
			ecA[0][2] = BC6GetBits(block, 25, 10) | (BC6GetBits(block, 64, 1) << 10);
			ecB[0][0] = BC6GetBits(block, 35, 9);
			ecB[0][1] = BC6GetBits(block, 45, 9);
			ecB[0][2] = BC6GetBits(block, 55, 9);
		}
		else if(lead == 0x0B) // mode 13: one region, 12-bit base, 8-bit delta (transform)
		{
			wBits = 12; oneRegion = true; transformed = true;
			tBits[0] = tBits[1] = tBits[2] = 8;
			ecA[0][0] = BC6GetBits(block, 5, 10) | (BC6GetBits(block, 44, 1) << 10) | (BC6GetBits(block, 43, 1) << 11);
			ecA[0][1] = BC6GetBits(block, 15, 10) | (BC6GetBits(block, 54, 1) << 10) | (BC6GetBits(block, 53, 1) << 11);
			ecA[0][2] = BC6GetBits(block, 25, 10) | (BC6GetBits(block, 64, 1) << 10) | (BC6GetBits(block, 63, 1) << 11);
			ecB[0][0] = BC6GetBits(block, 35, 8);
			ecB[0][1] = BC6GetBits(block, 45, 8);
			ecB[0][2] = BC6GetBits(block, 55, 8);
		}
		else if(lead == 0x0F) // mode 14: one region, 16-bit base, 4-bit delta (transform)
		{
			wBits = 16; oneRegion = true; transformed = true;
			tBits[0] = tBits[1] = tBits[2] = 4;
			// The top 6 base bits [15:10] are stored MSB-first (block bit 39 = rw[15] .. bit 44 = rw[10]); read them
			// reversed, the same way mode 13 reads its 2 high bits.
			ecA[0][0] = BC6GetBits(block, 5, 10)
			          | (BC6GetBits(block, 44, 1) << 10) | (BC6GetBits(block, 43, 1) << 11) | (BC6GetBits(block, 42, 1) << 12)
			          | (BC6GetBits(block, 41, 1) << 13) | (BC6GetBits(block, 40, 1) << 14) | (BC6GetBits(block, 39, 1) << 15);
			ecA[0][1] = BC6GetBits(block, 15, 10)
			          | (BC6GetBits(block, 54, 1) << 10) | (BC6GetBits(block, 53, 1) << 11) | (BC6GetBits(block, 52, 1) << 12)
			          | (BC6GetBits(block, 51, 1) << 13) | (BC6GetBits(block, 50, 1) << 14) | (BC6GetBits(block, 49, 1) << 15);
			ecA[0][2] = BC6GetBits(block, 25, 10)
			          | (BC6GetBits(block, 64, 1) << 10) | (BC6GetBits(block, 63, 1) << 11) | (BC6GetBits(block, 62, 1) << 12)
			          | (BC6GetBits(block, 61, 1) << 13) | (BC6GetBits(block, 60, 1) << 14) | (BC6GetBits(block, 59, 1) << 15);
			ecB[0][0] = BC6GetBits(block, 35, 4);
			ecB[0][1] = BC6GetBits(block, 45, 4);
			ecB[0][2] = BC6GetBits(block, 55, 4);
		}
		else if(lead == 0x00) // mode 1: two region, 10-bit base, 5/5/5 delta (transform)
		{
			wBits = 10; oneRegion = false; transformed = true;
			tBits[0] = tBits[1] = tBits[2] = 5;
			shape = (i32)BC6GetBits(block, 77, 5);
			ecA[0][0] = BC6GetBits(block, 5, 10);  // rw
			ecA[0][1] = BC6GetBits(block, 15, 10); // gw
			ecA[0][2] = BC6GetBits(block, 25, 10); // bw
			ecB[0][0] = BC6GetBits(block, 35, 5);  // rx
			ecB[0][1] = BC6GetBits(block, 45, 5);  // gx
			ecB[0][2] = BC6GetBits(block, 55, 5);  // bx
			ecA[1][0] = BC6GetBits(block, 65, 5);  // ry
			ecA[1][1] = BC6GetBits(block, 41, 4) | (BC6GetBits(block, 2, 1) << 4);  // gy
			ecA[1][2] = BC6GetBits(block, 61, 4) | (BC6GetBits(block, 3, 1) << 4);  // by
			ecB[1][0] = BC6GetBits(block, 71, 5);  // rz
			ecB[1][1] = BC6GetBits(block, 51, 4) | (BC6GetBits(block, 40, 1) << 4); // gz
			ecB[1][2] = BC6GetBits(block, 50, 1) | (BC6GetBits(block, 60, 1) << 1)
			          | (BC6GetBits(block, 70, 1) << 2) | (BC6GetBits(block, 76, 1) << 3)
			          | (BC6GetBits(block, 4, 1) << 4);                              // bz
		}
		else if(lead == 0x01) // mode 2: two region, 7-bit base, 6/6/6 delta (transform)
		{
			wBits = 7; oneRegion = false; transformed = true;
			tBits[0] = tBits[1] = tBits[2] = 6;
			shape = (i32)BC6GetBits(block, 77, 5);
			ecA[0][0] = BC6GetBits(block, 5, 7);   // rw
			ecA[0][1] = BC6GetBits(block, 15, 7);  // gw
			ecA[0][2] = BC6GetBits(block, 25, 7);  // bw
			ecB[0][0] = BC6GetBits(block, 35, 6);  // rx
			ecB[0][1] = BC6GetBits(block, 45, 6);  // gx
			ecB[0][2] = BC6GetBits(block, 55, 6);  // bx
			ecA[1][0] = BC6GetBits(block, 65, 6);  // ry
			ecA[1][1] = BC6GetBits(block, 41, 4) | (BC6GetBits(block, 24, 1) << 4) | (BC6GetBits(block, 2, 1) << 5); // gy
			ecA[1][2] = BC6GetBits(block, 61, 4) | (BC6GetBits(block, 14, 1) << 4) | (BC6GetBits(block, 22, 1) << 5); // by
			ecB[1][0] = BC6GetBits(block, 71, 6);  // rz
			ecB[1][1] = BC6GetBits(block, 51, 4) | (BC6GetBits(block, 3, 1) << 4) | (BC6GetBits(block, 4, 1) << 5);   // gz
			ecB[1][2] = BC6GetBits(block, 12, 1) | (BC6GetBits(block, 13, 1) << 1) | (BC6GetBits(block, 23, 1) << 2)
			          | (BC6GetBits(block, 32, 1) << 3) | (BC6GetBits(block, 34, 1) << 4) | (BC6GetBits(block, 33, 1) << 5); // bz
		}
		else if(lead == 0x02) // mode 3: two region, 11-bit base, 5/4/4 delta (transform)
		{
			wBits = 11; oneRegion = false; transformed = true;
			tBits[0] = 5; tBits[1] = 4; tBits[2] = 4;
			shape = (i32)BC6GetBits(block, 77, 5);
			ecA[0][0] = BC6GetBits(block, 5, 10) | (BC6GetBits(block, 40, 1) << 10);  // rw
			ecA[0][1] = BC6GetBits(block, 15, 10) | (BC6GetBits(block, 49, 1) << 10); // gw
			ecA[0][2] = BC6GetBits(block, 25, 10) | (BC6GetBits(block, 59, 1) << 10); // bw
			ecB[0][0] = BC6GetBits(block, 35, 5);  // rx
			ecB[0][1] = BC6GetBits(block, 45, 4);  // gx
			ecB[0][2] = BC6GetBits(block, 55, 4);  // bx
			ecA[1][0] = BC6GetBits(block, 65, 5);  // ry
			ecA[1][1] = BC6GetBits(block, 41, 4);  // gy
			ecA[1][2] = BC6GetBits(block, 61, 4);  // by
			ecB[1][0] = BC6GetBits(block, 71, 5);  // rz
			ecB[1][1] = BC6GetBits(block, 51, 4);  // gz
			ecB[1][2] = BC6GetBits(block, 50, 1) | (BC6GetBits(block, 60, 1) << 1)
			          | (BC6GetBits(block, 70, 1) << 2) | (BC6GetBits(block, 76, 1) << 3); // bz
		}
		else if(lead == 0x06) // mode 4: two region, 11-bit base, 4/5/4 delta (transform)
		{
			wBits = 11; oneRegion = false; transformed = true;
			tBits[0] = 4; tBits[1] = 5; tBits[2] = 4;
			shape = (i32)BC6GetBits(block, 77, 5);
			ecA[0][0] = BC6GetBits(block, 5, 10) | (BC6GetBits(block, 39, 1) << 10);  // rw
			ecA[0][1] = BC6GetBits(block, 15, 10) | (BC6GetBits(block, 50, 1) << 10); // gw
			ecA[0][2] = BC6GetBits(block, 25, 10) | (BC6GetBits(block, 59, 1) << 10); // bw
			ecB[0][0] = BC6GetBits(block, 35, 4);  // rx
			ecB[0][1] = BC6GetBits(block, 45, 5);  // gx
			ecB[0][2] = BC6GetBits(block, 55, 4);  // bx
			ecA[1][0] = BC6GetBits(block, 65, 4);  // ry
			ecA[1][1] = BC6GetBits(block, 41, 4) | (BC6GetBits(block, 75, 1) << 4);  // gy
			ecA[1][2] = BC6GetBits(block, 61, 4);  // by
			ecB[1][0] = BC6GetBits(block, 71, 4);  // rz
			ecB[1][1] = BC6GetBits(block, 51, 4) | (BC6GetBits(block, 40, 1) << 4); // gz
			ecB[1][2] = BC6GetBits(block, 69, 1) | (BC6GetBits(block, 60, 1) << 1)
			          | (BC6GetBits(block, 70, 1) << 2) | (BC6GetBits(block, 76, 1) << 3); // bz
		}
		else if(lead == 0x0A) // mode 5: two region, 11-bit base, 4/4/5 delta (transform)
		{
			wBits = 11; oneRegion = false; transformed = true;
			tBits[0] = 4; tBits[1] = 4; tBits[2] = 5;
			shape = (i32)BC6GetBits(block, 77, 5);
			ecA[0][0] = BC6GetBits(block, 5, 10) | (BC6GetBits(block, 39, 1) << 10);  // rw
			ecA[0][1] = BC6GetBits(block, 15, 10) | (BC6GetBits(block, 49, 1) << 10); // gw
			ecA[0][2] = BC6GetBits(block, 25, 10) | (BC6GetBits(block, 60, 1) << 10); // bw
			ecB[0][0] = BC6GetBits(block, 35, 4);  // rx
			ecB[0][1] = BC6GetBits(block, 45, 4);  // gx
			ecB[0][2] = BC6GetBits(block, 55, 5);  // bx
			ecA[1][0] = BC6GetBits(block, 65, 4);  // ry
			ecA[1][1] = BC6GetBits(block, 41, 4);  // gy
			ecA[1][2] = BC6GetBits(block, 61, 4) | (BC6GetBits(block, 40, 1) << 4);  // by
			ecB[1][0] = BC6GetBits(block, 71, 4);  // rz
			ecB[1][1] = BC6GetBits(block, 51, 4);  // gz
			ecB[1][2] = BC6GetBits(block, 50, 1) | (BC6GetBits(block, 69, 1) << 1)
			          | (BC6GetBits(block, 70, 1) << 2) | (BC6GetBits(block, 76, 1) << 3)
			          | (BC6GetBits(block, 75, 1) << 4);                              // bz
		}
		else if(lead == 0x0E) // mode 6: two region, 9-bit base, 5/5/5 delta (transform)
		{
			wBits = 9; oneRegion = false; transformed = true;
			tBits[0] = tBits[1] = tBits[2] = 5;
			shape = (i32)BC6GetBits(block, 77, 5);
			ecA[0][0] = BC6GetBits(block, 5, 9);   // rw
			ecA[0][1] = BC6GetBits(block, 15, 9);  // gw
			ecA[0][2] = BC6GetBits(block, 25, 9);  // bw
			ecB[0][0] = BC6GetBits(block, 35, 5);  // rx
			ecB[0][1] = BC6GetBits(block, 45, 5);  // gx
			ecB[0][2] = BC6GetBits(block, 55, 5);  // bx
			ecA[1][0] = BC6GetBits(block, 65, 5);  // ry
			ecA[1][1] = BC6GetBits(block, 41, 4) | (BC6GetBits(block, 24, 1) << 4);  // gy
			ecA[1][2] = BC6GetBits(block, 61, 4) | (BC6GetBits(block, 14, 1) << 4);  // by
			ecB[1][0] = BC6GetBits(block, 71, 5);  // rz
			ecB[1][1] = BC6GetBits(block, 51, 4) | (BC6GetBits(block, 40, 1) << 4); // gz
			ecB[1][2] = BC6GetBits(block, 50, 1) | (BC6GetBits(block, 60, 1) << 1)
			          | (BC6GetBits(block, 70, 1) << 2) | (BC6GetBits(block, 76, 1) << 3)
			          | (BC6GetBits(block, 34, 1) << 4);                              // bz
		}
		else if(lead == 0x12) // mode 7: two region, 8-bit base, 6/5/5 delta (transform)
		{
			wBits = 8; oneRegion = false; transformed = true;
			tBits[0] = 6; tBits[1] = 5; tBits[2] = 5;
			shape = (i32)BC6GetBits(block, 77, 5);
			ecA[0][0] = BC6GetBits(block, 5, 8);   // rw
			ecA[0][1] = BC6GetBits(block, 15, 8);  // gw
			ecA[0][2] = BC6GetBits(block, 25, 8);  // bw
			ecB[0][0] = BC6GetBits(block, 35, 6);  // rx
			ecB[0][1] = BC6GetBits(block, 45, 5);  // gx
			ecB[0][2] = BC6GetBits(block, 55, 5);  // bx
			ecA[1][0] = BC6GetBits(block, 65, 6);  // ry
			ecA[1][1] = BC6GetBits(block, 41, 4) | (BC6GetBits(block, 24, 1) << 4);  // gy
			ecA[1][2] = BC6GetBits(block, 61, 4) | (BC6GetBits(block, 14, 1) << 4);  // by
			ecB[1][0] = BC6GetBits(block, 71, 6);  // rz
			ecB[1][1] = BC6GetBits(block, 51, 4) | (BC6GetBits(block, 13, 1) << 4); // gz
			ecB[1][2] = BC6GetBits(block, 50, 1) | (BC6GetBits(block, 60, 1) << 1)
			          | (BC6GetBits(block, 23, 1) << 2) | (BC6GetBits(block, 33, 1) << 3)
			          | (BC6GetBits(block, 34, 1) << 4);                              // bz
		}
		else if(lead == 0x16) // mode 8: two region, 8-bit base, 5/6/5 delta (transform)
		{
			wBits = 8; oneRegion = false; transformed = true;
			tBits[0] = 5; tBits[1] = 6; tBits[2] = 5;
			shape = (i32)BC6GetBits(block, 77, 5);
			ecA[0][0] = BC6GetBits(block, 5, 8);   // rw
			ecA[0][1] = BC6GetBits(block, 15, 8);  // gw
			ecA[0][2] = BC6GetBits(block, 25, 8);  // bw
			ecB[0][0] = BC6GetBits(block, 35, 5);  // rx
			ecB[0][1] = BC6GetBits(block, 45, 6);  // gx
			ecB[0][2] = BC6GetBits(block, 55, 5);  // bx
			ecA[1][0] = BC6GetBits(block, 65, 5);  // ry
			ecA[1][1] = BC6GetBits(block, 41, 4) | (BC6GetBits(block, 24, 1) << 4) | (BC6GetBits(block, 23, 1) << 5); // gy
			ecA[1][2] = BC6GetBits(block, 61, 4) | (BC6GetBits(block, 14, 1) << 4);  // by
			ecB[1][0] = BC6GetBits(block, 71, 5);  // rz
			ecB[1][1] = BC6GetBits(block, 51, 4) | (BC6GetBits(block, 40, 1) << 4) | (BC6GetBits(block, 33, 1) << 5); // gz
			ecB[1][2] = BC6GetBits(block, 13, 1) | (BC6GetBits(block, 60, 1) << 1)
			          | (BC6GetBits(block, 70, 1) << 2) | (BC6GetBits(block, 76, 1) << 3)
			          | (BC6GetBits(block, 34, 1) << 4);                              // bz
		}
		else if(lead == 0x1A) // mode 9: two region, 8-bit base, 5/5/6 delta (transform)
		{
			wBits = 8; oneRegion = false; transformed = true;
			tBits[0] = 5; tBits[1] = 5; tBits[2] = 6;
			shape = (i32)BC6GetBits(block, 77, 5);
			ecA[0][0] = BC6GetBits(block, 5, 8);   // rw
			ecA[0][1] = BC6GetBits(block, 15, 8);  // gw
			ecA[0][2] = BC6GetBits(block, 25, 8);  // bw
			ecB[0][0] = BC6GetBits(block, 35, 5);  // rx
			ecB[0][1] = BC6GetBits(block, 45, 5);  // gx
			ecB[0][2] = BC6GetBits(block, 55, 6);  // bx
			ecA[1][0] = BC6GetBits(block, 65, 5);  // ry
			ecA[1][1] = BC6GetBits(block, 41, 4) | (BC6GetBits(block, 24, 1) << 4);  // gy
			ecA[1][2] = BC6GetBits(block, 61, 4) | (BC6GetBits(block, 14, 1) << 4) | (BC6GetBits(block, 23, 1) << 5); // by
			ecB[1][0] = BC6GetBits(block, 71, 5);  // rz
			ecB[1][1] = BC6GetBits(block, 51, 4) | (BC6GetBits(block, 40, 1) << 4); // gz
			ecB[1][2] = BC6GetBits(block, 50, 1) | (BC6GetBits(block, 13, 1) << 1)
			          | (BC6GetBits(block, 70, 1) << 2) | (BC6GetBits(block, 76, 1) << 3)
			          | (BC6GetBits(block, 34, 1) << 4) | (BC6GetBits(block, 33, 1) << 5); // bz
		}
		else if(lead == 0x1E) // mode 10: two region, 6-bit base, 6/6/6, no transform
		{
			wBits = 6; oneRegion = false; transformed = false;
			tBits[0] = tBits[1] = tBits[2] = 6;
			shape = (i32)BC6GetBits(block, 77, 5);
			ecA[0][0] = BC6GetBits(block, 5, 6);   // rw
			ecA[0][1] = BC6GetBits(block, 15, 6);  // gw
			ecA[0][2] = BC6GetBits(block, 25, 6);  // bw
			ecB[0][0] = BC6GetBits(block, 35, 6);  // rx
			ecB[0][1] = BC6GetBits(block, 45, 6);  // gx
			ecB[0][2] = BC6GetBits(block, 55, 6);  // bx
			ecA[1][0] = BC6GetBits(block, 65, 6);  // ry
			ecA[1][1] = BC6GetBits(block, 41, 4) | (BC6GetBits(block, 24, 1) << 4) | (BC6GetBits(block, 21, 1) << 5); // gy
			ecA[1][2] = BC6GetBits(block, 61, 4) | (BC6GetBits(block, 14, 1) << 4) | (BC6GetBits(block, 22, 1) << 5); // by
			ecB[1][0] = BC6GetBits(block, 71, 6);  // rz
			ecB[1][1] = BC6GetBits(block, 51, 4) | (BC6GetBits(block, 11, 1) << 4) | (BC6GetBits(block, 31, 1) << 5); // gz
			ecB[1][2] = BC6GetBits(block, 12, 1) | (BC6GetBits(block, 13, 1) << 1)
			          | (BC6GetBits(block, 23, 1) << 2) | (BC6GetBits(block, 32, 1) << 3)
			          | (BC6GetBits(block, 34, 1) << 4) | (BC6GetBits(block, 33, 1) << 5); // bz
		}
		else
		{
			for(i32 i = 0; i < 16; ++i) { out[i][0] = out[i][1] = out[i][2] = 0.0f; }
			return;
		}

		// Endpoint transform (UF16): subset-0 A is the base; the others are deltas off it when transformed.
		const i32 numSubsets = oneRegion ? 1 : 2;
		i32 EA[2][3], EB[2][3];
		const i32 wmask = (1 << wBits) - 1;
		for(i32 ch = 0; ch < 3; ++ch)
		{
			const i32 base = ecA[0][ch];
			EA[0][ch] = base;
			EB[0][ch] = transformed ? ((BC6SignExtend(ecB[0][ch], tBits[ch]) + base) & wmask) : ecB[0][ch];
			if(numSubsets == 2)
			{
				EA[1][ch] = transformed ? ((BC6SignExtend(ecA[1][ch], tBits[ch]) + base) & wmask) : ecA[1][ch];
				EB[1][ch] = transformed ? ((BC6SignExtend(ecB[1][ch], tBits[ch]) + base) & wmask) : ecB[1][ch];
			}
		}

		// Palette: 16 entries (one region, 4-bit) or 8 (two region, 3-bit).
		const i32 maxIdx = oneRegion ? 16 : 8;
		i32 pal[2][16][3];
		for(i32 r = 0; r < numSubsets; ++r)
			for(i32 ch = 0; ch < 3; ++ch)
			{
				const i32 a = BC6Unquantize(EA[r][ch], wBits);
				const i32 b = BC6Unquantize(EB[r][ch], wBits);
				for(i32 i = 0; i < maxIdx; ++i)
					pal[r][i][ch] = BC6Finish(BC6Lerp(a, b, i, maxIdx - 1));
			}

		// Indices.
		u32 idx[16];
		if(oneRegion)
		{
			u32 start = 65;
			idx[0] = BC6GetBits(block, start, 3); start += 3;
			for(i32 i = 1; i < 16; ++i) { idx[i] = BC6GetBits(block, start, 4); start += 4; }
		}
		else
		{
			static const i32 anchorTable[32] = {
				15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
				15,  2,  8,  2,  2,  8,  8, 15,  2,  8,  2,  2,  8,  8,  2,  2 };
			u32 start = 82;
			idx[0] = BC6GetBits(block, start, 2); start += 2;
			for(i32 i = 1; i < 16; ++i)
			{
				const i32 nbits = (anchorTable[shape] == i) ? 2 : 3;
				idx[i] = BC6GetBits(block, start, nbits); start += nbits;
			}
		}

		static const u32 part2[32] = {
			0x0000CCCCu, 0x00008888u, 0x0000EEEEu, 0x0000ECC8u, 0x0000C880u, 0x0000FEECu, 0x0000FEC8u, 0x0000EC80u,
			0x0000C800u, 0x0000FFECu, 0x0000FE80u, 0x0000E800u, 0x0000FFE8u, 0x0000FF00u, 0x0000FFF0u, 0x0000F000u,
			0x0000F710u, 0x0000008Eu, 0x00007100u, 0x000008CEu, 0x0000008Cu, 0x00007310u, 0x00003100u, 0x00008CCEu,
			0x0000088Cu, 0x00003110u, 0x00006666u, 0x0000366Cu, 0x000017E8u, 0x00000FF0u, 0x0000718Eu, 0x0000399Cu };

		for(i32 i = 0; i < 16; ++i)
		{
			const i32 r = oneRegion ? 0 : (i32)((part2[shape] >> i) & 1u);
			const i32 k = (i32)idx[i];
			for(i32 ch = 0; ch < 3; ++ch)
				out[i][ch] = BC6HalfToFloat((u16)pal[r][k][ch]);
		}
	}

	// ---- GPU hardware-decoder ----

	// Decodes a compressed surface with the GPU's own texture-unit decoder - the exact path used at runtime when the
	// texture is sampled - so PSNR can be measured against what the hardware actually reconstructs. This is the ground
	// truth the CPU reference decoders above are checked against: a large CPU-vs-hardware gap means the CPU decode model
	// (shared by the encoder's cost function) has drifted from the spec, or the backend maps the format incorrectly.

	/** 
	 * RendererMaterial wrapper around the GPU block-decode compute shader: samples a compressed texture and writes the
	 * hardware-decoded RGB into a full-resolution RGBA32F UAV. 
	 */
	class TextureDecompressMaterial : public render::RendererMaterial<TextureDecompressMaterial>
	{
		RMAT_DEF("Tests/TextureDecompress.bsl")

	public:
		TextureDecompressMaterial() = default;

		void Initialize() override
		{
			mParameterLayout->TryGetUniformBufferParameter("Parameters", mParametersBuffer);
			mParameterSet = CreateGpuParameterSet();
		}

		/** Records the dispatch that decodes input (compressed, sampled) into output (RGBA32F UAV). Render thread only. */
		void Execute(render::GpuCommandBuffer& commandBuffer, const TShared<render::Texture>& input, const TShared<render::Texture>& output, const render::GpuBufferMappedScope& parameters, const Vector2I& size)
		{
			mParameterSet->SetSampledTexture("gInput", input);
			mParameterSet->SetStorageTexture("gOutput", output, TextureSurface::kComplete);
			mParametersBuffer.Set(mParameterSet, parameters);

			Bind(commandBuffer, mParameterSet);
			commandBuffer.DispatchCompute((u32)Math::DivideAndRoundUp(size.X, 8), (u32)Math::DivideAndRoundUp(size.Y, 8));
		}

	private:
		render::GpuParameterUniformBuffer mParametersBuffer;
		TShared<render::GpuParameterSet> mParameterSet; /**< Lives as long as the material, so it outlives the decode work recorded with it. */
	};

	/**
	 * Decodes compressed on the render thread using the GPU's texture-unit decoder and sets up an asynchronous read-back.
	 * Uploads the blocks into a sampleable texture of @p compressed's format, dispatches the decode kernel (one thread per
	 * pixel, point-sampling each texel centre), then queues a non-blocking read-back into a freshly allocated RGBA32F
	 * surface. Completes op with that surface, or null on failure.
	 */
	void DecodeOnRenderThread(const TShared<PixelData>& compressed, TAsyncOp<TShared<PixelData>> op)
	{
		AssertIfNotRenderThread();

		const TShared<GpuDevice> gpuDevice = GetApplication().GetPrimaryGpuDevice();
		if(gpuDevice == nullptr)
		{
			op.CompleteOperation(nullptr);
			return;
		}

		GpuWorkContext& gpuContext = render::GetRenderer()->GetGpuContext();

		TextureDecompressMaterial* const material = TextureDecompressMaterial::Get();
		if(material == nullptr || material->GetComputePipeline() == nullptr)
		{
			op.CompleteOperation(nullptr);
			return;
		}

		const u32 width = compressed->GetWidth();
		const u32 height = compressed->GetHeight();
		if(width == 0 || height == 0)
		{
			op.CompleteOperation(nullptr);
			return;
		}

		const TShared<render::GpuCommandBufferPool> pool = render::GpuBarrierTestUtility::CreateCommandBufferPool(*gpuDevice);

		// Compressed source as a sampled texture: sampling it runs the GPU's hardware decode. Uploaded once below.
		TextureCreateInformation inputTextureCreateInformation;
		inputTextureCreateInformation.Type = TEX_TYPE_2D;
		inputTextureCreateInformation.Format = compressed->GetFormat();
		inputTextureCreateInformation.Width = width;
		inputTextureCreateInformation.Height = height;
		inputTextureCreateInformation.Usage = TextureUsageFlag::StoreOnGPU; // device-local, sampled-only

		const TShared<render::Texture> inputTexture = gpuDevice->CreateTexture(inputTextureCreateInformation);
		if(inputTexture == nullptr)
		{
			op.CompleteOperation(nullptr);
			return;
		}

		// Full-resolution decoded output (RGBA32F), device-local + UAV so the compute kernel can write it.
		const TShared<PixelData> destination = PixelData::Create(width, height, 1, PF_RGBA32F);

		TextureCreateInformation outputTextureCreateInformation;
		outputTextureCreateInformation.Type = TEX_TYPE_2D;
		outputTextureCreateInformation.Format = PF_RGBA32F;
		outputTextureCreateInformation.Width = width;
		outputTextureCreateInformation.Height = height;
		outputTextureCreateInformation.Usage = TextureUsageFlag::StoreOnGPU | TextureUsageFlag::AllowUnorderedAccessOnTheGPU;

		const TShared<render::Texture> outputTexture = gpuDevice->CreateTexture(outputTextureCreateInformation);
		if(outputTexture == nullptr)
		{
			op.CompleteOperation(nullptr);
			return;
		}

		const Vector2I size((i32)width, (i32)height);

		const TShared<render::GpuBuffer> parameterBuffer = render::gTextureDecompressParameters.CreateScratchBuffer(gpuContext);
		if(parameterBuffer == nullptr)
		{
			op.CompleteOperation(nullptr);
			return;
		}

		render::GpuBufferMappedScope parameters = parameterBuffer->Map(GpuMapOption::Write);
		render::gTextureDecompressParameters.gSize.Set(parameters, size);
		parameters.Unmap();

		// Dispatch command buffer: upload the blocks, then decode. The upload returns the input to rest, where the dispatch samples it. The
		// dispatch overwrites the output and returns it to rest, where the read-back takes it from.
		render::GpuCommandBufferCreateInformation commandBufferInfo;
		commandBufferInfo.Name = "TextureDecompress";

		const TShared<render::GpuCommandBuffer> commandBuffer = pool->Create(commandBufferInfo);

		const render::GpuAccessState outputRest = GpuBackendUtility::GetRestingState(*outputTexture, commandBuffer->GetQueueType());
		const render::GpuAccessState discardedOutputRest = render::GpuBarrierTestUtility::GetDiscardedRestingState(*outputTexture, commandBuffer->GetQueueType());
		const render::GpuAccessState computeWrite(render::GpuStageFlag::ComputeShaderNonUniform, GpuAccessFlag::Write, render::GpuImageLayout::General);

		render::TextureUtility::Write(inputTexture, *compressed, 0, 0, render::TextureWriteFlag::Normal, commandBuffer);
		commandBuffer->IssueBarriers(render::GpuTextureBarrier(outputTexture, discardedOutputRest, computeWrite));
		material->Execute(*commandBuffer, inputTexture, outputTexture, parameters, size);
		commandBuffer->IssueBarriers(render::GpuTextureBarrier(outputTexture, computeWrite, outputRest));

		gpuContext.SubmitCommandBuffer(commandBuffer);
		gpuDevice->WaitUntilIdle();

		// Final command buffer: a single non-blocking read-back of the decoded surface.
		render::GpuCommandBufferCreateInformation readbackInfo;
		readbackInfo.Name = "TextureDecompressReadback";

		const TShared<render::GpuCommandBuffer> readbackCommandBuffer = pool->Create(readbackInfo);

		const u32 readSize = destination->GetConsecutiveSize();
		TAsyncOp<TShared<PixelData>> readOp = render::TextureUtility::ReadAsync(outputTexture, *readbackCommandBuffer);

		readbackCommandBuffer->OnDidComplete.Connect(
			[op, readOp, outputTexture, inputTexture, destination, readSize]() mutable
			{
				const TShared<PixelData> data = readOp.GetReturnValue();
				if(data == nullptr)
				{
					op.CompleteOperation(nullptr);
					return;
				}

				const u32 rows = data->GetHeight();
				const u32 destinationRowByteCount = (rows != 0) ? (readSize / rows) : readSize; // tightly-packed pixel row
				const u32 sourceRowPitch = data->GetRowPitch();
				const u8* const sourceData = (const u8*)data->GetData();
				u8* const destinationData = destination->GetData();

				for(u32 y = 0; y < rows; ++y)
					memcpy(destinationData + (u64)y * destinationRowByteCount, sourceData + (u64)y * sourceRowPitch, destinationRowByteCount);

				op.CompleteOperation(destination);
			});

		gpuContext.SubmitCommandBuffer(readbackCommandBuffer);
	}

	/** 
	 * Decodes a block-compressed surface to RGBA32F on the GPU. Runs inline when already on the render thread, otherwise
	 * marshals the work across. The returned operation completes with the decoded surface, or null on failure. 
	 */
	TAsyncOp<TShared<PixelData>> DecodeToFloatOnGpu(const TShared<PixelData>& compressed)
	{
		TAsyncOp<TShared<PixelData>> op;
		if(compressed == nullptr || GetApplication().GetPrimaryGpuDevice() == nullptr)
		{
			op.CompleteOperation(nullptr);
			return op;
		}

		auto fnGpuWork = [compressed, op]() mutable { DecodeOnRenderThread(compressed, op); };
		if(B3D_CURRENT_THREAD_ID == GetRenderThread().GetThreadId())
			fnGpuWork();
		else
			GetRenderThread().PostCommand(std::move(fnGpuWork), "GPU texture decode");

		return op;
	}

	// ---- PSNR + comparison-image helpers ----

	double PsnrFromError(double squaredError, u64 samples)
	{
		const double mse = squaredError / (double)samples;
		if(mse <= 0.0)
			return 99.0;

		return 10.0 * std::log10(255.0 * 255.0 / mse);
	}

	/**
	 * Writes a [source | gap | decoded] comparison PNG. Both inputs are tightly-packed RGBA8 buffers (width*height*4,
	 * top-left origin). name yields "compress_<name>.png".
	 */
	void WriteSideBySidePNG(const String& name, u32 width, u32 height, const Vector<u8>& sourceRGBA, const Vector<u8>& decodedRGBA)
	{
		const u32 gap = 4;
		const u32 compositeWidth = width * 2 + gap;
		const TShared<PixelData> destination = PixelData::Create(compositeWidth, height, 1, PF_RGBA8);
		u8* const destinationData = destination->GetData();
		const u32 rowPitch = destination->GetRowPitch();

		for(u32 y = 0; y < height; ++y)
		{
			u8* const row = destinationData + y * rowPitch;
			for(u32 x = 0; x < width; ++x)
			{
				const u8* const sourcePixel = &sourceRGBA[(y * width + x) * 4];
				const u8* const decodedPixel = &decodedRGBA[(y * width + x) * 4];

				u8* const sourceOutputPixel = row + x * 4;
				u8* const decodedOutputPixel = row + (width + gap + x) * 4;

				sourceOutputPixel[0] = sourcePixel[0]; sourceOutputPixel[1] = sourcePixel[1]; sourceOutputPixel[2] = sourcePixel[2]; sourceOutputPixel[3] = 255;
				decodedOutputPixel[0] = decodedPixel[0]; decodedOutputPixel[1] = decodedPixel[1]; decodedOutputPixel[2] = decodedPixel[2]; decodedOutputPixel[3] = 255;
			}

			// Magenta separator so the seam is obvious.
			for(u32 g = 0; g < gap; ++g)
			{
				u8* const sep = row + (width + g) * 4;
				sep[0] = 255; sep[1] = 0; sep[2] = 255; sep[3] = 255;
			}
		}

		const Path outPath = Path(String("compress_") + name);
		if(PixelUtility::SaveImage(destination, outPath, ImageFormat::PNG, true))
			B3D_LOG(Info, LogPixelUtility, "Wrote compression comparison image '{0}.png'", name);
	}

	/**
	 * Writes a [source | gap | decoded] comparison OpenEXR. Both inputs are tightly-packed RGB float buffers
	 * (width*height*3, top-left origin) of raw linear HDR values. Used for BC6H so the full dynamic range is preserved.
	 */
	void WriteSideBySideEXR(const String& name, u32 width, u32 height, const Vector<float>& sourceRGB, const Vector<float>& decodedRGB)
	{
		const u32 gap = 4;
		const u32 compositeWidth = width * 2 + gap;
		const TShared<PixelData> destination = PixelData::Create(compositeWidth, height, 1, PF_RGB32F);

		for(u32 y = 0; y < height; ++y)
		{
			for(u32 x = 0; x < width; ++x)
			{
				const float* const sourcePixel = &sourceRGB[(y * width + x) * 3];
				const float* const decodedPixel = &decodedRGB[(y * width + x) * 3];

				destination->SetColorAt(Color(sourcePixel[0], sourcePixel[1], sourcePixel[2], 1.0f), x, y);
				destination->SetColorAt(Color(decodedPixel[0], decodedPixel[1], decodedPixel[2], 1.0f), width + gap + x, y);
			}
			// Magenta separator so the seam is obvious.
			for(u32 g = 0; g < gap; ++g)
				destination->SetColorAt(Color(1.0f, 0.0f, 1.0f, 1.0f), width + g, y);
		}

		const Path outPath = Path(String("compress_") + name);
		if(PixelUtility::SaveImage(destination, outPath, ImageFormat::EXR))
			B3D_LOG(Info, LogPixelUtility, "Wrote compression comparison image '{0}.exr'", name);
	}

	/**
	 * Writes a tonemapped [source | gap | decoded] PNG for an HDR (BC6H) comparison. Both inputs are tightly-packed RGB
	 * float buffers (width*height*3) of raw linear HDR values; each is Reinhard-tonemapped and gamma-encoded to 8-bit so
	 * the result is viewable in any image viewer (the companion .exr keeps the full HDR range). name yields
	 * "compress_<name>_tonemapped.png".
	 */
	void WriteSideBySideTonemappedPNG(const String& name, u32 width, u32 height, const Vector<float>& sourceRGB, const Vector<float>& decodedRGB)
	{
		auto fnTonemap = [](float v) -> u8 {
			v = v > 0.0f ? v : 0.0f;
			v = v / (v + 1.0f); // Reinhard
			v = std::pow(v, 1.0f / 2.2f); // gamma encode for display
			return (u8)Math::Clamp((i32)std::lround(v * 255.0f), 0, 255);
		};

		Vector<u8> sourceTonemapped((u64)width * height * 4);
		Vector<u8> decodedTonemapped((u64)width * height * 4);
		for(u64 pixelIndex = 0; pixelIndex < (u64)width * height; ++pixelIndex)
		{
			sourceTonemapped[pixelIndex * 4 + 0] = fnTonemap(sourceRGB[pixelIndex * 3 + 0]); sourceTonemapped[pixelIndex * 4 + 1] = fnTonemap(sourceRGB[pixelIndex * 3 + 1]);
			sourceTonemapped[pixelIndex * 4 + 2] = fnTonemap(sourceRGB[pixelIndex * 3 + 2]); sourceTonemapped[pixelIndex * 4 + 3] = 255;
			decodedTonemapped[pixelIndex * 4 + 0] = fnTonemap(decodedRGB[pixelIndex * 3 + 0]); decodedTonemapped[pixelIndex * 4 + 1] = fnTonemap(decodedRGB[pixelIndex * 3 + 1]);
			decodedTonemapped[pixelIndex * 4 + 2] = fnTonemap(decodedRGB[pixelIndex * 3 + 2]); decodedTonemapped[pixelIndex * 4 + 3] = 255;
		}

		WriteSideBySidePNG(name + "_tonemapped", width, height, sourceTonemapped, decodedTonemapped);
	}

	/**
	 * CPU-decodes a BCn-compressed surface into display-mapped [source]/[decoded] RGBA8 buffers (tightly packed
	 * width*height*4, top-left origin) ready for WriteSideBySidePNG. The channel mapping matches the PSNR test
	 * (BC4 = grey from red, BC5 = red+green, others = RGB), so source and decoded are compared like-for-like.
	 */
	void BuildCompareSurfaces(PixelFormat format, const PixelData& source, const PixelData& compressed, u32 width, u32 height, Vector<u8>& outSource, Vector<u8>& outDecoded)
	{
		const u32 blocksX = width / 4;
		const u32 blocksY = height / 4;
		const u32 blockBytes = (format == PF_BC1 || format == PF_BC4) ? 8u : 16u;
		const u8* const blocks = compressed.GetData();

		outSource.assign((u64)width * height * 4, 0);
		outDecoded.assign((u64)width * height * 4, 0);

		for(u32 blockY = 0; blockY < blocksY; ++blockY)
		{
			for(u32 blockX = 0; blockX < blocksX; ++blockX)
			{
				const u8* const block = blocks + (blockY * blocksX + blockX) * blockBytes;

				u8 decodedRGBA[64];
				u8 decodedRed[16];
				u8 decodedGreen[16];
				if(format == PF_BC1)
					DecodeBC1(block, false, decodedRGBA);
				else if(format == PF_BC3)
				{
					DecodeBC4(block, decodedRed);
					DecodeBC1(block + 8, true, decodedRGBA);
				}
				else if(format == PF_BC4)
					DecodeBC4(block, decodedRed);
				else if(format == PF_BC7)
					DecodeBC7(block, decodedRGBA);
				else // BC5
				{
					DecodeBC4(block, decodedRed);
					DecodeBC4(block + 8, decodedGreen);
				}

				for(u32 i = 0; i < 16; ++i)
				{
					const u32 pixelX = blockX * 4 + (i % 4);
					const u32 pixelY = blockY * 4 + (i / 4);

					const Color sourceColor = source.GetColorAt(pixelX, pixelY);
					const u8 sourceComponent0 = (u8)Math::Clamp((i32)std::lround(sourceColor.R * 255.0f), 0, 255);
					const u8 sourceComponent1 = (u8)Math::Clamp((i32)std::lround(sourceColor.G * 255.0f), 0, 255);
					const u8 sourceComponent2 = (u8)Math::Clamp((i32)std::lround(sourceColor.B * 255.0f), 0, 255);

					u8 sourceRedComponent, sourceGreenComponent, sourceBlueComponent;
					u8 decodedRedComponent, decodedGreenComponent, decodedBlueComponent;
					if(format == PF_BC4)
					{
						sourceRedComponent = sourceGreenComponent = sourceBlueComponent = sourceComponent0;
						decodedRedComponent = decodedGreenComponent = decodedBlueComponent = decodedRed[i];
					}
					else if(format == PF_BC5)
					{
						sourceRedComponent = sourceComponent0;
						sourceGreenComponent = sourceComponent1;
						sourceBlueComponent = 0;

						decodedRedComponent = decodedRed[i];
						decodedGreenComponent = decodedGreen[i];
						decodedBlueComponent = 0;
					}
					else
					{
						sourceRedComponent = sourceComponent0;
						sourceGreenComponent = sourceComponent1;
						sourceBlueComponent = sourceComponent2;
						decodedRedComponent = decodedRGBA[i * 4 + 0];
						decodedGreenComponent = decodedRGBA[i * 4 + 1];
						decodedBlueComponent = decodedRGBA[i * 4 + 2];
					}

					u8* const outSourcePixel = &outSource[((u64)pixelY * width + pixelX) * 4]; 
					outSourcePixel[0] = sourceRedComponent; outSourcePixel[1] = sourceGreenComponent; outSourcePixel[2] = sourceBlueComponent; outSourcePixel[3] = 255;

					u8* const outDecodedPixel = &outDecoded[((u64)pixelY * width + pixelX) * 4]; 
					outDecodedPixel[0] = decodedRedComponent; outDecodedPixel[1] = decodedGreenComponent; outDecodedPixel[2] = decodedBlueComponent; outDecodedPixel[3] = 255;
				}
			}
		}
	}

	/** CPU-decodes a BCn-compressed surface and returns PSNR (dB) vs the source over the channels the format actually carries (BC1 = RGB, BC3 = RGBA, BC4 = R, BC5 = RG, BC7 = RGBA). */
	double ComputeCompressedPsnr(PixelFormat format, const PixelData& source, const PixelData& compressed, u32 width, u32 height)
	{
		const u32 blocksX = width / 4;
		const u32 blocksY = height / 4;
		const u32 blockBytes = (format == PF_BC1 || format == PF_BC4) ? 8u : 16u;
		const u8* const blocks = compressed.GetData();

		double error = 0.0;
		u64 samples = 0;

		for(u32 blockY = 0; blockY < blocksY; ++blockY)
		{
			for(u32 blockX = 0; blockX < blocksX; ++blockX)
			{
				const u8* const block = blocks + (blockY * blocksX + blockX) * blockBytes;

				u8 decodedRGBA[64];
				u8 decodedRed[16];
				u8 decodedGreen[16];
				if(format == PF_BC1)
					DecodeBC1(block, false, decodedRGBA);
				else if(format == PF_BC3)
				{
					DecodeBC4(block, decodedRed);
					DecodeBC1(block + 8, true, decodedRGBA);
				}
				else if(format == PF_BC4)
					DecodeBC4(block, decodedRed);
				else if(format == PF_BC7)
					DecodeBC7(block, decodedRGBA);
				else // BC5
				{
					DecodeBC4(block, decodedRed);
					DecodeBC4(block + 8, decodedGreen);
				}

				for(u32 i = 0; i < 16; ++i)
				{
					const u32 pixelX = blockX * 4 + (i % 4);
					const u32 pixelY = blockY * 4 + (i / 4);
					const Color color = source.GetColorAt(pixelX, pixelY);
					const double sourceComponent0 = (double)Math::Clamp((i32)std::lround(color.R * 255.0f), 0, 255);
					const double sourceComponent1 = (double)Math::Clamp((i32)std::lround(color.G * 255.0f), 0, 255);
					const double sourceComponent2 = (double)Math::Clamp((i32)std::lround(color.B * 255.0f), 0, 255);
					const double sourceComponent3 = (double)Math::Clamp((i32)std::lround(color.A * 255.0f), 0, 255);

					if(format == PF_BC1)
					{
						const double decodedRedComponent = sourceComponent0 - decodedRGBA[i * 4 + 0];
						const double decodedGreenComponent = sourceComponent1 - decodedRGBA[i * 4 + 1];
						const double decodedBlueComponent = sourceComponent2 - decodedRGBA[i * 4 + 2];

						error += decodedRedComponent * decodedRedComponent + decodedGreenComponent * decodedGreenComponent + decodedBlueComponent * decodedBlueComponent; 
						samples += 3;
					}
					else if(format == PF_BC3)
					{
						const double decodedRedComponent = sourceComponent0 - decodedRGBA[i * 4 + 0];
						const double decodedGreenComponent = sourceComponent1 - decodedRGBA[i * 4 + 1];
						const double decodedBlueComponent = sourceComponent2 - decodedRGBA[i * 4 + 2];
						const double decodedAlphaComponent = sourceComponent3 - decodedRed[i];

						error += decodedRedComponent * decodedRedComponent + decodedGreenComponent * decodedGreenComponent + decodedBlueComponent * decodedBlueComponent + decodedAlphaComponent * decodedAlphaComponent; 
						samples += 4;
					}
					else if(format == PF_BC4)
					{
						const double decodedRedComponent = sourceComponent0 - decodedRed[i]; 
						
						error += decodedRedComponent * decodedRedComponent; 
						samples += 1;
					}
					else if(format == PF_BC7)
					{
						const double decodedRedComponent = sourceComponent0 - decodedRGBA[i * 4 + 0];
						const double decodedGreenComponent = sourceComponent1 - decodedRGBA[i * 4 + 1];
						const double decodedBlueComponent = sourceComponent2 - decodedRGBA[i * 4 + 2];
						const double decodedAlphaComponent = sourceComponent3 - decodedRGBA[i * 4 + 3];

						error += decodedRedComponent * decodedRedComponent + decodedGreenComponent * decodedGreenComponent + decodedBlueComponent * decodedBlueComponent + decodedAlphaComponent * decodedAlphaComponent; samples += 4;
					}
					else // BC5
					{
						const double decodedRedComponent = sourceComponent0 - decodedRed[i];
						const double decodedGreenComponent = sourceComponent1 - decodedGreen[i];

						error += decodedRedComponent * decodedRedComponent + decodedGreenComponent * decodedGreenComponent; 
						samples += 2;
					}
				}
			}
		}

		return PsnrFromError(error, samples);
	}

	// ---- Optional file dumps ----

	/**
	 * Writes a raw byte buffer to fileName in the working directory. Used for the optional block/source dumps that let an
	 * external reference decoder re-decode the engine's exact bytes.
	 */
	void DumpRawBuffer(const String& fileName, const void* data, size_t byteCount)
	{
		const TShared<DataStream> stream = FileSystem::CreateAndOpenFile(Path(fileName), FileAccessFlag::Write);
		if(stream != nullptr)
			stream->Write(data, byteCount);
	}

	// ---- Threads ----

	/**
	 * Waits up to 30 seconds for @p threads to finish, for tests that look for a hang and so can't simply join them. Joins the threads if
	 * they all finished, and otherwise detaches them, which can still keep the process from exiting.
	 *
	 * @param	threads				Threads to wait for.
	 * @param	finishedThreadCount	Number of @p threads that finished. Each thread increments it as the last thing it does, and must
	 *								capture it, and anything else it uses, by shared pointer or by value.
	 * @return						True if all @p threads finished.
	 */
	bool JoinThreadsUnlessHung(Vector<std::thread>& threads, const std::atomic<u32>& finishedThreadCount)
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		while(finishedThreadCount.load() != threads.size() && std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));

		const bool allFinished = finishedThreadCount.load() == threads.size();
		for(std::thread& thread : threads)
		{
			if(allFinished)
				thread.join();
			else
				thread.detach();
		}

		return allFinished;
	}

	// ---- Packages ----

	/** Creates a package that holds a string table at "table", with @p value as its "identifier" string. */
	TShared<Package> CreatePackageWithStringTable(const String& name, const String& value)
	{
		const HStringTable table = StringTable::Create();
		table->SetString("identifier", StringTable::kDefaultLanguage, value);

		const TShared<Package> package = Package::Create(name);
		package->AddResource(Path("table"), table);
		return package;
	}

	/**
	 * Clones the registered package at @p packagePath, with its string table at "table" changed to hold @p value as its "identifier" string
	 * (see CreatePackageWithStringTable()). Null if the package isn't registered.
	 */
	TShared<Package> CloneWithChangedStringTable(const Path& packagePath, const String& value)
	{
		TUnique<PackageReadLock> readLock;
		GetPackageManager().AcquireReadLock(packagePath, AcquirePackageReadLockOptions(false), readLock);
		if(readLock == nullptr)
			return nullptr;

		const TShared<Package> clone = readLock->GetPackage()->Clone();
		const TShared<StringTable> table = std::static_pointer_cast<StringTable>(clone->DeserializeResource(Path("table")));
		if(table == nullptr)
			return nullptr;

		table->SetString("identifier", StringTable::kDefaultLanguage, value);
		clone->SetResource(table);
		return clone;
	}

	/** Creates a string table with the ID of @p table, for StrongResourceHandle::ReplaceResource(), with @p value as its "identifier" string. */
	TShared<StringTable> CreateReplacementStringTable(const HStringTable& table, const String& value)
	{
		const TShared<StringTable> replacementTable = StringTable::CreateShared();
		replacementTable->SetId(table.GetId());
		replacementTable->SetString("identifier", StringTable::kDefaultLanguage, value);
		return replacementTable;
	}

	/**
	 * Loads the string table at "table" in the registered package at @p packagePath through the resource system, and returns its
	 * "identifier" string (see CreatePackageWithStringTable()). Empty if it doesn't load. The table is unloaded again.
	 */
	String LoadStringTableValue(const Path& packagePath)
	{
		const HStringTable table = GetResources().Load<StringTable>(Path(packagePath.ToString() + "/table"), ResourceLoadOptions(false, true, false));
		if(table == nullptr || !table.IsLoaded(false))
			return String();

		return table->GetString("identifier", StringTable::kDefaultLanguage);
	}

	/** Returns the bytes of the file at @p path. Empty if it can't be read. */
	Vector<u8> ReadFileBytes(const Path& path)
	{
		const TShared<DataStream> stream = FileSystem::OpenFile(path);
		if(stream == nullptr)
			return Vector<u8>();

		Vector<u8> bytes(stream->Size());
		stream->Read(bytes.data(), bytes.size());
		stream->Close();
		return bytes;
	}

	/** Returns the names of the files directly in @p folder, sorted. */
	Vector<String> CreateFileNameList(const Path& folder)
	{
		Vector<Path> files;
		Vector<Path> folders;
		FileSystem::GetChildren(folder, files, folders);

		Vector<String> fileNames;
		for(const Path& file : files)
			fileNames.push_back(file.GetFilename());

		std::sort(fileNames.begin(), fileNames.end());
		return fileNames;
	}

	/** Returns the version of a package's file format. Read through the package's RTTI type, as the package doesn't expose it. */
	PackageVersion GetPackageVersion(Package& package)
	{
		RTTIType* const rtti = Package::GetRttiStatic();
		auto* const versionField = static_cast<RTTIIteratorField*>(rtti->FindField("mVersion"));

		FrameAllocatorScope frameAllocatorScope;
		FrameAllocator& frameAllocator = GetFrameAllocator();

		const TShared<IRTTIIterator> iterator = versionField->GetIterator(rtti, &package, frameAllocator);
		return *static_cast<const PackageVersion*>(versionField->GetIteratorValue(rtti, &package, frameAllocator, *iterator));
	}

	/** Sets the version of a package's file format. Set through the package's RTTI type, as the package doesn't expose it. */
	void SetPackageVersion(Package& package, PackageVersion version)
	{
		RTTIType* const rtti = Package::GetRttiStatic();
		auto* const versionField = static_cast<RTTIIteratorField*>(rtti->FindField("mVersion"));

		FrameAllocatorScope frameAllocatorScope;
		FrameAllocator& frameAllocator = GetFrameAllocator();

		const TShared<IRTTIIterator> iterator = versionField->GetIterator(rtti, &package, frameAllocator);
		versionField->SetIteratorValue(rtti, &package, frameAllocator, *iterator, &version);
	}

	/** Saves @p package to a new file at @p path, and associates the file with it. Returns true if the save succeeded. */
	bool SavePackageToFile(Package& package, const Path& path, const SavePackageOptions& options)
	{
		const TShared<DataStream> stream = FileSystem::CreateAndOpenFile(path);
		if(stream == nullptr)
			return false;

		const bool isSaved = package.Save(stream, options).IsSuccessful();
		stream->Close();

		if(isSaved)
			package.AssociateFileWithPackage(path);

		return isSaved;
	}

	/** Creates @p byteCount bytes, which differ for each @p seed. */
	TShared<MemoryDataStream> CreateStreamingDataTestBytes(u32 byteCount, u8 seed)
	{
		const TShared<MemoryDataStream> bytes = B3DMakeShared<MemoryDataStream>(byteCount);
		for(u32 byteIndex = 0; byteIndex < byteCount; ++byteIndex)
			bytes->Data()[byteIndex] = (u8)(seed + byteIndex * 7);

		return bytes;
	}

	/**
	 * Checks @p package reports a location in the file at @p expectedFilePath for each of @p streamingData, aligned, and holding the bytes of the part
	 * at the same index of @p parts.
	 */
	void CheckStreamingDataLocations(TestSuite& testSuite, const Package& package, const Path& expectedFilePath, const Vector<TShared<StreamingData>>& streamingData,
		const Vector<TShared<MemoryDataStream>>& parts)
	{
		const TShared<DataStream> fileStream = FileSystem::OpenFile(expectedFilePath);
		B3D_TEST_ASSERT_EXTERNAL(testSuite, fileStream != nullptr)
		if(fileStream == nullptr)
			return;

		for(u32 streamingDataIndex = 0; streamingDataIndex < (u32)streamingData.size() && streamingDataIndex < (u32)parts.size(); ++streamingDataIndex)
		{
			const TOptional<StreamingDataLocation> location = package.TryGetStreamingDataLocation(streamingData[streamingDataIndex]->GetId());
			B3D_TEST_ASSERT_EXTERNAL(testSuite, location.has_value())
			if(!location.has_value())
				continue;

			MemoryDataStream& part = *parts[streamingDataIndex];
			B3D_TEST_ASSERT_EXTERNAL(testSuite, location->FilePath == expectedFilePath)
			B3D_TEST_ASSERT_EXTERNAL(testSuite, location->ByteCount == part.Size())
			B3D_TEST_ASSERT_EXTERNAL(testSuite, location->Offset % StreamingData::GetAlignment(location->ByteCount) == 0)

			Vector<u8> bytes(location->ByteCount);
			fileStream->Seek(location->Offset);
			const bool isRead = fileStream->Read(bytes.data(), bytes.size()) == bytes.size();
			B3D_TEST_ASSERT_EXTERNAL(testSuite, isRead && location->ByteCount == part.Size() && memcmp(bytes.data(), part.Data(), bytes.size()) == 0)
		}

		fileStream->Close();
	}

	/** Returns the IDs of the StreamingData of @p resourceId in registered packages, sorted (see StreamingData::CreatePackageEntryList()). */
	Vector<UUID> CreateSortedStreamingDataIdList(const UUID& resourceId)
	{
		Vector<UUID> ids;
		for(const StreamingDataPackageEntry& streamingDataPackageEntry : StreamingData::CreatePackageEntryList(resourceId))
			ids.push_back(streamingDataPackageEntry.Id);

		std::sort(ids.begin(), ids.end());
		return ids;
	}

	/** Returns @p entries, of a resource whose StreamingMetaData is of type @p T, with a copy in another format, with its own ID, before and after each. */
	template<class T>
	Vector<StreamingDataPackageEntry> AddStreamingDataInOtherFormat(const Vector<StreamingDataPackageEntry>& entries)
	{
		Vector<StreamingDataPackageEntry> output;
		for(const StreamingDataPackageEntry& entry : entries)
		{
			const TShared<T> metaData = B3DMakeShared<T>(*entry.MetaData->As<T>());
			metaData->Format = StreamingDataFormat("OtherFormat");

			output.push_back(StreamingDataPackageEntry(UUIDGenerator::GenerateRandom(), entry.Name, metaData, entry.ParentDataVersion));
			output.push_back(entry);
			output.push_back(StreamingDataPackageEntry(UUIDGenerator::GenerateRandom(), entry.Name, metaData, entry.ParentDataVersion));
		}

		return output;
	}

	/** Returns the meta-data of @p streamingData if it is of type @p T, or null otherwise. */
	template<class T>
	const T* GetStreamingMetaData(const StreamingData& streamingData)
	{
		const TShared<StreamingMetaData> metaData = streamingData.GetStreamingMetaData();
		return metaData != nullptr ? metaData->As<T>() : nullptr;
	}

	/** Creates mesh data with positions in the first of @p streamIndices, and texture coordinates in each of the others. */
	TShared<MeshData> CreateStreamingTestMeshData(u32 vertexCount, u32 indexCount, IndexType indexType, const Vector<u32>& streamIndices)
	{
		TInlineArray<VertexElement, 8> vertexElements;
		vertexElements.Add(VertexElement(VET_FLOAT3, VES_POSITION, 0, streamIndices[0]));
		for(u32 entryIndex = 1; entryIndex < (u32)streamIndices.size(); ++entryIndex)
			vertexElements.Add(VertexElement(VET_FLOAT2, VES_TEXCOORD, (u16)(entryIndex - 1), streamIndices[entryIndex]));

		const TShared<MeshData> meshData = MeshData::Create(vertexCount, indexCount, B3DMakeShared<VertexDescription>(vertexElements), indexType);
		for(u32 index = 0; index < indexCount; ++index)
		{
			if(indexType == IT_16BIT)
				meshData->GetIndices16()[index] = (u16)(index * 3 % vertexCount);
			else
				meshData->GetIndices32()[index] = index * 3 % vertexCount;
		}

		// All attributes are floats. After an odd number of 16-bit indices they aren't aligned.
		u8* const vertexBytes = meshData->GetIndexData() + indexCount * meshData->GetIndexElementSize();
		for(u32 floatIndex = 0; floatIndex < meshData->GetStreamSize() / sizeof(float); ++floatIndex)
		{
			const float value = (float)(floatIndex * 7 % 101) - 50.0f;
			memcpy(vertexBytes + floatIndex * sizeof(float), &value, sizeof(float));
		}

		return meshData;
	}

	/** Returns true if both have the same box and sphere. */
	bool AreBoundsEqual(const Bounds& lhs, const Bounds& rhs)
	{
		return lhs.GetBox() == rhs.GetBox() && lhs.GetSphere().Center == rhs.GetSphere().Center && lhs.GetSphere().Radius == rhs.GetSphere().Radius;
	}

	/** Checks that @p mesh, read back from the GPU, holds @p expectedData, and has @p expectedBounds on the main and on the render thread. */
	void CheckMeshHoldsData(TestSuite& testSuite, Mesh& mesh, const MeshData& expectedData, const Bounds& expectedBounds)
	{
		const TShared<MeshData> meshData = mesh.AllocBuffer();
		mesh.ReadData(meshData);

		Bounds renderBounds;
		GetRenderThread().PostCommand([&renderBounds, renderProxy = B3DGetRenderProxy(&mesh)] { renderBounds = renderProxy->GetProperties().Bounds; }, "CheckMeshHoldsData", true);

		B3D_TEST_ASSERT_EXTERNAL(testSuite, AreBoundsEqual(mesh.GetProperties().Bounds, expectedBounds))
		B3D_TEST_ASSERT_EXTERNAL(testSuite, AreBoundsEqual(renderBounds, expectedBounds))
		B3D_TEST_ASSERT_EXTERNAL(testSuite, *meshData->GetVertexDescription() == *expectedData.GetVertexDescription() && meshData->GetIndexType() == expectedData.GetIndexType())

		// The Null backend keeps no buffer contents
		const TShared<GpuDevice> device = GetApplication().GetPrimaryGpuDevice();
		if(device == nullptr || device->GetCapabilities().BackendName == "Null")
			return;

		B3D_TEST_ASSERT_EXTERNAL(testSuite, meshData->GetSize() == expectedData.GetSize() && memcmp(meshData->GetData(), expectedData.GetData(), expectedData.GetSize()) == 0)
	}

	/** Returns true if both hold the same vertex ranges and deltas, of the same number of shapes. */
	bool AreMorphShapeDeltasEqual(const MorphShapeDeltas& lhs, const MorphShapeDeltas& rhs)
	{
		const TArrayView<const u32> lhsRanges = lhs.GetVertexRanges();
		const TArrayView<const u32> rhsRanges = rhs.GetVertexRanges();
		const TArrayView<const u8> lhsDeltas = lhs.GetDeltas();
		const TArrayView<const u8> rhsDeltas = rhs.GetDeltas();

		return lhs.GetShapeCount() == rhs.GetShapeCount() && lhsRanges.Size() == rhsRanges.Size() && lhsDeltas.Size() == rhsDeltas.Size() &&
			memcmp(lhsRanges.Data(), rhsRanges.Data(), lhsRanges.Size() * sizeof(u32)) == 0 && memcmp(lhsDeltas.Data(), rhsDeltas.Data(), lhsDeltas.Size()) == 0;
	}
} // anonymous namespace

ImporterTestSuite::ImporterTestSuite()
	: TestSuite("ImporterTestSuite")
{
#if B3D_BUILD_IMPORTERS
	B3D_ADD_TEST(ImporterTestSuite::TestPngImport_Default)
	B3D_ADD_TEST(ImporterTestSuite::TestPngImport_WithMips)
	B3D_ADD_TEST(ImporterTestSuite::TestPngImport_BC3)
	B3D_ADD_TEST(ImporterTestSuite::TestGpuCompress_Psnr)
	B3D_ADD_TEST(ImporterTestSuite::TestGpuCompress_Perf)
	B3D_ADD_TEST(ImporterTestSuite::TestOggImport_Default)
	B3D_ADD_TEST(ImporterTestSuite::TestOggImport_KeepCompressed)
	B3D_ADD_TEST(ImporterTestSuite::TestFlacImport_Default)
	B3D_ADD_TEST(ImporterTestSuite::TestAudioClipSerialization)
	B3D_ADD_TEST(ImporterTestSuite::TestAudioClipOverwriteWhileStreaming)
	B3D_ADD_TEST(ImporterTestSuite::TestAudioClipResaveFromPackage)
	B3D_ADD_TEST(ImporterTestSuite::TestAudioClipCopyToNewPackage)
	B3D_ADD_TEST(ImporterTestSuite::TestAudioClipFollowsPackageFile)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageFailedSaveKeepsState)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageSaveReportsCopiedResources)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageMoveReservesDestination)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageWriteLockWithResourceDestroy)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageWriteLockWithWaitingWriters)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageNonBlockingWriteLockGivesUp)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageUnloadWakesWaitingLocks)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageNonBlockingWriteLocksTakeNone)
	B3D_ADD_TEST(ImporterTestSuite::TestSavePackagesAsOneChange)
	B3D_ADD_TEST(ImporterTestSuite::TestSavePackagesHoldsNoLockWhileWaiting)
	B3D_ADD_TEST(ImporterTestSuite::TestSavePackagesRollsBack)
	B3D_ADD_TEST(ImporterTestSuite::TestPackagePerResourceCompression)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageMetaDataOnlySave)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageWithoutResources)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageGetResourceByPath)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageSetResourceDependencies)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageRemoveResourceById)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageSetResourcePath)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageConcurrentLockOfMissingPackage)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageManagerReadLockByResourceId)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageSubresourceParent)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageSubresourceInvalidParent)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageManagerSubresourceLookup)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageManagerSubresourceReadLocks)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageManagerSubresourceReadLocksDuringWrite)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageManagerSubresourceReadLocksWithWaitingWriter)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageTrackedRejectsChanges)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageManagerSaveRejectsTrackedPackage)
	B3D_ADD_TEST(ImporterTestSuite::TestStreamingDataSaveAndLoad)
	B3D_ADD_TEST(ImporterTestSuite::TestStreamingDataWithoutPadding)
	B3D_ADD_TEST(ImporterTestSuite::TestStreamingDataInOtherPackages)
	B3D_ADD_TEST(ImporterTestSuite::TestStreamingDataLoadDuringPackageMove)
	B3D_ADD_TEST(ImporterTestSuite::TestStreamingDataKeepsIds)
	B3D_ADD_TEST(ImporterTestSuite::TestStreamingDataPartlyPresent)
	B3D_ADD_TEST(ImporterTestSuite::TestStreamingDataNone)
	B3D_ADD_TEST(ImporterTestSuite::TestStreamingDataObsolete)
	B3D_ADD_TEST(ImporterTestSuite::TestStreamingDataFormats)
	B3D_ADD_TEST(ImporterTestSuite::TestStreamingDataTwoResources)
	B3D_ADD_TEST(ImporterTestSuite::TestStreamingDataLoadOperation)
	B3D_ADD_TEST(ImporterTestSuite::TestStreamingDataLoadDuringSaves)
	B3D_ADD_TEST(ImporterTestSuite::TestStreamingDataReadSourceBytes)
	B3D_ADD_TEST(ImporterTestSuite::TestStreamingDataAddToPackagesRejects)
	B3D_ADD_TEST(ImporterTestSuite::TestStreamingDataPackageEntryList)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageHasStreamingDataFlag)
	B3D_ADD_TEST(ImporterTestSuite::TestTextureStreamingDataSaveAndLoad)
	B3D_ADD_TEST(ImporterTestSuite::TestTextureStreamingDataCubemapCpuCached)
	B3D_ADD_TEST(ImporterTestSuite::TestTextureStreamingDataConvertsFormat)
	B3D_ADD_TEST(ImporterTestSuite::TestTextureStreamingDataKeepsIds)
	B3D_ADD_TEST(ImporterTestSuite::TestTextureStreamingDataFormats)
	B3D_ADD_TEST(ImporterTestSuite::TestLoadFromPackageWithStreamingData)
	B3D_ADD_TEST(ImporterTestSuite::TestTexturePixelFallback)
	B3D_ADD_TEST(ImporterTestSuite::TestTextureWithPixelsInside)
	B3D_ADD_TEST(ImporterTestSuite::TestMeshStreamingDataSaveAndLoad)
	B3D_ADD_TEST(ImporterTestSuite::TestMeshStreamingDataMismatch)
	B3D_ADD_TEST(ImporterTestSuite::TestMeshDataFallback)
	B3D_ADD_TEST(ImporterTestSuite::TestMeshSaveAfterWrite)
	B3D_ADD_TEST(ImporterTestSuite::TestSaveAsSinglePackageKeepsNoObjects)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageDataVersion)
	B3D_ADD_TEST(ImporterTestSuite::TestStreamingDataAddToOtherPackage)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageVersion)
	B3D_ADD_TEST(ImporterTestSuite::TestStreamingDataLocation)
	B3D_ADD_TEST(ImporterTestSuite::TestStreamingDataLocationAfterRepeatedSaves)
	B3D_ADD_TEST(ImporterTestSuite::TestPixelUtilityMipTail)
	B3D_ADD_TEST(ImporterTestSuite::TestResourceLoadMissingDependency)
	B3D_ADD_TEST(ImporterTestSuite::TestResourceLoadNoDoubleDeserialization)
	B3D_ADD_TEST(ImporterTestSuite::TestResourceLoadAllLevels)
	B3D_ADD_TEST(ImporterTestSuite::TestResourceLoadCircularDependency)
	B3D_ADD_TEST(ImporterTestSuite::TestResourceLoadProgress)
	B3D_ADD_TEST(ImporterTestSuite::TestPackageManagerResourceSize)
	B3D_ADD_TEST(ImporterTestSuite::TestResourceHandleWeakRefAfterStrongUnload)
	B3D_ADD_TEST(ImporterTestSuite::TestResourceConcurrentDestroyAndLoad)
	B3D_ADD_TEST(ImporterTestSuite::TestResourceHandleReplaceResource)
	B3D_ADD_TEST(ImporterTestSuite::TestReplacedResourceScriptObject)
	B3D_ADD_TEST(ImporterTestSuite::TestResourceHandleGetSharedDuringReplace)
#endif
	B3D_ADD_TEST(ImporterTestSuite::TestGpuResourceDataAccess)
	B3D_ADD_TEST(ImporterTestSuite::TestGpuCompress_BC6H_Psnr)
	B3D_ADD_TEST(ImporterTestSuite::TestGpuMipmaps_BoxFilter)
}

void ImporterTestSuite::StartUp()
{
	const Path dataFolder = Path::Combine(BuiltinResources::GetUnitTestDataFolder(), "ImporterTests");
	mImagePath = Path::Combine(dataFolder, "TestImage.png");
	mOggPath = Path::Combine(dataFolder, "TestAudio.ogg");
	mFlacPath = Path::Combine(dataFolder, "TestAudio.flac");
}

void ImporterTestSuite::TestPngImport_Default()
{
	TShared<TextureImportOptions> options = TextureImportOptions::Create();

	HTexture texture = GetImporter().Import<Texture>(mImagePath, options);
	B3D_TEST_ASSERT(texture != nullptr)
	B3D_TEST_ASSERT(texture.IsLoaded())

	const TextureProperties& properties = texture->GetProperties();
	B3D_TEST_ASSERT(properties.Format == PF_RGBA8)
	B3D_TEST_ASSERT(properties.Width == 64)
	B3D_TEST_ASSERT(properties.Height == 64)
	B3D_TEST_ASSERT(properties.MipMapCount == 0)
}

void ImporterTestSuite::TestPngImport_WithMips()
{
	TShared<TextureImportOptions> options = TextureImportOptions::Create();
	options->GenerateMips = true;

	HTexture texture = GetImporter().Import<Texture>(mImagePath, options);
	B3D_TEST_ASSERT(texture != nullptr)
	B3D_TEST_ASSERT(texture.IsLoaded())

	const TextureProperties& properties = texture->GetProperties();
	B3D_TEST_ASSERT(properties.Format == PF_RGBA8)
	B3D_TEST_ASSERT(properties.Width == 64)
	B3D_TEST_ASSERT(properties.Height == 64)
	B3D_TEST_ASSERT(properties.MipMapCount == 6)
}

void ImporterTestSuite::TestPngImport_BC3()
{
	TShared<TextureImportOptions> options = TextureImportOptions::Create();
	options->GenerateMips = true;
	options->Format = PF_BC3;

	HTexture texture = GetImporter().Import<Texture>(mImagePath, options);
	B3D_TEST_ASSERT(texture != nullptr)
	B3D_TEST_ASSERT(texture.IsLoaded())

	const TextureProperties& properties = texture->GetProperties();
	B3D_TEST_ASSERT(properties.Format == PF_BC3)
	B3D_TEST_ASSERT(properties.Width == 64)
	B3D_TEST_ASSERT(properties.Height == 64)
	B3D_TEST_ASSERT(properties.MipMapCount == 6)
}

void ImporterTestSuite::TestGpuCompress_Psnr()
{
	// GPU compression needs a real backend; skip on a headless / Null backend so the suite stays green on machines
	// without a usable GPU.
	const TShared<GpuDevice> device = GetApplication().GetPrimaryGpuDevice();
	if(device == nullptr || device->GetCapabilities().BackendName == "Null")
		return;

	// Load the source as RGBA8. --test.ldrImage points the test at a larger external texture (e.g. Cerberus_A.tga) to
	// compare encoders on real content; its dimensions are floored to a multiple of 4 via blocksX/blocksY below.
	TShared<TextureImportOptions> options = TextureImportOptions::Create();
	const Path ldrImage = GetImagePathParameter("test.ldrImage");
	const Path imagePath = ldrImage.IsEmpty() ? mImagePath : ldrImage;
	HTexture texture = GetImporter().Import<Texture>(imagePath, options);
	B3D_TEST_ASSERT(texture != nullptr)
	B3D_TEST_ASSERT(texture.IsLoaded())

	TAsyncOp<TShared<PixelData>> readOp = texture->ReadData(0, 0);
	readOp.BlockUntilComplete();
	TShared<PixelData> source = readOp.GetReturnValue();
	B3D_TEST_ASSERT(source != nullptr)

	const u32 width = source->GetWidth();
	const u32 height = source->GetHeight();
	const u32 blocksX = width / 4;
	const u32 blocksY = height / 4;

	// Cache source pixels as RGBA8 for comparison.
	Vector<u8> convertedSource(width * height * 4);
	for(u32 y = 0; y < height; ++y)
	{
		for(u32 x = 0; x < width; ++x)
		{
			const Color sourceColor = source->GetColorAt(x, y);
			u8* convertedColor = &convertedSource[(y * width + x) * 4];
			convertedColor[0] = (u8)Math::Clamp((i32)std::lround(sourceColor.R * 255.0f), 0, 255);
			convertedColor[1] = (u8)Math::Clamp((i32)std::lround(sourceColor.G * 255.0f), 0, 255);
			convertedColor[2] = (u8)Math::Clamp((i32)std::lround(sourceColor.B * 255.0f), 0, 255);
			convertedColor[3] = (u8)Math::Clamp((i32)std::lround(sourceColor.A * 255.0f), 0, 255);
		}
	}

	struct Case { PixelFormat Format; const char* Name; u32 BlockBytes; };
	const Case cases[] = {
		{ PF_BC1, "BC1", 8 },
		{ PF_BC3, "BC3", 16 },
		{ PF_BC4, "BC4", 8 },
		{ PF_BC5, "BC5", 16 },
		{ PF_BC7, "BC7", 16 },
	};

	// When dumping, write the exact source bytes the engine compresses against so an external reference decoder can be
	// run on identical input (isolating a source-decode difference from a codec difference).
	if(gDumpCompressedImages)
	{
		DumpRawBuffer("source_rgba.bin", convertedSource.data(), convertedSource.size());
		B3D_LOG(Info, LogPixelUtility, "Wrote engine source RGBA8 to source_rgba.bin ({0}x{1})", width, height);
	}

	for(const Case& testCase : cases)
	{
		TShared<PixelData> compressed = PixelData::Create(width, height, 1, testCase.Format);
		CompressionOptions compressionOptions;
		compressionOptions.Format = testCase.Format;

		TAsyncOp<TShared<PixelData>> compressOp = GpuTextureCompressor::Compress(source, compressed, compressionOptions);
		compressOp.BlockUntilComplete();

		const bool compressOk = compressOp.GetReturnValue() != nullptr;
		B3D_TEST_ASSERT(compressOk)

		// CPU reference PSNR over the channels this format carries.
		const double psnr = ComputeCompressedPsnr(testCase.Format, *source, *compressed, width, height);
		B3D_LOG(Info, LogPixelUtility, "GPU compression {0}: PSNR = {1} dB", testCase.Name, psnr);

		// Cross-check against the GPU hardware decode of the same blocks (the authoritative ground truth). LDR BCn decode
		// is exact integer math, so the hardware and the CPU reference decoder must agree to within float-readback
		// rounding. A large gap means either the CPU decoder is biased (so every PSNR reported from it is wrong) or the
		// backend maps the format incorrectly (this is the assert that catches the BC4-as-SNORM class of bug). The 2 dB
		// tolerance is tight enough to catch such bugs yet never trips on rounding (observed agreement <0.35 dB).
		{
			TAsyncOp<TShared<PixelData>> hardwareDecodeOperation = DecodeToFloatOnGpu(compressed);
			hardwareDecodeOperation.BlockUntilComplete();

			const TShared<PixelData> hardwareDecodedPixels = hardwareDecodeOperation.GetReturnValue();
			if(hardwareDecodedPixels != nullptr)
			{
				double hwError = 0.0;
				u64 hwSamples = 0;
				for(u32 blockY = 0; blockY < blocksY; ++blockY)
				{
					for(u32 blockX = 0; blockX < blocksX; ++blockX)
					{
						for(u32 i = 0; i < 16; ++i)
						{
							const u32 pixelX = blockX * 4 + (i % 4);
							const u32 pixelY = blockY * 4 + (i / 4);

							const u8* sourcePixel = &convertedSource[(pixelY * width + pixelX) * 4];
							const Color decodedPixel = hardwareDecodedPixels->GetColorAt(pixelX, pixelY);

							const double convertedDecodedRed = (double)std::lround(decodedPixel.R * 255.0f);
							const double convertedDecodedGreen = (double)std::lround(decodedPixel.G * 255.0f);
							const double convertedDecodedBlue = (double)std::lround(decodedPixel.B * 255.0f);
							const double convertedDecodedAlpha = (double)std::lround(decodedPixel.A * 255.0f);

							if(testCase.Format == PF_BC4)
							{
								double deltaRed = sourcePixel[0] - convertedDecodedRed;

								hwError += deltaRed * deltaRed;
								hwSamples += 1;
							}
							else if(testCase.Format == PF_BC5)
							{
								double deltaRed = sourcePixel[0] - convertedDecodedRed;
								double deltaGreen = sourcePixel[1] - convertedDecodedGreen;

								hwError += deltaRed * deltaRed + deltaGreen * deltaGreen;
								hwSamples += 2;
							}
							else if(testCase.Format == PF_BC1)
							{
								double deltaRed = sourcePixel[0] - convertedDecodedRed;
								double deltaGreen = sourcePixel[1] - convertedDecodedGreen;
								double deltaBlue = sourcePixel[2] - convertedDecodedBlue;

								hwError += deltaRed * deltaRed + deltaGreen * deltaGreen + deltaBlue * deltaBlue;
								hwSamples += 3;
							}
							else
							{
								double deltaRed = sourcePixel[0] - convertedDecodedRed;
								double deltaGreen = sourcePixel[1] - convertedDecodedGreen;
								double deltaBlue = sourcePixel[2] - convertedDecodedBlue;
								double deltaAlpha = sourcePixel[3] - convertedDecodedAlpha;

								hwError += deltaRed * deltaRed + deltaGreen * deltaGreen + deltaBlue * deltaBlue + deltaAlpha * deltaAlpha;
								hwSamples += 4;
							}
						}
					}
				}

				const double hwPsnr = PsnrFromError(hwError, hwSamples);
				B3D_LOG(Info, LogPixelUtility, "GPU compression {0}: HW-decoded PSNR = {1} dB (CPU-decoder PSNR = {2}; delta {3})", testCase.Name, hwPsnr, psnr, psnr - hwPsnr);
				B3D_TEST_ASSERT(std::fabs(psnr - hwPsnr) < 2.0)
			}
			else
				B3D_LOG(Warning, LogPixelUtility, "GPU compression {0}: hardware decode failed (DecodeToFloatOnGpu returned null)", testCase.Name);
		}

		// Sanity floor: a working encoder is far above this; random/garbage blocks would be ~8-10 dB.
		B3D_TEST_ASSERT(psnr > 15.0)

		// Optional dumps: a [source | decoded] comparison PNG, plus raw BC3/BC7 blocks for an external reference decoder
		// run on the identical source bytes written above.
		if(gDumpCompressedImages)
		{
			Vector<u8> sourceForDisplay, decodedForDisplay;
			BuildCompareSurfaces(testCase.Format, *source, *compressed, width, height, sourceForDisplay, decodedForDisplay);
			WriteSideBySidePNG(testCase.Name, width, height, sourceForDisplay, decodedForDisplay);

			if(testCase.Format == PF_BC3 || testCase.Format == PF_BC7)
			{
				const String fileName = String("compress_") + testCase.Name + ".bin";
				DumpRawBuffer(fileName, compressed->GetData(), (size_t)blocksX * blocksY * 16);
				B3D_LOG(Info, LogPixelUtility, "Wrote our {0} blocks to {1} ({2}x{3} blocks)", testCase.Name, fileName, blocksX, blocksY);
			}
		}
	}
}

void ImporterTestSuite::TestGpuCompress_BC6H_Psnr()
{
	// GPU compression needs a real backend; skip on a headless / Null backend.
	const TShared<GpuDevice> device = GetApplication().GetPrimaryGpuDevice();
	if(device == nullptr || device->GetCapabilities().BackendName == "Null")
		return;

	// Source selection. By default a synthesized smooth HDR gradient (values 0..8, beyond the LDR range) keeps the suite
	// self-contained. --test.bc6hImage points the test at a real HDR file instead, imported as full-float RGBA32F (the
	// default PF_RGBA8 would clamp the HDR range away); the native resolution is preserved for a like-for-like compare.
	const Path bc6hImage = GetImagePathParameter("test.bc6hImage");
	const bool fromFile = !bc6hImage.IsEmpty();

	TShared<PixelData> source;
	u32 width, height;
	if(fromFile)
	{
		TShared<TextureImportOptions> options = TextureImportOptions::Create();
		options->Format = PF_RGBA32F;

		HTexture texture = GetImporter().Import<Texture>(bc6hImage, options);
		B3D_TEST_ASSERT(texture != nullptr)
		B3D_TEST_ASSERT(texture.IsLoaded())

		TAsyncOp<TShared<PixelData>> readOp = texture->ReadData(0, 0);
		readOp.BlockUntilComplete();

		source = readOp.GetReturnValue();
		B3D_TEST_ASSERT(source != nullptr)

		width = source->GetWidth();
		height = source->GetHeight();
		B3D_LOG(Info, LogPixelUtility, "GPU compression BC6H: source {0}x{1} from '{2}'", width, height, bc6hImage.ToString());
	}
	else
	{
		width = height = 64;
		source = PixelData::Create(width, height, 1, PF_RGBA32F);
		for(u32 y = 0; y < height; ++y)
		{
			for(u32 x = 0; x < width; ++x)
			{
				Color color;
				color.R = (float)x / (float)(width - 1) * 4.0f;
				color.G = (float)y / (float)(height - 1) * 6.0f;
				color.B = (float)(x + y) / (float)(2 * (width - 1)) * 8.0f;
				color.A = 1.0f;

				source->SetColorAt(color, x, y);
			}
		}
	}

	TShared<PixelData> compressed = PixelData::Create(width, height, 1, PF_BC6H);
	CompressionOptions compressionOptions;
	compressionOptions.Format = PF_BC6H;

	TAsyncOp<TShared<PixelData>> compressOp = GpuTextureCompressor::Compress(source, compressed, compressionOptions);
	compressOp.BlockUntilComplete();

	const bool compressOk = compressOp.GetReturnValue() != nullptr;
	B3D_TEST_ASSERT(compressOk)

	const u32 blocksX = width / 4, blocksY = height / 4;
	const u8* blocks = compressed->GetData();
	double error = 0.0, peak = 0.0;
	u64 samples = 0;

	// Diagnostics to localize HDR range loss: the brightest source sample and what the CPU decoder reconstructs there,
	// plus the max decoded magnitude and a gross-overshoot count.
	double maxSourceChannel = -1.0, sourceAtMax = 0.0, decodedAtMax = 0.0, maxDecoded = 0.0;
	u64 grossOvershoot = 0;

	// Raw HDR display surfaces (RGB float), filled only when dumping a comparison image.
	Vector<float> sourceForDisplay, decodedForDisplay;
	if(gDumpCompressedImages)
	{
		sourceForDisplay.resize((u64)width * height * 3);
		decodedForDisplay.resize((u64)width * height * 3);
	}

	for(u32 blockY = 0; blockY < blocksY; ++blockY)
	{
		for(u32 blockX = 0; blockX < blocksX; ++blockX)
		{
			float decodedBlockPixels[16][3];
			DecodeBC6H_UF16(blocks + ((u64)blockY * blocksX + blockX) * 16, decodedBlockPixels);

			for(u32 i = 0; i < 16; ++i)
			{
				const u32 pixelX = blockX * 4 + (i % 4);
				const u32 pixelY = blockY * 4 + (i / 4);

				const Color sourceColor = source->GetColorAt(pixelX, pixelY);
				const float sourceComponents[3] = { sourceColor.R, sourceColor.G, sourceColor.B };
				for(i32 channel = 0; channel < 3; ++channel)
				{
					const double delta = (double)sourceComponents[channel] - (double)decodedBlockPixels[i][channel];
					error += delta * delta;

					peak = std::max(peak, (double)sourceComponents[channel]);
					++samples;

					maxDecoded = std::max(maxDecoded, (double)decodedBlockPixels[i][channel]);
					if((double)decodedBlockPixels[i][channel] > 1000.0)
						++grossOvershoot;

					if((double)sourceComponents[channel] > maxSourceChannel)
					{
						maxSourceChannel = sourceComponents[channel];
						sourceAtMax = sourceComponents[channel];
						decodedAtMax = decodedBlockPixels[i][channel];
					}
				}

				if(gDumpCompressedImages)
				{
					float* const sourceOutputPixel = &sourceForDisplay[((u64)pixelY * width + pixelX) * 3];
					sourceOutputPixel[0] = sourceComponents[0];
					sourceOutputPixel[1] = sourceComponents[1];
					sourceOutputPixel[2] = sourceComponents[2];

					float* const decodedOutputPixel = &decodedForDisplay[((u64)pixelY * width + pixelX) * 3];
					decodedOutputPixel[0] = decodedBlockPixels[i][0];
					decodedOutputPixel[1] = decodedBlockPixels[i][1];
					decodedOutputPixel[2] = decodedBlockPixels[i][2];
				}
			}
		}
	}

	const double mse = error / (double)samples;
	const double psnr = (mse <= 0.0) ? 99.0 : 10.0 * std::log10(peak * peak / mse);
	B3D_LOG(Info, LogPixelUtility, "GPU compression BC6H: PSNR = {0} dB (peak {1})", psnr, peak);
	B3D_LOG(Info, LogPixelUtility, "GPU compression BC6H: brightest src sample {0} -> CPU-decoded {1}; maxDecoded {2}; grossOvershoot(>1000) {3}/{4}",
		sourceAtMax, decodedAtMax, maxDecoded, grossOvershoot, samples);

	// Cross-check against the GPU hardware decode of the same blocks (the decode path used at runtime when the texture is
	// sampled), measured over the same block-aligned region with the same peak. This is the authoritative tie-breaker
	// between the CPU reference decoder and any other reference decoder for BC6H's transformed high-base modes.
	{
		TAsyncOp<TShared<PixelData>> hardwareDecodeOperation = DecodeToFloatOnGpu(compressed);
		hardwareDecodeOperation.BlockUntilComplete();

		const TShared<PixelData> hardwareDecodedPixels = hardwareDecodeOperation.GetReturnValue();
		if(hardwareDecodedPixels != nullptr)
		{
			double hardwareError = 0.0, hardwareMaxDecoded = 0.0, hardwareDecodedAtMax = 0.0, hardwareMaxSourceChannel = -1.0;
			u64 hardwareSamples = 0, hardwareGrossOvershoot = 0;
			for(u32 pixelY = 0; pixelY < blocksY * 4; ++pixelY)
			{
				for(u32 pixelX = 0; pixelX < blocksX * 4; ++pixelX)
				{
					const Color sourceColor = source->GetColorAt(pixelX, pixelY);
					const Color decodedColor = hardwareDecodedPixels->GetColorAt(pixelX, pixelY);

					const float sourceComponents[3] = { sourceColor.R, sourceColor.G, sourceColor.B };
					const float decodedComponents[3] = { decodedColor.R, decodedColor.G, decodedColor.B };

					for(i32 channel = 0; channel < 3; ++channel)
					{
						const double diff = (double)sourceComponents[channel] - (double)decodedComponents[channel];
						hardwareError += diff * diff;

						++hardwareSamples;
						hardwareMaxDecoded = std::max(hardwareMaxDecoded, (double)decodedComponents[channel]);

						if((double)decodedComponents[channel] > 1000.0)
							++hardwareGrossOvershoot;

						if((double)sourceComponents[channel] > hardwareMaxSourceChannel)
						{
							hardwareMaxSourceChannel = sourceComponents[channel];
							hardwareDecodedAtMax = decodedComponents[channel];
						}
					}
				}
			}

			const double hardwareMse = hardwareError / (double)hardwareSamples;
			const double hardwarePsnr = (hardwareMse <= 0.0) ? 99.0 : 10.0 * std::log10(peak * peak / hardwareMse);
			B3D_LOG(Info, LogPixelUtility, "GPU compression BC6H: HW-decoded PSNR = {0} dB (peak {1}); brightest src {2} -> HW-decoded {3}; maxDecoded {4}; grossOvershoot(>1000) {5}/{6}",
				hardwarePsnr, peak, hardwareMaxSourceChannel, hardwareDecodedAtMax, hardwareMaxDecoded, hardwareGrossOvershoot, hardwareSamples);

			// A correct CPU reference decoder must agree with the real GPU decoder to within decode rounding. A large gap
			// means the CPU decode model - shared by the encoder's cost function - has drifted from the spec/hardware, so
			// any CPU-measured PSNR is an illusion. This is the regression guard for the decoder-divergence class of bug
			// (e.g. a per-mode bit-order error); the two decoders agree to <0.01 dB when the model is correct.
			B3D_TEST_ASSERT(std::abs(hardwarePsnr - psnr) < 2.0)

			// Localize any CPU-vs-hardware divergence to a specific BC6H mode: bucket large per-texel divergences by the
			// block's mode prefix (the 2- or 5-bit lead). The mode(s) that light up are where the CPU decode model departs
			// from the spec/hardware.
			u64 divergeByLead[32] = {}, blocksByLead[32] = {};
			double maxDivergeByLead[32] = {};

			for(u32 blockY = 0; blockY < blocksY; ++blockY)
			{
				for(u32 blockX = 0; blockX < blocksX; ++blockX)
				{
					const u8* block = blocks + ((u64)blockY * blocksX + blockX) * 16;
					const u32 lead = (block[0] & 0x02) ? (u32)(block[0] & 0x1F) : (u32)(block[0] & 0x01);

					float decodedBlockPixels[16][3];
					DecodeBC6H_UF16(block, decodedBlockPixels);

					blocksByLead[lead & 31]++;
					for(u32 i = 0; i < 16; ++i)
					{
						const u32 pixelX = blockX * 4 + (i % 4);
						const u32 pixelY = blockY * 4 + (i / 4);
						const Color decodedPixel = hardwareDecodedPixels->GetColorAt(pixelX, pixelY);
						const float decodedPixelComponents[3] = { decodedPixel.R, decodedPixel.G, decodedPixel.B };
						for(i32 ch = 0; ch < 3; ++ch)
						{
							const double diff = std::abs((double)decodedPixelComponents[ch] - (double)decodedBlockPixels[i][ch]);
							if(diff > 100.0)
							{
								divergeByLead[lead & 31]++;
								maxDivergeByLead[lead & 31] = std::max(maxDivergeByLead[lead & 31], diff);
							}
						}
					}
				}
			}

			for(u32 l = 0; l < 32; ++l)
			{
				if(divergeByLead[l] > 0)
				{
					B3D_LOG(Info, LogPixelUtility, "GPU compression BC6H: mode-lead 0x{0} -> {1} CPU-vs-HW divergences (>100; max {2}) across {3} blocks of this lead",
						l, divergeByLead[l], maxDivergeByLead[l], blocksByLead[l]);
				}
			}
		}
		else
			B3D_LOG(Warning, LogPixelUtility, "GPU compression BC6H: hardware decode failed (DecodeToFloatOnGpu returned null)");
	}

	if(gDumpCompressedImages)
	{
		WriteSideBySideEXR("BC6H", width, height, sourceForDisplay, decodedForDisplay);
		WriteSideBySideTonemappedPNG("BC6H", width, height, sourceForDisplay, decodedForDisplay);

		DumpRawBuffer("compress_BC6H.bin", blocks, (size_t)((u64)blocksX * blocksY * 16));
		B3D_LOG(Info, LogPixelUtility, "Wrote raw BC6H block buffer 'compress_BC6H.bin' ({0} blocks)", (u64)blocksX * blocksY);
	}

	// A working one-region BC6H encoder on a smooth gradient is far above 30 dB; real HDR content varies more, so the
	// file path only enforces a sanity floor (random/garbage blocks land ~8-10 dB) and relies on the logged number.
	B3D_TEST_ASSERT(psnr > (fromFile ? 15.0 : 30.0))
}

void ImporterTestSuite::TestGpuCompress_Perf()
{
	// Large-texture throughput / memory check. Runs only when --test.perfImage is set to an image path (e.g. the
	// 4096x4096 Cerberus_A.tga), so the suite stays green on machines without the large source asset. Measures the full
	// import-style round trip (CPU->GPU upload + compute dispatch(es) + GPU->CPU readback) on a warm pipeline.
	const Path perfImage = GetImagePathParameter("test.perfImage");
	if(perfImage.IsEmpty())
		return;

	const TShared<GpuDevice> device = GetApplication().GetPrimaryGpuDevice();
	if(device == nullptr || device->GetCapabilities().BackendName == "Null")
		return;

	TShared<TextureImportOptions> options = TextureImportOptions::Create();
	HTexture texture = GetImporter().Import<Texture>(perfImage, options);
	B3D_TEST_ASSERT(texture != nullptr)
	B3D_TEST_ASSERT(texture.IsLoaded())

	TAsyncOp<TShared<PixelData>> readOp = texture->ReadData(0, 0);
	readOp.BlockUntilComplete();
	TShared<PixelData> source = readOp.GetReturnValue();
	B3D_TEST_ASSERT(source != nullptr)

	const u32 width = source->GetWidth();
	const u32 height = source->GetHeight();
	const double megapixels = (double)width * (double)height / 1.0e6;
	B3D_LOG(Info, LogPixelUtility, "GPU compress perf: source {0}x{1} ({2} Mpix) from '{3}'", width, height, megapixels, perfImage.ToString());

	struct Case { PixelFormat Format; const char* Name; };
	const Case cases[] = {
		{ PF_BC1, "BC1" },
		{ PF_BC3, "BC3" },
		{ PF_BC4, "BC4" },
		{ PF_BC5, "BC5" },
		{ PF_BC7, "BC7" },
	};

	const u32 kIterationCount = 3;
	const Vector<String> selectedFormats = StringUtility::Split(CommandLine::GetParameterValue("test.perfFormats"), ",");

	for(const Case& testCase : cases)
	{
		if(!selectedFormats.empty() && std::find(selectedFormats.begin(), selectedFormats.end(), testCase.Name) == selectedFormats.end())
			continue;

		TShared<PixelData> compressed = PixelData::Create(width, height, 1, testCase.Format);
		CompressionOptions compressionOptions;
		compressionOptions.Format = testCase.Format;

		// Warm-up: the first call pays the one-time pipeline compile per FORMAT variation; excluded from timing.
		TAsyncOp<TShared<PixelData>> warmOp = GpuTextureCompressor::Compress(source, compressed, compressionOptions);
		warmOp.BlockUntilComplete();

		const bool warmOk = warmOp.GetReturnValue() != nullptr;
		B3D_TEST_ASSERT(warmOk)

		double bestMs = 1.0e30;
		double sumMs = 0.0;
		Timer timer;
		for(u32 iteration = 0; iteration < kIterationCount; ++iteration)
		{
			timer.Reset();
			TAsyncOp<TShared<PixelData>> compressOp = GpuTextureCompressor::Compress(source, compressed, compressionOptions);
			compressOp.BlockUntilComplete(); // measure the full round-trip (dispatch + async read-back)

			const bool ok = compressOp.GetReturnValue() != nullptr;
			const double ms = timer.GetMicroseconds() / 1000.0;
			B3D_TEST_ASSERT(ok)

			if(ms < bestMs)
				bestMs = ms;

			sumMs += ms;
		}

		const double meanMs = sumMs / (double)kIterationCount;
		const double throughput = bestMs > 0.0 ? megapixels / (bestMs / 1000.0) : 0.0;
		B3D_LOG(Info, LogPixelUtility, "GPU compress perf {0}: best {1} ms, mean {2} ms, {3} Mpix/s (warm, full round-trip)",
			testCase.Name, bestMs, meanMs, throughput);

		// Quality of the encoder on this image, comparable to an external per-format PSNR.
		const double psnr = ComputeCompressedPsnr(testCase.Format, *source, *compressed, width, height);
		B3D_LOG(Info, LogPixelUtility, "GPU compress perf {0}: PSNR = {1} dB", testCase.Name, psnr);

		// Optional visual check: a [source | decoded] PNG written to the working directory (heavy at 4K, off by default).
		if(gDumpCompressedImages)
		{
			Vector<u8> sourceForDisplay, decodedForDisplay;
			BuildCompareSurfaces(testCase.Format, *source, *compressed, width, height, sourceForDisplay, decodedForDisplay);
			WriteSideBySidePNG(testCase.Name, width, height, sourceForDisplay, decodedForDisplay);
		}
	}
}

void ImporterTestSuite::TestGpuMipmaps_BoxFilter()
{
	// GPU mip generation needs a real backend; skip on a headless / Null backend.
	const TShared<GpuDevice> device = GetApplication().GetPrimaryGpuDevice();
	if(device == nullptr || device->GetCapabilities().BackendName == "Null")
		return;

	// Build a deterministic 4x4 RGBA8 source so the expected box averages are known.
	const u32 size = 4;
	TShared<PixelData> source = PixelData::Create(size, size, 1, PF_RGBA8);
	for(u32 y = 0; y < size; ++y)
	{
		for(u32 x = 0; x < size; ++x)
		{
			Color color;
			color.R = (float)((x * 37 + y * 11) % 256) / 255.0f;
			color.G = (float)((x * 17 + y * 53) % 256) / 255.0f;
			color.B = (float)((x * 7 + y * 101) % 256) / 255.0f;
			color.A = (float)((x * 23 + y * 5) % 256) / 255.0f;

			source->SetColorAt(color, x, y);
		}
	}

	MipMapGenOptions options; // Box filter, linear (no sRGB), no normalization.

	TAsyncOp<Vector<TShared<PixelData>>> mipmapOp = GpuGenerateMipmap::Generate(source, options);
	mipmapOp.BlockUntilComplete();

	Vector<TShared<PixelData>> mips = mipmapOp.GetReturnValue();

	const bool mipsOk = !mips.empty();
	B3D_TEST_ASSERT(mipsOk)

	// 4x4 produces a full chain: 4x4, 2x2, 1x1.
	B3D_TEST_ASSERT(mips.size() == 3)
	B3D_TEST_ASSERT(mips[0]->GetWidth() == 4 && mips[0]->GetHeight() == 4)
	B3D_TEST_ASSERT(mips[1]->GetWidth() == 2 && mips[1]->GetHeight() == 2)
	B3D_TEST_ASSERT(mips[2]->GetWidth() == 1 && mips[2]->GetHeight() == 1)

	// 8-bit round-trip plus a single average leaves at most ~1.5/255 of error per channel.
	const float tolerance = 3.0f / 255.0f;

	// Mip 0 is the unfiltered source.
	for(u32 y = 0; y < size; ++y)
	{
		for(u32 x = 0; x < size; ++x)
		{
			const Color sourcePixel = source->GetColorAt(x, y);
			const Color mipPixel = mips[0]->GetColorAt(x, y);

			B3D_TEST_ASSERT(std::fabs(sourcePixel.R - mipPixel.R) < tolerance)
			B3D_TEST_ASSERT(std::fabs(sourcePixel.G - mipPixel.G) < tolerance)
			B3D_TEST_ASSERT(std::fabs(sourcePixel.B - mipPixel.B) < tolerance)
			B3D_TEST_ASSERT(std::fabs(sourcePixel.A - mipPixel.A) < tolerance)
		}
	}

	// Mip 1: each texel is the box average of the corresponding 2x2 source block.
	for(u32 y = 0; y < 2; ++y)
	{
		for(u32 x = 0; x < 2; ++x)
		{
			float red = 0, green = 0, blue = 0, alpha = 0;
			for(u32 dy = 0; dy < 2; ++dy)
			{
				for(u32 dx = 0; dx < 2; ++dx)
				{
					const Color sourcePixel = source->GetColorAt(x * 2 + dx, y * 2 + dy);
					red += sourcePixel.R;
					green += sourcePixel.G;
					blue += sourcePixel.B;
					alpha += sourcePixel.A;
				}
			}

			red *= 0.25f;
			green *= 0.25f;
			blue *= 0.25f;
			alpha *= 0.25f;

			const Color mipPixel = mips[1]->GetColorAt(x, y);
			B3D_TEST_ASSERT(std::fabs(red - mipPixel.R) < tolerance)
			B3D_TEST_ASSERT(std::fabs(green - mipPixel.G) < tolerance)
			B3D_TEST_ASSERT(std::fabs(blue - mipPixel.B) < tolerance)
			B3D_TEST_ASSERT(std::fabs(alpha - mipPixel.A) < tolerance)
		}
	}

	// Mip 2: the average of all 16 source texels.
	{
		float red = 0, green = 0, blue = 0, alpha = 0;
		for(u32 y = 0; y < size; ++y)
		{
			for(u32 x = 0; x < size; ++x)
			{
				const Color sourcePixel = source->GetColorAt(x, y);
				red += sourcePixel.R;
				green += sourcePixel.G;
				blue += sourcePixel.B;
				alpha += sourcePixel.A;
			}
		}

		const float inverse = 1.0f / 16.0f;
		red *= inverse;
		green *= inverse;
		blue *= inverse;
		alpha *= inverse;

		const Color mipPixel = mips[2]->GetColorAt(0, 0);
		B3D_TEST_ASSERT(std::fabs(red - mipPixel.R) < tolerance)
		B3D_TEST_ASSERT(std::fabs(green - mipPixel.G) < tolerance)
		B3D_TEST_ASSERT(std::fabs(blue - mipPixel.B) < tolerance)
		B3D_TEST_ASSERT(std::fabs(alpha - mipPixel.A) < tolerance)
	}
}

void ImporterTestSuite::TestOggImport_Default()
{
	TShared<AudioClipImportOptions> options = AudioClipImportOptions::Create();
	options->Is3D = false;

	HAudioClip clip = GetImporter().Import<AudioClip>(mOggPath, options);
	B3D_TEST_ASSERT(clip != nullptr)
	B3D_TEST_ASSERT(clip.IsLoaded())

	B3D_TEST_ASSERT(clip->GetFormat() == AudioFormat::PCM)
	B3D_TEST_ASSERT(clip->GetReadMode() == AudioReadMode::LoadDecompressed)
	B3D_TEST_ASSERT(clip->GetFrequency() > 0)
	B3D_TEST_ASSERT(clip->GetChannelCount() >= 1 && clip->GetChannelCount() <= 2)
	B3D_TEST_ASSERT(clip->GetBitDepth() == 16)
	B3D_TEST_ASSERT(clip->GetSampleCount() > 0)
	B3D_TEST_ASSERT(clip->GetLength() > 0.0f)
}

void ImporterTestSuite::TestOggImport_KeepCompressed()
{
	TShared<AudioClipImportOptions> options = AudioClipImportOptions::Create();
	options->Is3D = false;
	options->Format = AudioFormat::VORBIS;
	options->ReadMode = AudioReadMode::LoadCompressed;

	HAudioClip clip = GetImporter().Import<AudioClip>(mOggPath, options);
	B3D_TEST_ASSERT(clip != nullptr)
	B3D_TEST_ASSERT(clip.IsLoaded())

	B3D_TEST_ASSERT(clip->GetFormat() == AudioFormat::VORBIS)
	B3D_TEST_ASSERT(clip->GetReadMode() == AudioReadMode::LoadCompressed)
	B3D_TEST_ASSERT(clip->GetFrequency() > 0)
	B3D_TEST_ASSERT(clip->GetChannelCount() >= 1 && clip->GetChannelCount() <= 2)
	B3D_TEST_ASSERT(clip->GetSampleCount() > 0)
	B3D_TEST_ASSERT(clip->GetLength() > 0.0f)
}

void ImporterTestSuite::TestFlacImport_Default()
{
	TShared<AudioClipImportOptions> options = AudioClipImportOptions::Create();
	options->Is3D = false;

	HAudioClip clip = GetImporter().Import<AudioClip>(mFlacPath, options);
	B3D_TEST_ASSERT(clip != nullptr)
	B3D_TEST_ASSERT(clip.IsLoaded())

	// Fixture metadata: stereo, 44.1 kHz, 16-bit, 16870 frames.
	B3D_TEST_ASSERT(clip->GetFormat() == AudioFormat::PCM)
	B3D_TEST_ASSERT(clip->GetFrequency() == 44100)
	B3D_TEST_ASSERT(clip->GetChannelCount() == 2)
	B3D_TEST_ASSERT(clip->GetBitDepth() == 16)
	B3D_TEST_ASSERT(clip->GetSampleCount() > 0)
	B3D_TEST_ASSERT(clip->GetLength() > 0.0f)
}

void ImporterTestSuite::TestAudioClipSerialization()
{
	TShared<AudioClipImportOptions> options = AudioClipImportOptions::Create();
	options->Is3D = false;

	HAudioClip clip = GetImporter().Import<AudioClip>(mOggPath, options);
	B3D_TEST_ASSERT(clip != nullptr)
	if(clip == nullptr)
		return;

	BinarySerializer serializer;
	const TShared<MemoryDataStream> encodedStream = B3DMakeShared<MemoryDataStream>();
	serializer.Encode(clip.Get(), encodedStream);

	// A decoded clip that keeps its source data holds the samples it was given, so encoding it again must yield the same bytes
	const auto fnTestDecode = [this, &serializer, &encodedStream](const TShared<DataStream>& sourceStream)
	{
		sourceStream->Seek(0);

		RTTIOperationContext decodeContext;
		decodeContext.Flags = SerializationFlag::KeepResourceSourceData;

		const TShared<AudioClip> decodedClip = B3DRTTICast<AudioClip>(serializer.Decode(sourceStream, (u32)sourceStream->Size(), decodeContext));
		B3D_TEST_ASSERT(decodedClip != nullptr)
		if(decodedClip == nullptr)
			return;

		const TShared<MemoryDataStream> reencodedStream = B3DMakeShared<MemoryDataStream>();
		serializer.Encode(decodedClip.get(), reencodedStream);

		B3D_TEST_ASSERT(reencodedStream->Size() == encodedStream->Size())
		if(reencodedStream->Size() == encodedStream->Size())
			B3D_TEST_ASSERT(memcmp(reencodedStream->Data(), encodedStream->Data(), encodedStream->Size()) == 0)
	};

	fnTestDecode(encodedStream);

	const Path path = FileSystem::GetTemporaryFolderPath() + "b3d-audio-clip-serialization-test";
	{
		const TShared<DataStream> fileWriter = FileSystem::CreateAndOpenFile(path);
		fileWriter->Write(encodedStream->Data(), encodedStream->Size());
		fileWriter->Close();

		const TShared<DataStream> fileReader = FileSystem::OpenFile(path);
		fnTestDecode(fileReader);
	}

	FileSystem::Remove(path);
}

static HAudioClip ImportTestClip(const Path& path, AudioReadMode readMode, AudioFormat format)
{
	TShared<AudioClipImportOptions> options = AudioClipImportOptions::Create();
	options->Is3D = false;
	options->ReadMode = readMode;
	options->Format = format;

	return GetImporter().Import<AudioClip>(path, options);
}

void ImporterTestSuite::TestAudioClipOverwriteWhileStreaming()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-audio-clip-overwrite-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const String name = "clip";
	const Path packagePath = Path::Combine(folder, name + Package::kPackageExtension);
	const Path resourcePath(packagePath.ToString() + "/" + name);
	const ResourceSaveOptions saveOptions(true, false);
	const ResourceLoadOptions loadOptions(false);

	{
		const HAudioClip importedClip = ImportTestClip(mFlacPath, AudioReadMode::Stream, AudioFormat::PCM);
		B3D_TEST_ASSERT(importedClip != nullptr)
		if(importedClip == nullptr)
			return;

		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(importedClip, folder, name, saveOptions))
	}

	GetResources().UnloadAllUnused();

	// A streaming clip in an uncompressed package keeps reading from the package file
	HAudioClip streamingClip = GetResources().Load<AudioClip>(resourcePath, loadOptions);
	B3D_TEST_ASSERT(streamingClip != nullptr && streamingClip.IsLoaded(false))
	if(streamingClip == nullptr || !streamingClip.IsLoaded(false))
		return;

	B3D_TEST_ASSERT(!CanOpenForWriting(packagePath))

	const u64 streamingPackageSize = FileSystem::GetFileSize(packagePath);

	// Saving over the package makes the clip let go of the file, and replaces the package
	HAudioClip replacementClip = ImportTestClip(mFlacPath, AudioReadMode::LoadCompressed, AudioFormat::VORBIS);
	B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(replacementClip, folder, name, saveOptions))
	B3D_TEST_ASSERT(FileSystem::GetFileSize(packagePath) < streamingPackageSize)
	B3D_TEST_ASSERT(CanOpenForWriting(packagePath))
	B3D_TEST_ASSERT(streamingClip.IsLoaded(false))

	const UUID replacementClipId = replacementClip.GetId();
	replacementClip = nullptr;
	GetResources().UnloadAllUnused();

	HAudioClip loadedReplacementClip = GetResources().Load<AudioClip>(resourcePath, loadOptions);
	B3D_TEST_ASSERT(loadedReplacementClip != nullptr && loadedReplacementClip.IsLoaded(false))
	if(loadedReplacementClip == nullptr || !loadedReplacementClip.IsLoaded(false))
		return;

	B3D_TEST_ASSERT(loadedReplacementClip.GetId() == replacementClipId)
	B3D_TEST_ASSERT(loadedReplacementClip->GetFormat() == AudioFormat::VORBIS)

	// A stream the package manager doesn't know about fails the save, and leaves the existing package usable
	const u64 replacementPackageSize = FileSystem::GetFileSize(packagePath);
	const HAudioClip unsavableClip = ImportTestClip(mFlacPath, AudioReadMode::LoadCompressed, AudioFormat::VORBIS);
	{
		const TShared<DataStream> unknownReader = FileSystem::OpenFile(packagePath);

		LoggingScope logScope(*this);
		logScope.IgnoreError("in use");
		logScope.IgnoreError("Sharing violation");
		logScope.ExpectError("Cannot save package");

		B3D_TEST_ASSERT(!GetResources().SaveAsSinglePackage(unsavableClip, folder, name, saveOptions))
	}

	B3D_TEST_ASSERT(FileSystem::GetFileSize(packagePath) == replacementPackageSize)

#if B3D_PLATFORM == B3D_PLATFORM_WIN32 // Errors logged when the folder cannot be created differ between platforms
	// A failed save of a package that didn't exist before must not leave the package registered
	const Path fileInsteadOfFolder = folder + "not-a-folder";
	FileSystem::CreateAndOpenFile(fileInsteadOfFolder)->Close();

	const Path unreachableFolder = folder + "not-a-folder/";
	{
		LoggingScope logScope(*this);
		logScope.IgnoreError("Invalid path");
		logScope.IgnoreError("not found");
		logScope.IgnoreError("Failed to open file");
		logScope.IgnoreWarning("Failed to open file");
		logScope.ExpectError("Cannot save package");

		B3D_TEST_ASSERT(!GetResources().SaveAsSinglePackage(unsavableClip, unreachableFolder, name, saveOptions))
	}

	TUnique<PackageReadLock> unreachablePackageLock;
	const AcquirePackageLockResult unreachablePackageLockResult = GetPackageManager().AcquireReadLock(Path::Combine(unreachableFolder, name + Package::kPackageExtension), AcquirePackageReadLockOptions(false, false), unreachablePackageLock);
	B3D_TEST_ASSERT(unreachablePackageLockResult == AcquirePackageLockResult::NotAcquiredPackageNotFound)
#endif

	streamingClip = nullptr;
	loadedReplacementClip = nullptr;
	GetResources().UnloadAllUnused();
	GetPackageManager().UnloadPackage(packagePath);
}

/** Returns the audio data the provided clip would get saved with. Empty if the clip can no longer reach its data. */
static Vector<u8> ReadClipData(AudioClip& clip)
{
	RTTIType* const rtti = AudioClip::GetRttiStatic();
	auto* const dataField = static_cast<RTTIDataBlockFieldBase*>(rtti->FindField("mData"));

	const RTTIDataBlock dataBlock = dataField->GetValue(rtti, &clip);
	if(dataBlock.Stream == nullptr)
		return {};

	Vector<u8> data(dataBlock.ByteCount);
	dataBlock.Stream->Read(data.data(), dataBlock.ByteCount);

	return data;
}

/** Audio clip import settings covering each way a clip can hold on to its data after being loaded. */
struct AudioClipPackageTestCase
{
	constexpr AudioClipPackageTestCase(AudioReadMode readMode, AudioFormat format)
		: ReadMode(readMode), Format(format)
	{ }

	AudioReadMode ReadMode;
	AudioFormat Format;
};

static constexpr AudioClipPackageTestCase kAudioClipPackageTestCases[] =
{
	AudioClipPackageTestCase(AudioReadMode::LoadDecompressed, AudioFormat::PCM),
	AudioClipPackageTestCase(AudioReadMode::LoadCompressed, AudioFormat::PCM),
	AudioClipPackageTestCase(AudioReadMode::LoadCompressed, AudioFormat::VORBIS),
	AudioClipPackageTestCase(AudioReadMode::Stream, AudioFormat::PCM),
	AudioClipPackageTestCase(AudioReadMode::Stream, AudioFormat::VORBIS)
};

/** Returns true if a clip with the provided settings doesn't keep its data in any form after it is loaded. */
static bool DropsDataOnLoad(const AudioClipPackageTestCase& testCase)
{
	return testCase.ReadMode == AudioReadMode::LoadDecompressed || (testCase.ReadMode == AudioReadMode::LoadCompressed && testCase.Format == AudioFormat::PCM);
}

void ImporterTestSuite::TestAudioClipResaveFromPackage()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-audio-clip-resave-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const String name = "clip";
	const Path packagePath = Path::Combine(folder, name + Package::kPackageExtension);
	const Path outputPackagePath = Path::Combine(folder, String("output") + Package::kPackageExtension);
	const Path resourcePath(packagePath.ToString() + "/" + name);
	const ResourceSaveOptions saveOptions(true, true);
	const ResourceLoadOptions loadOptions(false);

	for(const AudioClipPackageTestCase& testCase : kAudioClipPackageTestCases)
	{
		Vector<u8> expectedData;
		{
			const HAudioClip importedClip = ImportTestClip(mFlacPath, testCase.ReadMode, testCase.Format);
			B3D_TEST_ASSERT(importedClip != nullptr)
			if(importedClip == nullptr)
				return;

			expectedData = ReadClipData(*importedClip);
			B3D_TEST_ASSERT(!expectedData.empty())
			B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(importedClip, folder, name, saveOptions))
		}

		GetResources().UnloadAllUnused();

		HAudioClip loadedClip = GetResources().Load<AudioClip>(resourcePath, loadOptions);
		B3D_TEST_ASSERT(loadedClip != nullptr && loadedClip.IsLoaded(false))
		if(loadedClip == nullptr || !loadedClip.IsLoaded(false))
			return;

		B3D_TEST_ASSERT(ReadClipData(*loadedClip) == expectedData)

		// Saving into another package leaves the clip reading from the package it was loaded from
		{
			const TShared<Package> outputPackage = Package::Create("output");
			outputPackage->AddResource(Path(name), loadedClip);

			const TShared<DataStream> outputStream = FileSystem::CreateAndOpenFile(outputPackagePath);
			const bool outputSaved = outputPackage->Save(outputStream, SavePackageOptions()).IsSuccessful();
			B3D_TEST_ASSERT(outputStream->Close())

			// A partially written package cannot be read below
			B3D_TEST_ASSERT(outputSaved)
			if(!outputSaved)
				return;
		}

		B3D_TEST_ASSERT(CanOpenForWriting(outputPackagePath))
		B3D_TEST_ASSERT(CanOpenForWriting(packagePath) != (testCase.ReadMode == AudioReadMode::Stream))
		B3D_TEST_ASSERT(ReadClipData(*loadedClip) == expectedData)

		{
			const TShared<Package> outputPackage = Package::Load(outputPackagePath);
			B3D_TEST_ASSERT(outputPackage != nullptr)
			if(outputPackage == nullptr)
				return;

			const TShared<AudioClip> outputClip = std::static_pointer_cast<AudioClip>(outputPackage->DeserializeResource(Path(name)));
			B3D_TEST_ASSERT(outputClip != nullptr)
			if(outputClip != nullptr)
				B3D_TEST_ASSERT(ReadClipData(*outputClip) == expectedData)
		}

		// Other users of the clip's serialized data can reach it as well
		B3D_TEST_ASSERT(B3DRTTIClone(loadedClip.GetShared()) != nullptr)

		// Replacing a different package that happens to contain the same clip doesn't affect the file the clip is reading from
		const String otherName = "other";
		const Path otherPackagePath = Path::Combine(folder, otherName + Package::kPackageExtension);

		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(loadedClip, folder, otherName, saveOptions))
		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(loadedClip, folder, otherName, saveOptions))
		B3D_TEST_ASSERT(CanOpenForWriting(packagePath) != (testCase.ReadMode == AudioReadMode::Stream))
		B3D_TEST_ASSERT(ReadClipData(*loadedClip) == expectedData)

		GetPackageManager().UnloadPackage(otherPackagePath);
		B3D_TEST_ASSERT(FileSystem::Remove(otherPackagePath))
		B3D_TEST_ASSERT(ReadClipData(*loadedClip) == expectedData)

		// Saving over the clip's own package encodes the clip again, so the clip cannot know where its data resides in the new file
		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(loadedClip, folder, name, saveOptions))
		B3D_TEST_ASSERT(loadedClip.IsLoaded(false))

		if(DropsDataOnLoad(testCase))
		{
			const u64 packageSize = FileSystem::GetFileSize(packagePath);
			{
				LoggingScope logScope(*this);
				logScope.ExpectError("Cannot serialize audio clip");
				logScope.IgnoreError("Cannot serialize field");
				logScope.IgnoreError("Cannot save resource");
				logScope.ExpectError("Cannot save package");

				B3D_TEST_ASSERT(!GetResources().SaveAsSinglePackage(loadedClip, folder, name, saveOptions))
			}

			B3D_TEST_ASSERT(FileSystem::GetFileSize(packagePath) == packageSize)

			LoggingScope logScope(*this);
			logScope.IgnoreError("Cannot serialize audio clip");
			logScope.IgnoreError("Cannot serialize field");

			B3D_TEST_ASSERT(B3DRTTIClone(loadedClip.GetShared()) == nullptr)
			SerializedObject::Create(*loadedClip);
		}
		else
		{
			B3D_TEST_ASSERT(ReadClipData(*loadedClip) == expectedData)
			B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(loadedClip, folder, name, saveOptions))
		}

		loadedClip = nullptr;
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packagePath);

		const HAudioClip reloadedClip = GetResources().Load<AudioClip>(resourcePath, loadOptions);
		B3D_TEST_ASSERT(reloadedClip != nullptr && reloadedClip.IsLoaded(false))
		if(reloadedClip != nullptr && reloadedClip.IsLoaded(false))
			B3D_TEST_ASSERT(ReadClipData(*reloadedClip) == expectedData)
	}

	GetResources().UnloadAllUnused();
	GetPackageManager().UnloadPackage(packagePath);
}

void ImporterTestSuite::TestAudioClipCopyToNewPackage()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-audio-clip-copy-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const String sourceName = "source";
	const String destinationName = "destination";
	const Path sourcePackagePath = Path::Combine(folder, sourceName + Package::kPackageExtension);
	const Path destinationPackagePath = Path::Combine(folder, destinationName + Package::kPackageExtension);
	const ResourceSaveOptions saveOptions(true, true);

	for(const AudioClipPackageTestCase& testCase : kAudioClipPackageTestCases)
	{
		Vector<u8> expectedData;
		{
			const HAudioClip importedClip = ImportTestClip(mFlacPath, testCase.ReadMode, testCase.Format);
			B3D_TEST_ASSERT(importedClip != nullptr)
			if(importedClip == nullptr)
				return;

			expectedData = ReadClipData(*importedClip);
			B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(importedClip, folder, sourceName, saveOptions))
		}

		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(sourcePackagePath);

		// Same steps as the project library's copy operation
		const UUID destinationId = UUIDGenerator::GenerateRandom();
		{
			TUnique<PackageReadLock> sourceLock;
			B3D_TEST_ASSERT(GetPackageManager().AcquireReadLock(sourcePackagePath, AcquirePackageReadLockOptions(true), sourceLock) == AcquirePackageLockResult::Acquired)
			if(sourceLock == nullptr)
				return;

			const TShared<Resource> copiedClip = sourceLock->GetPackage()->DeserializeResource(Path(sourceName));
			B3D_TEST_ASSERT(copiedClip != nullptr)
			if(copiedClip == nullptr)
				return;

			copiedClip->SetId(destinationId);

			const TShared<Package> destinationPackage = Package::Create(destinationName);
			destinationPackage->AddResource(Path(destinationName), copiedClip);

			PackageManagerSavePackageOptions packageSaveOptions;
			packageSaveOptions.Overwrite = false;

			B3D_TEST_ASSERT(GetPackageManager().SavePackage(destinationPackage, destinationPackagePath, packageSaveOptions) != nullptr)

			destinationPackage->UnloadAllResources();
		}

		// Nothing keeps reading from the source package, so it can be removed
		GetPackageManager().UnloadPackage(sourcePackagePath);
		B3D_TEST_ASSERT(FileSystem::Remove(sourcePackagePath))

		const HAudioClip destinationClip = GetResources().Load<AudioClip>(Path(destinationPackagePath.ToString() + "/" + destinationName), ResourceLoadOptions(false));
		B3D_TEST_ASSERT(destinationClip != nullptr && destinationClip.IsLoaded(false))
		if(destinationClip != nullptr && destinationClip.IsLoaded(false))
		{
			B3D_TEST_ASSERT(destinationClip.GetId() == destinationId)
			B3D_TEST_ASSERT(ReadClipData(*destinationClip) == expectedData)
		}

		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(destinationPackagePath);
		B3D_TEST_ASSERT(FileSystem::Remove(destinationPackagePath))
	}
}

void ImporterTestSuite::TestAudioClipFollowsPackageFile()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-audio-clip-follow-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("package") + Package::kPackageExtension);
	const Path movedPackagePath = Path::Combine(folder, String("moved") + Package::kPackageExtension);
	const Path clipPath("clip");
	const Path tablePath("table");
	const Path longTablePath(String(4096, 'x'));
	const ResourceLoadOptions loadOptions(false);

	u32 willChangeCount = 0;
	u32 didChangeCount = 0;

	PackageManager& packageManager = GetPackageManager();
	HEvent willChangeConnection = packageManager.OnPackageFileWillChange.Connect([&willChangeCount](const Package&, const Path&) { willChangeCount++; });
	HEvent didChangeConnection = packageManager.OnPackageFileDidChange.Connect([&didChangeCount](const PackageFileChange&) { didChangeCount++; });
	ScopeGuard disconnectEvents([&willChangeConnection, &didChangeConnection]()
	{
		willChangeConnection.Disconnect();
		didChangeConnection.Disconnect();
	});

	for(const AudioClipPackageTestCase& testCase : kAudioClipPackageTestCases)
	{
		const bool readsFromFile = testCase.ReadMode == AudioReadMode::Stream;

		PackageManagerSavePackageOptions saveOptions;
		saveOptions.MetaDataPaddingByteCount = 256;

		Vector<u8> expectedData;
		{
			const HAudioClip importedClip = ImportTestClip(mFlacPath, testCase.ReadMode, testCase.Format);
			B3D_TEST_ASSERT(importedClip != nullptr)
			if(importedClip == nullptr)
				return;

			expectedData = ReadClipData(*importedClip);

			const HStringTable table = StringTable::Create();
			const HResource streamableResource = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(1024, 1) });

			const TShared<Package> package = Package::Create("package");
			package->AddResource(clipPath, importedClip);
			package->AddResource(tablePath, table);
			package->AddResource(Path("streamable"), streamableResource);
			StreamingData::AddToPackages(*package, streamableResource.GetId(), streamableResource->AsInterface<IStreamable>()->CreateStreamingData({}), *package,
				Path("streamable.StreamingData"));

			B3D_TEST_ASSERT(packageManager.SavePackage(package, packagePath, saveOptions) != nullptr)
		}

		GetResources().UnloadAllUnused();
		packageManager.UnloadPackage(packagePath);

		const HAudioClip clip = GetResources().Load<AudioClip>(Path(packagePath.ToString() + "/clip"), loadOptions);
		B3D_TEST_ASSERT(clip != nullptr && clip.IsLoaded(false))
		if(clip == nullptr || !clip.IsLoaded(false))
			return;

		const auto fnTestClip = [this, &clip, &expectedData, readsFromFile](const Path& expectedFilePath)
		{
			B3D_TEST_ASSERT(clip.IsLoaded(false))
			B3D_TEST_ASSERT(ReadClipData(*clip) == expectedData)
			B3D_TEST_ASSERT(CanOpenForWriting(expectedFilePath) != readsFromFile)
		};

		fnTestClip(packagePath);

		const auto fnTestNotifications = [this, &willChangeCount, &didChangeCount](u32 expectedCount)
		{
			B3D_TEST_ASSERT(willChangeCount == expectedCount)
			B3D_TEST_ASSERT(didChangeCount == expectedCount)

			willChangeCount = 0;
			didChangeCount = 0;
		};

		willChangeCount = 0;
		didChangeCount = 0;

		// Meta-data save leaves the data in place
		{
			TUnique<PackageWriteLock> writeLock;
			B3D_TEST_ASSERT(packageManager.AcquireWriteLock(packagePath, AcquirePackageWriteLockOptions(), writeLock) == AcquirePackageLockResult::Acquired)
			if(writeLock == nullptr)
				return;

			writeLock->GetPackage()->SetResourceMetaData(tablePath, B3DMakeShared<UnitTestPackageUserMetaData>("updated"));
			B3D_TEST_ASSERT(packageManager.SavePackageMetaData(*writeLock))
		}

		fnTestNotifications(1);
		fnTestClip(packagePath);

		// Moving the file doesn't move the data within it
		{
			TUnique<PackageWriteLock> writeLock;
			B3D_TEST_ASSERT(packageManager.AcquireWriteLock(packagePath, AcquirePackageWriteLockOptions(), writeLock) == AcquirePackageLockResult::Acquired)
			if(writeLock == nullptr)
				return;

			B3D_TEST_ASSERT(packageManager.ChangePhysicalPackagePath(*writeLock, movedPackagePath))
		}

		fnTestNotifications(1);
		B3D_TEST_ASSERT(!FileSystem::Exists(packagePath))
		fnTestClip(movedPackagePath);

		// A full save with larger meta-data moves the data within the file
		const auto fnCloneWithLongerTablePath = [&packageManager, &movedPackagePath, &tablePath, &longTablePath]() -> TShared<Package>
		{
			TUnique<PackageReadLock> readLock;
			packageManager.AcquireReadLock(movedPackagePath, AcquirePackageReadLockOptions(), readLock);
			if(readLock == nullptr)
				return nullptr;

			const TShared<Package> clonedPackage = readLock->GetPackage()->Clone();
			clonedPackage->SetResourcePath(tablePath, longTablePath, false);

			return clonedPackage;
		};

		saveOptions.CopyLoadStatesOnOverwrite = true;

		// Unless the save fails, in which case nothing changes
		{
			const TShared<Package> clonedPackage = fnCloneWithLongerTablePath();
			B3D_TEST_ASSERT(clonedPackage != nullptr)
			if(clonedPackage == nullptr)
				return;

			const TShared<DataStream> unknownReader = FileSystem::OpenFile(movedPackagePath);

			LoggingScope logScope(*this);
			logScope.IgnoreError("in use");
			logScope.IgnoreError("Sharing violation");
			logScope.ExpectError("Cannot save package");

			B3D_TEST_ASSERT(packageManager.SavePackage(clonedPackage, movedPackagePath, saveOptions) == nullptr)
		}

		fnTestNotifications(1);
		fnTestClip(movedPackagePath);

		{
			const TShared<Package> clonedPackage = fnCloneWithLongerTablePath();
			B3D_TEST_ASSERT(clonedPackage != nullptr)
			if(clonedPackage == nullptr)
				return;

			B3D_TEST_ASSERT(packageManager.SavePackage(clonedPackage, movedPackagePath, saveOptions) != nullptr)
		}

		fnTestNotifications(1);
		fnTestClip(movedPackagePath);

		// Once the package is gone the clip remains usable, but only clips that still hold on to the data can be saved
		packageManager.UnloadPackage(movedPackagePath);
		fnTestNotifications(1);

		B3D_TEST_ASSERT(FileSystem::Remove(movedPackagePath))
		B3D_TEST_ASSERT(clip.IsLoaded(false))

		if(DropsDataOnLoad(testCase))
		{
			LoggingScope logScope(*this);
			logScope.IgnoreError("Cannot serialize audio clip");

			B3D_TEST_ASSERT(ReadClipData(*clip).empty())
		}
		else
			B3D_TEST_ASSERT(ReadClipData(*clip) == expectedData)

		GetResources().UnloadAllUnused();
	}
}

void ImporterTestSuite::TestPackageFailedSaveKeepsState()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-failed-save-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const String clipName = "clip";
	const Path clipPackagePath = Path::Combine(folder, clipName + Package::kPackageExtension);
	const Path packagePath = Path::Combine(folder, String("package") + Package::kPackageExtension);
	const Path tablePath("table");
	const Path clipPath("clip");
	const String tableValue = "value";

	{
		const HAudioClip importedClip = ImportTestClip(mOggPath, AudioReadMode::LoadDecompressed, AudioFormat::PCM);
		B3D_TEST_ASSERT(importedClip != nullptr)
		if(importedClip == nullptr)
			return;

		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(importedClip, folder, clipName, ResourceSaveOptions(true, true)))

		const HStringTable table = StringTable::Create();
		table->SetString("identifier", StringTable::kDefaultLanguage, tableValue);

		const TShared<Package> savedPackage = Package::Create("package");
		savedPackage->AddResource(tablePath, table);

		B3D_TEST_ASSERT(GetPackageManager().SavePackage(savedPackage, packagePath, PackageManagerSavePackageOptions()) != nullptr)
		GetPackageManager().UnloadPackage(packagePath);
	}

	GetResources().UnloadAllUnused();

	HAudioClip clipWithoutSource = GetResources().Load<AudioClip>(Path(clipPackagePath.ToString() + "/" + clipName), ResourceLoadOptions(false));
	B3D_TEST_ASSERT(clipWithoutSource != nullptr && clipWithoutSource.IsLoaded(false))
	if(clipWithoutSource == nullptr || !clipWithoutSource.IsLoaded(false))
		return;

	// Encoding the clip into its own package makes it lose track of its data, so it cannot be saved anymore
	B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(clipWithoutSource, folder, clipName, ResourceSaveOptions(true, false)))

	const TShared<Package> package = Package::Load(packagePath);
	B3D_TEST_ASSERT(package != nullptr)
	if(package == nullptr)
		return;

	package->AddResource(clipPath, clipWithoutSource);

	const TShared<DataStream> saveStream = FileSystem::CreateAndOpenFile(folder + "failed-save");

	// Saving uncompressed would leave the stored table unreadable if its compression type stayed changed
	SavePackageOptions saveOptions;
	saveOptions.CompressResources = false;
	saveOptions.MetaDataPaddingByteCount = 1024;
	{
		LoggingScope logScope(*this);
		logScope.IgnoreError("Cannot serialize audio clip");
		logScope.IgnoreError("Cannot serialize field");
		logScope.ExpectError("Cannot save resource");

		B3D_TEST_ASSERT(!package->Save(saveStream, saveOptions).IsSuccessful())
	}

	saveStream->Close();

	B3D_TEST_ASSERT(package->GetResourceMetaData(tablePath)->CompressionType == CompressionType::Default)

	const TShared<StringTable> loadedTable = std::static_pointer_cast<StringTable>(package->DeserializeResource(tablePath));
	B3D_TEST_ASSERT(loadedTable != nullptr)
	if(loadedTable != nullptr)
		B3D_TEST_ASSERT(loadedTable->GetString("identifier", StringTable::kDefaultLanguage) == tableValue)

	// The persistent cache doesn't add an entry whose package failed to save
	{
		const TShared<PersistentCache> cache = PersistentCache::Create();
		cache->Initialize(folder + "cache/");

		LoggingScope logScope(*this);
		logScope.IgnoreError("Cannot serialize audio clip");
		logScope.IgnoreError("Cannot serialize field");
		logScope.IgnoreError("Cannot save resource");
		logScope.ExpectError("Cannot add entry");

		const bool isEntryAdded = cache->SetEntry(Path("entry"), clipWithoutSource.GetShared());
		B3D_TEST_ASSERT(!isEntryAdded)
		if(!isEntryAdded)
			B3D_TEST_ASSERT(cache->TryGetEntry(Path("entry")) == nullptr)
	}

	clipWithoutSource = nullptr;
	GetResources().UnloadAllUnused();
	GetPackageManager().UnloadPackage(clipPackagePath);

	// Folder entries have no data to save, unlike a resource that is neither loaded nor stored in the package's file
	const Path folderPath("folder");
	{
		const TShared<Package> packageWithFolder = Package::Load(packagePath);
		B3D_TEST_ASSERT(packageWithFolder != nullptr)
		if(packageWithFolder == nullptr)
			return;

		packageWithFolder->AddResource(folderPath, TShared<Resource>());

		const Path savedPath = folder + "with-folder";
		const TShared<DataStream> folderSaveStream = FileSystem::CreateAndOpenFile(savedPath);
		const bool isPackageWithFolderSaved = packageWithFolder->Save(folderSaveStream, SavePackageOptions()).IsSuccessful();
		folderSaveStream->Close();

		B3D_TEST_ASSERT(isPackageWithFolderSaved)
		if(!isPackageWithFolderSaved)
			return;

		const TShared<Package> reloadedPackage = Package::Load(savedPath);
		B3D_TEST_ASSERT(reloadedPackage != nullptr)
		if(reloadedPackage != nullptr)
		{
			const TShared<StringTable> reloadedTable = std::static_pointer_cast<StringTable>(reloadedPackage->DeserializeResource(tablePath));
			B3D_TEST_ASSERT(reloadedTable != nullptr)
			if(reloadedTable != nullptr)
				B3D_TEST_ASSERT(reloadedTable->GetString("identifier", StringTable::kDefaultLanguage) == tableValue)
		}

		B3D_TEST_ASSERT(FileSystem::Remove(packagePath))

		const TShared<DataStream> missingDataStream = FileSystem::CreateAndOpenFile(folder + "missing-data");
		{
			LoggingScope logScope(*this);
			logScope.IgnoreWarning("Failed to open file");
			logScope.ExpectError("Original data for resource cannot be found");

			B3D_TEST_ASSERT(!packageWithFolder->Save(missingDataStream, SavePackageOptions()).IsSuccessful())
		}

		missingDataStream->Close();
	}
}

void ImporterTestSuite::TestPackageSaveReportsCopiedResources()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-save-result-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("package") + Package::kPackageExtension);

	const HStringTable copiedTable = StringTable::Create();
	const HStringTable encodedTable = StringTable::Create();

	const TShared<Package> package = Package::Create("package");
	package->AddResource(Path("copied"), copiedTable);
	package->AddResource(Path("encoded"), encodedTable);

	SavePackageOptions saveOptions;
	saveOptions.CompressResources = false;

	// Nothing can be copied the first time resources are saved
	{
		const TShared<DataStream> stream = FileSystem::CreateAndOpenFile(packagePath);
		const TResult<Vector<PackageResourceChange>> result = package->Save(stream, saveOptions);
		stream->Close();

		B3D_TEST_ASSERT(result.IsSuccessful())
		B3D_TEST_ASSERT(result.Output.empty())
	}

	package->AssociateFileWithPackage(packagePath);
	package->SetResource(encodedTable.GetShared());

	// Only the resource that wasn't encoded again is reported, and the padding is the only thing that moved it
	static constexpr u32 kPaddingByteCount = 1024;
	saveOptions.MetaDataPaddingByteCount = kPaddingByteCount;

	const TShared<DataStream> stream = FileSystem::CreateAndOpenFile(folder + "resaved");
	const TResult<Vector<PackageResourceChange>> result = package->Save(stream, saveOptions);
	stream->Close();

	B3D_TEST_ASSERT(result.IsSuccessful())
	B3D_TEST_ASSERT(result.Output.size() == 1)
	if(result.Output.size() == 1)
	{
		B3D_TEST_ASSERT(result.Output[0].Id == copiedTable.GetId())
		B3D_TEST_ASSERT(result.Output[0].DataOffsetChange == kPaddingByteCount)
	}
}

void ImporterTestSuite::TestPackageMoveReservesDestination()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-move-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path sourcePath = Path::Combine(folder, String("source") + Package::kPackageExtension);
	const Path destinationPath = Path::Combine(folder, String("destination") + Package::kPackageExtension);
	const Path occupiedPath = Path::Combine(folder, String("occupied") + Package::kPackageExtension);

	PackageManager& packageManager = GetPackageManager();

	const TShared<Package> package = Package::Create("package");
	package->AddResource(Path("table"), StringTable::Create());
	B3D_TEST_ASSERT(packageManager.SavePackage(package, sourcePath, PackageManagerSavePackageOptions()) != nullptr)

	// While the file is being moved nobody else can claim the destination
	{
		TUnique<PackageWriteLock> writeLock;
		B3D_TEST_ASSERT(packageManager.AcquireWriteLock(sourcePath, AcquirePackageWriteLockOptions(), writeLock) == AcquirePackageLockResult::Acquired)
		if(writeLock == nullptr)
			return;

		u32 notificationCount = 0;
		HEvent connection = packageManager.OnPackageFileWillChange.Connect([this, &packageManager, &destinationPath, &notificationCount](const Package&, const Path&)
		{
			notificationCount++;

			TUnique<PackageWriteLock> otherWriteLock;
			B3D_TEST_ASSERT(packageManager.AcquireWriteLock(destinationPath, AcquirePackageWriteLockOptions(false, false), otherWriteLock) == AcquirePackageLockResult::NotAcquiredWriteLockHeld)

			TUnique<PackageReadLock> otherReadLock;
			B3D_TEST_ASSERT(packageManager.AcquireReadLock(destinationPath, AcquirePackageReadLockOptions(false, false), otherReadLock) == AcquirePackageLockResult::NotAcquiredWriteLockHeld)
		});

		B3D_TEST_ASSERT(packageManager.ChangePhysicalPackagePath(*writeLock, destinationPath))
		connection.Disconnect();

		B3D_TEST_ASSERT(notificationCount == 1)
	}

	// The package is registered at its new location only
	{
		TUnique<PackageReadLock> readLock;
		B3D_TEST_ASSERT(packageManager.AcquireReadLock(destinationPath, AcquirePackageReadLockOptions(false), readLock) == AcquirePackageLockResult::Acquired)
		B3D_TEST_ASSERT(readLock != nullptr && readLock->GetPackage() == package)

		TUnique<PackageReadLock> sourceReadLock;
		B3D_TEST_ASSERT(packageManager.AcquireReadLock(sourcePath, AcquirePackageReadLockOptions(false), sourceReadLock) == AcquirePackageLockResult::NotAcquiredPackageNotFound)
	}

	// A failed move releases the reserved destination, and leaves the package where it was
	const TShared<DataStream> occupiedFile = FileSystem::CreateAndOpenFile(occupiedPath);
	occupiedFile->Close();
	{
		TUnique<PackageWriteLock> writeLock;
		B3D_TEST_ASSERT(packageManager.AcquireWriteLock(destinationPath, AcquirePackageWriteLockOptions(), writeLock) == AcquirePackageLockResult::Acquired)
		if(writeLock == nullptr)
			return;

		LoggingScope logScope(*this);
		logScope.ExpectWarning("another file already exists");

		B3D_TEST_ASSERT(!packageManager.ChangePhysicalPackagePath(*writeLock, occupiedPath))
	}

	{
		TUnique<PackageReadLock> occupiedReadLock;
		B3D_TEST_ASSERT(packageManager.AcquireReadLock(occupiedPath, AcquirePackageReadLockOptions(false), occupiedReadLock) == AcquirePackageLockResult::NotAcquiredPackageNotFound)

		TUnique<PackageReadLock> readLock;
		B3D_TEST_ASSERT(packageManager.AcquireReadLock(destinationPath, AcquirePackageReadLockOptions(false), readLock) == AcquirePackageLockResult::Acquired)
	}

	packageManager.UnloadPackage(destinationPath);
}

void ImporterTestSuite::TestPackageWriteLockWithResourceDestroy()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-destroy-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const String name = "table";
	const Path packagePath = Path::Combine(folder, name + Package::kPackageExtension);

	{
		const HStringTable table = StringTable::Create();
		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(table, folder, name, ResourceSaveOptions(true, false)))
	}

	GetResources().UnloadAllUnused();

	// Without an internal reference, so that releasing this handle destroys the resource
	HStringTable loadedTable = GetResources().Load<StringTable>(Path(packagePath.ToString() + "/" + name), ResourceLoadOptions(false, true, false));
	B3D_TEST_ASSERT(loadedTable != nullptr && loadedTable.IsLoaded(false))
	if(loadedTable == nullptr || !loadedTable.IsLoaded(false))
		return;

	const UUID tableId = loadedTable.GetId();
	PackageManager& packageManager = GetPackageManager();

	TUnique<PackageWriteLock> writeLock;
	B3D_TEST_ASSERT(packageManager.AcquireWriteLock(packagePath, AcquirePackageWriteLockOptions(), writeLock) == AcquirePackageLockResult::Acquired)
	if(writeLock == nullptr)
		return;

	// Releasing the last handle waits for the write lock, and resources being notified of a file change must not wait for that release
	std::thread destroyThread([&loadedTable]() { loadedTable = nullptr; });
	std::this_thread::sleep_for(std::chrono::milliseconds(100));

	packageManager.SavePackageMetaData(*writeLock);

	writeLock = nullptr;
	destroyThread.join();

	B3D_TEST_ASSERT(!GetResources().IsLoaded(tableId, false))

	packageManager.UnloadPackage(packagePath);
}

void ImporterTestSuite::TestPackageWriteLockWithWaitingWriters()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-waiting-writers-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("package") + Package::kPackageExtension);
	PackageManager& packageManager = GetPackageManager();
	{
		const TShared<Package> package = Package::Create("package");
		package->AddResource(Path("table"), StringTable::Create());
		B3D_TEST_ASSERT(packageManager.SavePackage(package, packagePath, PackageManagerSavePackageOptions()) != nullptr)
	}

	struct WriterState
	{
		std::atomic<u32> AcquiredCount { 0 };
		std::atomic<u32> HolderCount { 0 };
		std::atomic<bool> HeldTogether { false };
		std::atomic<u32> FinishedThreadCount { 0 };
	};

	const TShared<WriterState> state = B3DMakeShared<WriterState>();

	TUnique<PackageReadLock> readLock;
	B3D_TEST_ASSERT(packageManager.AcquireReadLock(packagePath, AcquirePackageReadLockOptions(false), readLock) == AcquirePackageLockResult::Acquired)

	static constexpr u32 kWriterCount = 2;
	Vector<std::thread> writers;
	for(u32 writerIndex = 0; writerIndex < kWriterCount; ++writerIndex)
	{
		writers.emplace_back([packagePath, state]()
		{
			TUnique<PackageWriteLock> writeLock;
			if(GetPackageManager().AcquireWriteLock(packagePath, AcquirePackageWriteLockOptions(), writeLock) == AcquirePackageLockResult::Acquired)
			{
				state->AcquiredCount.fetch_add(1);
				if(state->HolderCount.fetch_add(1) > 0)
					state->HeldTogether.store(true);

				std::this_thread::sleep_for(std::chrono::milliseconds(10));
				state->HolderCount.fetch_sub(1);
			}

			writeLock = nullptr;
			state->FinishedThreadCount.fetch_add(1);
		});
	}

	// Both writers wait for the read lock before it is released
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	readLock = nullptr;

	const bool allFinished = JoinThreadsUnlessHung(writers, state->FinishedThreadCount);
	B3D_TEST_ASSERT(allFinished)
	B3D_TEST_ASSERT(state->AcquiredCount.load() == kWriterCount)
	B3D_TEST_ASSERT(!state->HeldTogether.load())

	// A hung writer would keep the unload waiting too
	if(allFinished)
		packageManager.UnloadPackage(packagePath);
}

void ImporterTestSuite::TestPackageNonBlockingWriteLockGivesUp()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-non-blocking-writer-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("package") + Package::kPackageExtension);
	PackageManager& packageManager = GetPackageManager();
	{
		const TShared<Package> package = Package::Create("package");
		package->AddResource(Path("table"), StringTable::Create());
		B3D_TEST_ASSERT(packageManager.SavePackage(package, packagePath, PackageManagerSavePackageOptions()) != nullptr)
	}

	{
		TUnique<PackageReadLock> readLock;
		B3D_TEST_ASSERT(packageManager.AcquireReadLock(packagePath, AcquirePackageReadLockOptions(false), readLock) == AcquirePackageLockResult::Acquired)

		TUnique<PackageWriteLock> writeLock;
		B3D_TEST_ASSERT(packageManager.AcquireWriteLock(packagePath, AcquirePackageWriteLockOptions(false, false), writeLock) == AcquirePackageLockResult::NotAcquiredReadLockHeld)
		B3D_TEST_ASSERT(writeLock == nullptr)
	}

	// Once the reader is gone, a writer that waits gets the lock
	const TShared<std::atomic<bool>> acquired = B3DMakeShared<std::atomic<bool>>(false);
	const TShared<std::atomic<u32>> finishedThreadCount = B3DMakeShared<std::atomic<u32>>(0);

	Vector<std::thread> writers;
	writers.emplace_back([packagePath, acquired, finishedThreadCount]()
	{
		TUnique<PackageWriteLock> writeLock;
		acquired->store(GetPackageManager().AcquireWriteLock(packagePath, AcquirePackageWriteLockOptions(), writeLock) == AcquirePackageLockResult::Acquired);

		writeLock = nullptr;
		finishedThreadCount->fetch_add(1);
	});

	const bool allFinished = JoinThreadsUnlessHung(writers, *finishedThreadCount);
	B3D_TEST_ASSERT(allFinished)
	B3D_TEST_ASSERT(acquired->load())

	if(allFinished)
		packageManager.UnloadPackage(packagePath);
}

void ImporterTestSuite::TestPackageUnloadWakesWaitingLocks()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-unload-waiters-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("package") + Package::kPackageExtension);
	PackageManager& packageManager = GetPackageManager();

	UUID dependencyId;
	{
		const HResource dependency = UnitTestStreamableResource::Create({});
		dependencyId = dependency.GetId();

		UUID resourceId;
		{
			const HResource resource = UnitTestStreamableResource::Create({});
			resourceId = resource.GetId();
			B3DRTTICast<UnitTestStreamableResource>(resource.GetShared())->Dependency = dependency;

			const TShared<Package> package = Package::Create("package");
			package->AddResource(Path("resource"), resource);
			B3D_TEST_ASSERT(packageManager.SavePackage(package, packagePath, PackageManagerSavePackageOptions()) != nullptr)
		}

		// Loaded without a handle, so only the package references it, and with it the dependency
		TUnique<PackageReadLock> readLock;
		B3D_TEST_ASSERT(packageManager.AcquireReadLock(packagePath, AcquirePackageReadLockOptions(false), readLock) == AcquirePackageLockResult::Acquired)
		B3D_TEST_ASSERT(readLock != nullptr && readLock->GetPackage()->LoadResource(resourceId) != nullptr)
	}

	B3D_TEST_ASSERT(GetResources().IsLoaded(dependencyId))

	const TShared<std::atomic<AcquirePackageLockResult>> readerResult = B3DMakeShared<std::atomic<AcquirePackageLockResult>>(AcquirePackageLockResult::Acquired);
	const TShared<std::atomic<u32>> finishedThreadCount = B3DMakeShared<std::atomic<u32>>(0);
	Vector<std::thread> readers;

	// A reader starts waiting while the unload holds the write lock
	HEvent connection = packageManager.OnPackageFileWillChange.Connect([&readers, packagePath, readerResult, finishedThreadCount](const Package&, const Path&)
	{
		readers.emplace_back([packagePath, readerResult, finishedThreadCount]()
		{
			TUnique<PackageReadLock> readLock;
			readerResult->store(GetPackageManager().AcquireReadLock(packagePath, AcquirePackageReadLockOptions(false), readLock));

			readLock = nullptr;
			finishedThreadCount->fetch_add(1);
		});

		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	});

	packageManager.UnloadPackage(packagePath);
	connection.Disconnect();

	B3D_TEST_ASSERT(readers.size() == 1)
	B3D_TEST_ASSERT(JoinThreadsUnlessHung(readers, *finishedThreadCount))
	B3D_TEST_ASSERT(readerResult->load() == AcquirePackageLockResult::NotAcquiredPackageNotFound)
	B3D_TEST_ASSERT(!GetResources().IsLoaded(dependencyId))
}

void ImporterTestSuite::TestPackageNonBlockingWriteLocksTakeNone()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-non-blocking-writers-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	PackageManager& packageManager = GetPackageManager();
	Vector<Path> packagePaths;
	for(const char* const packageName : { "first", "second" })
	{
		packagePaths.push_back(Path::Combine(folder, String(packageName) + Package::kPackageExtension));

		const TShared<Package> package = Package::Create(packageName);
		package->AddResource(Path("table"), StringTable::Create());
		B3D_TEST_ASSERT(packageManager.SavePackage(package, packagePaths.back(), PackageManagerSavePackageOptions()) != nullptr)
	}

	const auto fnIsFirstPackageFree = [&packageManager, &packagePaths]()
	{
		TUnique<PackageWriteLock> writeLock;
		return packageManager.AcquireWriteLock(packagePaths[0], AcquirePackageWriteLockOptions(false, false), writeLock) == AcquirePackageLockResult::Acquired;
	};

	{
		TUnique<PackageReadLock> readLock;
		B3D_TEST_ASSERT(packageManager.AcquireReadLock(packagePaths[1], AcquirePackageReadLockOptions(false), readLock) == AcquirePackageLockResult::Acquired)

		Vector<TUnique<PackageWriteLock>> writeLocks;
		B3D_TEST_ASSERT(packageManager.AcquireWriteLocks(packagePaths, AcquirePackageWriteLockOptions(false, false), writeLocks) == AcquirePackageLockResult::NotAcquiredReadLockHeld)
		B3D_TEST_ASSERT(writeLocks.empty())
		B3D_TEST_ASSERT(fnIsFirstPackageFree())
	}

	{
		Vector<Path> pathsWithMissingPackage;
		pathsWithMissingPackage.push_back(packagePaths[0]);
		pathsWithMissingPackage.push_back(Path::Combine(folder, String("missing") + Package::kPackageExtension));

		Vector<TUnique<PackageWriteLock>> writeLocks;
		B3D_TEST_ASSERT(packageManager.AcquireWriteLocks(pathsWithMissingPackage, AcquirePackageWriteLockOptions(false, false), writeLocks) == AcquirePackageLockResult::NotAcquiredPackageNotFound)
		B3D_TEST_ASSERT(writeLocks.empty())
		B3D_TEST_ASSERT(fnIsFirstPackageFree())
	}

	// Once nothing holds them, it takes them all
	{
		Vector<TUnique<PackageWriteLock>> writeLocks;
		B3D_TEST_ASSERT(packageManager.AcquireWriteLocks(packagePaths, AcquirePackageWriteLockOptions(false, false), writeLocks) == AcquirePackageLockResult::Acquired)
		B3D_TEST_ASSERT(writeLocks.size() == 2)
		B3D_TEST_ASSERT(!fnIsFirstPackageFree())
	}

	for(const Path& packagePath : packagePaths)
		packageManager.UnloadPackage(packagePath);
}

void ImporterTestSuite::TestSavePackagesAsOneChange()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-save-packages-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path firstPath = Path::Combine(folder, String("first") + Package::kPackageExtension);
	const Path secondPath = Path::Combine(folder, String("second") + Package::kPackageExtension);
	const Path temporaryFolder = folder + "temporary/";

	PackageManager& packageManager = GetPackageManager();
	B3D_TEST_ASSERT(packageManager.SavePackage(CreatePackageWithStringTable("first", "old"), firstPath, PackageManagerSavePackageOptions()) != nullptr)
	B3D_TEST_ASSERT(packageManager.SavePackage(CreatePackageWithStringTable("second", "old"), secondPath, PackageManagerSavePackageOptions()) != nullptr)

	const Vector<u8> oldFirstBytes = ReadFileBytes(firstPath);
	const Vector<u8> oldSecondBytes = ReadFileBytes(secondPath);

	// The first is written to the temporary folder, the second next to its destination
	PackageManagerSavePackageOptions firstSaveOptions;
	firstSaveOptions.TemporaryFolder = temporaryFolder;

	Vector<PackageSaveRequest> requests;
	requests.push_back(PackageSaveRequest(CloneWithChangedStringTable(firstPath, "new"), firstPath, firstSaveOptions));
	requests.push_back(PackageSaveRequest(CloneWithChangedStringTable(secondPath, "new"), secondPath, PackageManagerSavePackageOptions()));

	B3D_TEST_ASSERT(requests[0].PackageToSave != nullptr && requests[1].PackageToSave != nullptr)
	if(requests[0].PackageToSave == nullptr || requests[1].PackageToSave == nullptr)
		return;

	const TShared<std::atomic<u32>> savedPackageCount = B3DMakeShared<std::atomic<u32>>(0);
	const TShared<std::atomic<u32>> finishedThreadCount = B3DMakeShared<std::atomic<u32>>(0);

	Vector<std::thread> savers;
	{
		TUnique<PackageReadLock> readLock;
		B3D_TEST_ASSERT(packageManager.AcquireReadLock(firstPath, AcquirePackageReadLockOptions(false), readLock) == AcquirePackageLockResult::Acquired)

		savers.emplace_back([requests, savedPackageCount, finishedThreadCount]()
		{
			Vector<TUnique<PackageWriteLock>> writeLocks = GetPackageManager().SavePackages(requests);
			savedPackageCount->store((u32)writeLocks.size());

			writeLocks.clear();
			finishedThreadCount->fetch_add(1);
		});

		// While the save waits for the read lock, both packages stay as they were, and their new files wait in temporary files
		std::this_thread::sleep_for(std::chrono::milliseconds(100));

		B3D_TEST_ASSERT(ReadFileBytes(firstPath) == oldFirstBytes)
		B3D_TEST_ASSERT(ReadFileBytes(secondPath) == oldSecondBytes)
		B3D_TEST_ASSERT(CreateFileNameList(temporaryFolder).size() == 1)
		B3D_TEST_ASSERT(CreateFileNameList(folder).size() == 3)
	}

	const bool allFinished = JoinThreadsUnlessHung(savers, *finishedThreadCount);
	B3D_TEST_ASSERT(allFinished)
	if(!allFinished)
		return;

	B3D_TEST_ASSERT(savedPackageCount->load() == 2)
	B3D_TEST_ASSERT(LoadStringTableValue(firstPath) == "new")
	B3D_TEST_ASSERT(LoadStringTableValue(secondPath) == "new")

	// No temporary file or backup is left
	B3D_TEST_ASSERT(CreateFileNameList(temporaryFolder).empty())

	const Vector<String> fileNames = CreateFileNameList(folder);
	B3D_TEST_ASSERT(fileNames.size() == 2)
	if(fileNames.size() == 2)
	{
		B3D_TEST_ASSERT(fileNames[0] == firstPath.GetFilename())
		B3D_TEST_ASSERT(fileNames[1] == secondPath.GetFilename())
	}

	packageManager.UnloadPackage(firstPath);
	packageManager.UnloadPackage(secondPath);
}

void ImporterTestSuite::TestSavePackagesHoldsNoLockWhileWaiting()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-save-packages-waiting-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path assetPath = Path::Combine(folder, String("asset") + Package::kPackageExtension);
	const Path streamingDataPath = Path::Combine(folder, String("streaming-data") + Package::kPackageExtension);

	PackageManager& packageManager = GetPackageManager();
	B3D_TEST_ASSERT(packageManager.SavePackage(CreatePackageWithStringTable("asset", "old"), assetPath, PackageManagerSavePackageOptions()) != nullptr)
	B3D_TEST_ASSERT(packageManager.SavePackage(CreatePackageWithStringTable("streaming-data", "old"), streamingDataPath, PackageManagerSavePackageOptions()) != nullptr)

	// Saved in the order that deadlocks if the save holds the first while it waits for the second
	Vector<PackageSaveRequest> requests;
	requests.push_back(PackageSaveRequest(CloneWithChangedStringTable(streamingDataPath, "new"), streamingDataPath, PackageManagerSavePackageOptions()));
	requests.push_back(PackageSaveRequest(CloneWithChangedStringTable(assetPath, "new"), assetPath, PackageManagerSavePackageOptions()));

	B3D_TEST_ASSERT(requests[0].PackageToSave != nullptr && requests[1].PackageToSave != nullptr)
	if(requests[0].PackageToSave == nullptr || requests[1].PackageToSave == nullptr)
		return;

	const TShared<std::atomic<u32>> savedPackageCount = B3DMakeShared<std::atomic<u32>>(0);
	const TShared<std::atomic<u32>> finishedThreadCount = B3DMakeShared<std::atomic<u32>>(0);

	Vector<std::thread> savers;
	{
		// As a load does: the asset package is held while its StreamingData package is locked
		TUnique<PackageReadLock> assetReadLock;
		B3D_TEST_ASSERT(packageManager.AcquireReadLock(assetPath, AcquirePackageReadLockOptions(false), assetReadLock) == AcquirePackageLockResult::Acquired)

		savers.emplace_back([requests, savedPackageCount, finishedThreadCount]()
		{
			Vector<TUnique<PackageWriteLock>> writeLocks = GetPackageManager().SavePackages(requests);
			savedPackageCount->store((u32)writeLocks.size());

			writeLocks.clear();
			finishedThreadCount->fetch_add(1);
		});

		std::this_thread::sleep_for(std::chrono::milliseconds(100));

		// Without waiting, so that a save holding the lock fails the test instead of hanging it
		TUnique<PackageReadLock> streamingDataReadLock;
		B3D_TEST_ASSERT(packageManager.AcquireReadLock(streamingDataPath, AcquirePackageReadLockOptions(false, false), streamingDataReadLock) == AcquirePackageLockResult::Acquired)
	}

	B3D_TEST_ASSERT(JoinThreadsUnlessHung(savers, *finishedThreadCount))
	B3D_TEST_ASSERT(savedPackageCount->load() == 2)

	if(finishedThreadCount->load() == 1)
	{
		packageManager.UnloadPackage(assetPath);
		packageManager.UnloadPackage(streamingDataPath);
	}
}

void ImporterTestSuite::TestSavePackagesRollsBack()
{
	// Relies on a file that is open being impossible to rename, which other platforms don't enforce
#if B3D_PLATFORM == B3D_PLATFORM_WIN32
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-save-packages-roll-back-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path newPath = Path::Combine(folder, String("new") + Package::kPackageExtension);
	const Path firstPath = Path::Combine(folder, String("first") + Package::kPackageExtension);
	const Path secondPath = Path::Combine(folder, String("second") + Package::kPackageExtension);
	const Path temporaryFolder = folder + "temporary/";

	PackageManager& packageManager = GetPackageManager();
	B3D_TEST_ASSERT(packageManager.SavePackage(CreatePackageWithStringTable("first", "old"), firstPath, PackageManagerSavePackageOptions()) != nullptr)
	B3D_TEST_ASSERT(packageManager.SavePackage(CreatePackageWithStringTable("second", "old"), secondPath, PackageManagerSavePackageOptions()) != nullptr)

	const auto fnGetRegisteredPackage = [&packageManager](const Path& packagePath) -> TShared<Package>
	{
		TUnique<PackageReadLock> readLock;
		packageManager.AcquireReadLock(packagePath, AcquirePackageReadLockOptions(false), readLock);
		return readLock != nullptr ? readLock->GetPackage() : nullptr;
	};

	const TShared<Package> oldFirstPackage = fnGetRegisteredPackage(firstPath);
	const TShared<Package> oldSecondPackage = fnGetRegisteredPackage(secondPath);
	const Vector<u8> oldFirstBytes = ReadFileBytes(firstPath);
	const Vector<u8> oldSecondBytes = ReadFileBytes(secondPath);

	PackageManagerSavePackageOptions firstSaveOptions;
	firstSaveOptions.TemporaryFolder = temporaryFolder;

	Vector<PackageSaveRequest> requests;
	requests.push_back(PackageSaveRequest(CreatePackageWithStringTable("new", "new"), newPath, PackageManagerSavePackageOptions()));
	requests.push_back(PackageSaveRequest(CloneWithChangedStringTable(firstPath, "new"), firstPath, firstSaveOptions));
	requests.push_back(PackageSaveRequest(CloneWithChangedStringTable(secondPath, "new"), secondPath, PackageManagerSavePackageOptions()));

	B3D_TEST_ASSERT(requests[1].PackageToSave != nullptr && requests[2].PackageToSave != nullptr)
	if(requests[1].PackageToSave == nullptr || requests[2].PackageToSave == nullptr)
		return;

	// The new package and the first are put in place before the second can't be, so they have to be removed and put back
	{
		const TShared<DataStream> unknownReader = FileSystem::OpenFile(secondPath);

		LoggingScope logScope(*this);
		logScope.IgnoreError("in use");
		logScope.IgnoreError("Sharing violation");
		logScope.ExpectError("Cannot save package");

		B3D_TEST_ASSERT(packageManager.SavePackages(requests).empty())
		unknownReader->Close();
	}

	B3D_TEST_ASSERT(ReadFileBytes(firstPath) == oldFirstBytes)
	B3D_TEST_ASSERT(ReadFileBytes(secondPath) == oldSecondBytes)
	B3D_TEST_ASSERT(fnGetRegisteredPackage(firstPath) == oldFirstPackage)
	B3D_TEST_ASSERT(fnGetRegisteredPackage(secondPath) == oldSecondPackage)
	B3D_TEST_ASSERT(LoadStringTableValue(firstPath) == "old")
	B3D_TEST_ASSERT(LoadStringTableValue(secondPath) == "old")

	TUnique<PackageReadLock> newPackageReadLock;
	B3D_TEST_ASSERT(packageManager.AcquireReadLock(newPath, AcquirePackageReadLockOptions(false, false), newPackageReadLock) == AcquirePackageLockResult::NotAcquiredPackageNotFound)

	// No new file, temporary file or backup is left
	B3D_TEST_ASSERT(CreateFileNameList(temporaryFolder).empty())
	B3D_TEST_ASSERT(CreateFileNameList(folder).size() == 2)

	packageManager.UnloadPackage(firstPath);
	packageManager.UnloadPackage(secondPath);
#endif
}

void ImporterTestSuite::TestPackagePerResourceCompression()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-compression-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("package") + Package::kPackageExtension);
	const Path uncompressedPackagePath = Path::Combine(folder, String("uncompressed") + Package::kPackageExtension);
	const Path recompressedPackagePath = Path::Combine(folder, String("recompressed") + Package::kPackageExtension);
	const Path tablePath("table");
	const Path clipPath("clip");
	const String tableValue = "value";

	const auto fnTestCompression = [this, &tablePath, &clipPath](const TShared<Package>& package, CompressionType expectedTableCompression)
	{
		B3D_TEST_ASSERT(package->GetResourceMetaData(tablePath)->CompressionType == expectedTableCompression)
		B3D_TEST_ASSERT(package->GetResourceMetaData(clipPath)->CompressionType == CompressionType::Uncompressed)
	};

	{
		const HAudioClip clip = ImportTestClip(mOggPath, AudioReadMode::Stream, AudioFormat::PCM);
		B3D_TEST_ASSERT(clip != nullptr)
		if(clip == nullptr)
			return;

		const HStringTable table = StringTable::Create();
		table->SetString("identifier", StringTable::kDefaultLanguage, tableValue);

		const TShared<Package> package = Package::Create("package");
		package->AddResource(clipPath, clip);
		package->AddResource(tablePath, table);

		B3D_TEST_ASSERT(GetPackageManager().SavePackage(package, packagePath, PackageManagerSavePackageOptions()) != nullptr)
		fnTestCompression(package, CompressionType::Default);
	}

	GetResources().UnloadAllUnused();
	GetPackageManager().UnloadPackage(packagePath);

	// A streaming clip reads from the package file, even though the package is saved with compression
	{
		const HAudioClip streamingClip = GetResources().Load<AudioClip>(Path(packagePath.ToString() + "/clip"), ResourceLoadOptions(false));
		B3D_TEST_ASSERT(streamingClip != nullptr && streamingClip.IsLoaded(false))
		B3D_TEST_ASSERT(!CanOpenForWriting(packagePath))
	}

	GetResources().UnloadAllUnused();
	GetPackageManager().UnloadPackage(packagePath);

	// Resources that aren't loaded must keep to the same rules when they are saved again
	PackageManagerSavePackageOptions uncompressedSaveOptions;
	uncompressedSaveOptions.Compress = false;

	const TShared<Package> uncompressedPackage = Package::Load(packagePath);
	B3D_TEST_ASSERT(uncompressedPackage != nullptr)
	if(uncompressedPackage == nullptr)
		return;

	B3D_TEST_ASSERT(GetPackageManager().SavePackage(uncompressedPackage, uncompressedPackagePath, uncompressedSaveOptions) != nullptr)
	fnTestCompression(uncompressedPackage, CompressionType::Uncompressed);
	GetPackageManager().UnloadPackage(uncompressedPackagePath);

	const TShared<Package> recompressedPackage = Package::Load(uncompressedPackagePath);
	B3D_TEST_ASSERT(recompressedPackage != nullptr)
	if(recompressedPackage == nullptr)
		return;

	B3D_TEST_ASSERT(GetPackageManager().SavePackage(recompressedPackage, recompressedPackagePath, PackageManagerSavePackageOptions()) != nullptr)
	fnTestCompression(recompressedPackage, CompressionType::Default);
	GetPackageManager().UnloadPackage(recompressedPackagePath);

	const TShared<Package> finalPackage = Package::Load(recompressedPackagePath);
	B3D_TEST_ASSERT(finalPackage != nullptr)
	if(finalPackage == nullptr)
		return;

	fnTestCompression(finalPackage, CompressionType::Default);
	B3D_TEST_ASSERT(finalPackage->DeserializeResource(clipPath) != nullptr)

	const TShared<StringTable> loadedTable = std::static_pointer_cast<StringTable>(finalPackage->DeserializeResource(tablePath));
	B3D_TEST_ASSERT(loadedTable != nullptr)
	if(loadedTable != nullptr)
		B3D_TEST_ASSERT(loadedTable->GetString("identifier", StringTable::kDefaultLanguage) == tableValue)
}

void ImporterTestSuite::TestPackageMetaDataOnlySave()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-meta-data-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("package") + Package::kPackageExtension);
	const Path clipPath("clip");
	const Path tablePath("table");
	const String tableValue = "value";
	const String userValue = "updated";

	// Checks the package's file, with @p expectedUserValue as the table's user meta-data (empty if it has none)
	const auto fnTestPackage = [this, &packagePath, &clipPath, &tablePath, &tableValue](const String& expectedUserValue)
	{
		const TShared<Package> package = Package::Load(packagePath);
		B3D_TEST_ASSERT(package != nullptr)
		if(package == nullptr)
			return;

		B3D_TEST_ASSERT(package->GetResourceMetaData(clipPath)->CompressionType == CompressionType::Uncompressed)

		const TShared<const PackageResourceMetaData> tableMetaData = package->GetResourceMetaData(tablePath);
		B3D_TEST_ASSERT(tableMetaData != nullptr)
		if(tableMetaData == nullptr)
			return;

		B3D_TEST_ASSERT(tableMetaData->CompressionType == CompressionType::Default)

		const UnitTestPackageUserMetaData* const userMetaData = tableMetaData->AdditionalMetaData != nullptr ? tableMetaData->AdditionalMetaData->As<UnitTestPackageUserMetaData>() : nullptr;
		B3D_TEST_ASSERT((userMetaData != nullptr ? userMetaData->Value : String()) == expectedUserValue)

		B3D_TEST_ASSERT(package->DeserializeResource(clipPath) != nullptr)

		const TShared<StringTable> loadedTable = std::static_pointer_cast<StringTable>(package->DeserializeResource(tablePath));
		B3D_TEST_ASSERT(loadedTable != nullptr)
		if(loadedTable != nullptr)
			B3D_TEST_ASSERT(loadedTable->GetString("identifier", StringTable::kDefaultLanguage) == tableValue)
	};

	PackageManagerSavePackageOptions saveOptions;
	saveOptions.MetaDataPaddingByteCount = 1024;

	// Updating the meta-data of a package that was just saved
	{
		const HAudioClip clip = ImportTestClip(mOggPath, AudioReadMode::Stream, AudioFormat::PCM);
		B3D_TEST_ASSERT(clip != nullptr)
		if(clip == nullptr)
			return;

		const HStringTable table = StringTable::Create();
		table->SetString("identifier", StringTable::kDefaultLanguage, tableValue);

		const TShared<Package> package = Package::Create("package");
		package->AddResource(clipPath, clip);
		package->AddResource(tablePath, table);

		const TUnique<PackageWriteLock> writeLock = GetPackageManager().SavePackage(package, packagePath, saveOptions);
		B3D_TEST_ASSERT(writeLock != nullptr)
		if(writeLock == nullptr)
			return;

		B3D_TEST_ASSERT(GetPackageManager().SavePackageMetaData(*writeLock))
	}

	GetResources().UnloadAllUnused();
	GetPackageManager().UnloadPackage(packagePath);

	fnTestPackage(String());

	// Updating the meta-data of a package loaded from disk, with a loaded clip reading from its file
	{
		const HAudioClip streamingClip = GetResources().Load<AudioClip>(Path(packagePath.ToString() + "/clip"), ResourceLoadOptions(false));
		B3D_TEST_ASSERT(streamingClip != nullptr && streamingClip.IsLoaded(false))
		B3D_TEST_ASSERT(!CanOpenForWriting(packagePath))

		TUnique<PackageWriteLock> writeLock;
		B3D_TEST_ASSERT(GetPackageManager().AcquireWriteLock(packagePath, AcquirePackageWriteLockOptions(), writeLock) == AcquirePackageLockResult::Acquired)
		if(writeLock == nullptr)
			return;

		writeLock->GetPackage()->SetResourceMetaData(tablePath, B3DMakeShared<UnitTestPackageUserMetaData>(userValue));
		B3D_TEST_ASSERT(GetPackageManager().SavePackageMetaData(*writeLock))
		B3D_TEST_ASSERT(streamingClip.IsLoaded(false))

		// The clip lets go of the file only for the duration of the write
		writeLock = nullptr;
		B3D_TEST_ASSERT(!CanOpenForWriting(packagePath))
	}

	GetResources().UnloadAllUnused();
	GetPackageManager().UnloadPackage(packagePath);

	fnTestPackage(userValue);

	// Meta-data that doesn't fit is not written
	const u64 packageSize = FileSystem::GetFileSize(packagePath);
	{
		B3D_TEST_ASSERT(GetPackageManager().LoadOrGetPackage(packagePath) != nullptr)

		TUnique<PackageWriteLock> writeLock;
		B3D_TEST_ASSERT(GetPackageManager().AcquireWriteLock(packagePath, AcquirePackageWriteLockOptions(), writeLock) == AcquirePackageLockResult::Acquired)
		if(writeLock == nullptr)
			return;

		writeLock->GetPackage()->SetResourceMetaData(tablePath, B3DMakeShared<UnitTestPackageUserMetaData>(String(4096, 'x')));
		B3D_TEST_ASSERT(!GetPackageManager().SavePackageMetaData(*writeLock))
	}

	GetPackageManager().UnloadPackage(packagePath);

	B3D_TEST_ASSERT(FileSystem::GetFileSize(packagePath) == packageSize)
	fnTestPackage(userValue);

	// Adding or removing a resource changes what the resource headers must contain, which only a full save can write. A package
	// tracked by the package manager rejects such changes, so this uses a package that isn't tracked.
	const auto fnTestListChangeRequiresFullSave = [this, &packagePath, &packageSize, &userValue, &fnTestPackage](const std::function<void(Package&)>& fnChangePackage)
	{
		{
			LoggingScope logScope(*this);
			logScope.IgnoreError("never saved");

			const TShared<Package> package = Package::Load(packagePath);
			B3D_TEST_ASSERT(package != nullptr)
			if(package == nullptr)
				return;

			fnChangePackage(*package);

			const TShared<DataStream> stream = FileSystem::OpenFile(packagePath, FileAccessFlag::Read | FileAccessFlag::Write);
			B3D_TEST_ASSERT(stream != nullptr)
			if(stream == nullptr)
				return;

			B3D_TEST_ASSERT(!package->SaveMetaData(stream))
		}

		B3D_TEST_ASSERT(FileSystem::GetFileSize(packagePath) == packageSize)
		fnTestPackage(userValue);
	};

	const HStringTable addedTable = StringTable::Create();
	fnTestListChangeRequiresFullSave([&addedTable](Package& package) { package.AddResource(Path("added"), addedTable); });
	fnTestListChangeRequiresFullSave([&clipPath](Package& package) { package.RemoveResource(clipPath, false); });
}

void ImporterTestSuite::TestPackageWithoutResources()
{
	const TShared<MemoryDataStream> stream = B3DMakeShared<MemoryDataStream>();

	const TShared<Package> package = Package::Create("package");
	B3D_TEST_ASSERT(package->Save(stream, SavePackageOptions()).IsSuccessful())

	stream->Seek(0);

	const TShared<Package> loadedPackage = Package::Load(stream);
	B3D_TEST_ASSERT(loadedPackage != nullptr)
	if(loadedPackage == nullptr)
		return;

	B3D_TEST_ASSERT(loadedPackage->GetPackageId() == package->GetPackageId())
	B3D_TEST_ASSERT(loadedPackage->CreateResourceIdList().empty())
}

void ImporterTestSuite::TestPackageGetResourceByPath()
{
	const Path tablePath("table");
	const HStringTable table = StringTable::Create();

	const TShared<Package> package = Package::Create("package");
	package->AddResource(tablePath, table);

	B3D_TEST_ASSERT(package->GetResource(tablePath) == table.GetShared())

	LoggingScope logScope(*this);
	logScope.ExpectWarning("Failed to get resource");

	B3D_TEST_ASSERT(package->GetResource(Path("missing")) == nullptr)
}

void ImporterTestSuite::TestPackageSetResourceDependencies()
{
	const HTexture texture = GetImporter().Import<Texture>(mImagePath, TextureImportOptions::Create());
	B3D_TEST_ASSERT(texture != nullptr)
	if(texture == nullptr)
		return;

	const Path spritePath("sprite");
	const HSpriteTexture sprite = SpriteTexture::Create(texture);

	const TShared<Package> package = Package::Create("package");
	package->AddResource(spritePath, sprite);
	B3D_TEST_ASSERT(package->GetResourceMetaData(spritePath)->Dependencies.size() == 1)

	package->SetResource(sprite.GetShared(), true);
	package->SetResource(sprite.GetShared(), true);
	B3D_TEST_ASSERT(package->GetResourceMetaData(spritePath)->Dependencies.size() == 1)
}

void ImporterTestSuite::TestPackageRemoveResourceById()
{
	const Path folderPath("folder");
	const Path childPath("folder/child");
	const Path otherPath("other");

	const HStringTable child = StringTable::Create();
	const HStringTable other = StringTable::Create();

	const TShared<Package> package = Package::Create("package");
	package->AddResource(folderPath, TShared<Resource>());
	package->AddResource(childPath, child);
	package->AddResource(otherPath, other);

	package->RemoveResource(package->GetResourceMetaData(folderPath)->Id, true);
	B3D_TEST_ASSERT(!package->Contains(folderPath))
	B3D_TEST_ASSERT(!package->Contains(childPath))
	B3D_TEST_ASSERT(package->Contains(otherPath))

	package->RemoveResource(other.GetId(), false);
	B3D_TEST_ASSERT(!package->Contains(otherPath))
}

void ImporterTestSuite::TestPackageSetResourcePath()
{
	const Path folderPath("folder");
	const Path childPath("folder/child");
	const Path otherPath("other");
	const Path renamedPath("renamed");

	const HStringTable child = StringTable::Create();
	const HStringTable other = StringTable::Create();

	const TShared<Package> package = Package::Create("package");
	package->AddResource(folderPath, TShared<Resource>());
	package->AddResource(childPath, child);
	package->AddResource(otherPath, other);

	// Nothing is at or under the path
	B3D_TEST_ASSERT(!package->SetResourcePath(Path("missing"), renamedPath, false))
	B3D_TEST_ASSERT(!package->SetResourcePath(Path("missing"), renamedPath, true))

	B3D_TEST_ASSERT(package->SetResourcePath(other.GetId(), renamedPath, false))
	B3D_TEST_ASSERT(package->Contains(renamedPath))
	B3D_TEST_ASSERT(!package->Contains(otherPath))

	{
		LoggingScope logScope(*this);
		logScope.ExpectError("Resource at path already exists");

		B3D_TEST_ASSERT(!package->SetResourcePath(other.GetId(), childPath, false))
		B3D_TEST_ASSERT(package->Contains(renamedPath))
	}

	B3D_TEST_ASSERT(package->SetResourcePath(folderPath, Path("moved"), true))
	B3D_TEST_ASSERT(package->Contains(Path("moved/child")))
	B3D_TEST_ASSERT(!package->Contains(childPath))
}

void ImporterTestSuite::TestPackageConcurrentLockOfMissingPackage()
{
	static constexpr u32 kThreadCount = 4;
	static constexpr u32 kAttemptCount = 10; // Reduced to keep the test time low. The hang depends on timing, so use a few thousand when looking for one.

	const Path packagePath = FileSystem::GetTemporaryFolderPath() + ("b3d-missing-package-" + UUIDGenerator::GenerateRandom().ToString() + Package::kPackageExtension);
	const TShared<std::atomic<u32>> finishedThreadCount = B3DMakeShared<std::atomic<u32>>(0);

	Vector<std::thread> threads;
	for(u32 threadIndex = 0; threadIndex < kThreadCount; ++threadIndex)
	{
		threads.emplace_back([packagePath, finishedThreadCount]()
		{
			for(u32 attempt = 0; attempt < kAttemptCount; ++attempt)
			{
				TUnique<PackageReadLock> lock;
				GetPackageManager().AcquireReadLock(packagePath, AcquirePackageReadLockOptions(), lock);
			}

			finishedThreadCount->fetch_add(1);
		});
	}

	// The failure this looks for is a hang, so it cannot simply wait for the threads
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
	while(finishedThreadCount->load() != kThreadCount && std::chrono::steady_clock::now() < deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));

	const bool allFinished = finishedThreadCount->load() == kThreadCount;
	B3D_TEST_ASSERT(allFinished)

	for(std::thread& thread : threads)
	{
		if(allFinished)
			thread.join();
		else
			thread.detach();
	}
}

void ImporterTestSuite::TestPackageManagerReadLockByResourceId()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-lock-by-resource-id-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("package") + Package::kPackageExtension);
	const Path movedPackagePath = Path::Combine(folder, String("moved") + Package::kPackageExtension);
	PackageManager& packageManager = GetPackageManager();

	const TShared<Package> package = Package::Create("package");
	UUID resourceId;
	{
		const HStringTable table = StringTable::Create();
		resourceId = table.GetId();

		package->AddResource(Path("table"), table);
		B3D_TEST_ASSERT(packageManager.SavePackage(package, packagePath, PackageManagerSavePackageOptions()) != nullptr)
	}

	{
		TUnique<PackageReadLock> readLock;
		B3D_TEST_ASSERT(packageManager.AcquireReadLock(UUIDGenerator::GenerateRandom(), AcquirePackageReadLockOptions(), readLock) == AcquirePackageLockResult::NotAcquiredPackageNotFound)
		B3D_TEST_ASSERT(readLock == nullptr)

		B3D_TEST_ASSERT(packageManager.AcquireReadLock(resourceId, AcquirePackageReadLockOptions(), readLock) == AcquirePackageLockResult::Acquired)
		B3D_TEST_ASSERT(readLock != nullptr && readLock->GetPackage() == package)

		TUnique<PackageWriteLock> writeLock;
		B3D_TEST_ASSERT(packageManager.AcquireWriteLock(packagePath, AcquirePackageWriteLockOptions(false, false), writeLock) == AcquirePackageLockResult::NotAcquiredReadLockHeld)
	}

	struct LoaderState
	{
		HResource LoadedHandle;
		std::atomic<u32> FinishedThreadCount { 0 };
	};

	const TShared<LoaderState> state = B3DMakeShared<LoaderState>();
	Vector<std::thread> loaders;
	{
		TUnique<PackageWriteLock> writeLock;
		B3D_TEST_ASSERT(packageManager.AcquireWriteLock(packagePath, AcquirePackageWriteLockOptions(), writeLock) == AcquirePackageLockResult::Acquired)

		TUnique<PackageReadLock> readLock;
		B3D_TEST_ASSERT(packageManager.AcquireReadLock(resourceId, AcquirePackageReadLockOptions(false, false), readLock) == AcquirePackageLockResult::NotAcquiredWriteLockHeld)

		loaders.emplace_back([resourceId, state]()
		{
			state->LoadedHandle = GetResources().Load(resourceId, ResourceLoadOptions(false));
			state->FinishedThreadCount.fetch_add(1);
		});

		// The load waits for the package before it moves
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		B3D_TEST_ASSERT(state->FinishedThreadCount.load() == 0)
		B3D_TEST_ASSERT(writeLock != nullptr && packageManager.ChangePhysicalPackagePath(*writeLock, movedPackagePath))
	}

	const bool allFinished = JoinThreadsUnlessHung(loaders, state->FinishedThreadCount);
	B3D_TEST_ASSERT(allFinished)
	if(!allFinished)
		return;

	B3D_TEST_ASSERT(state->LoadedHandle.IsLoaded(false) && state->LoadedHandle.GetId() == resourceId)
	state->LoadedHandle = nullptr;
	GetResources().UnloadAllUnused();

	packageManager.UnloadPackage(movedPackagePath);

	TUnique<PackageReadLock> readLock;
	B3D_TEST_ASSERT(packageManager.AcquireReadLock(resourceId, AcquirePackageReadLockOptions(), readLock) == AcquirePackageLockResult::NotAcquiredPackageNotFound)
}

void ImporterTestSuite::TestPackageSubresourceParent()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-subresource-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("package") + Package::kPackageExtension);
	const Path parentPath("parent");
	const Path subresourcePath("parent-data");

	const HStringTable parent = StringTable::Create();
	const HStringTable subresource = StringTable::Create();

	const TShared<Package> package = Package::Create("package");
	package->AddResource(parentPath, parent);

	const UUID parentDataVersion = package->GetResourceMetaData(parentPath)->DataVersion;
	package->AddResource(subresourcePath, subresource, parent.GetId(), parentDataVersion);

	B3D_TEST_ASSERT(package->GetResourceMetaData(parentPath)->ParentId.Empty())
	B3D_TEST_ASSERT(package->GetResourceMetaData(parentPath)->ParentDataVersion.Empty())
	B3D_TEST_ASSERT(package->GetResourceMetaData(subresourcePath)->ParentId == parent.GetId())
	B3D_TEST_ASSERT(package->GetResourceMetaData(subresourcePath)->ParentDataVersion == parentDataVersion)

	package->SetResource(subresource.GetShared(), true);
	B3D_TEST_ASSERT(package->GetResourceMetaData(subresourcePath)->ParentId == parent.GetId())
	B3D_TEST_ASSERT(package->GetResourceMetaData(subresourcePath)->ParentDataVersion == parentDataVersion)

	B3D_TEST_ASSERT(GetPackageManager().SavePackage(package, packagePath, PackageManagerSavePackageOptions()) != nullptr)
	GetPackageManager().UnloadPackage(packagePath);

	{
		const TShared<Package> loadedPackage = Package::Load(packagePath);
		B3D_TEST_ASSERT(loadedPackage != nullptr)
		if(loadedPackage == nullptr)
			return;

		B3D_TEST_ASSERT(loadedPackage->GetResourceMetaData(parentPath)->ParentId.Empty())
		B3D_TEST_ASSERT(loadedPackage->GetResourceMetaData(subresourcePath)->ParentId == parent.GetId())
		B3D_TEST_ASSERT(loadedPackage->GetResourceMetaData(subresourcePath)->ParentDataVersion == parentDataVersion)
	}

	// Built-in packages were saved before subresources existed
	const HFont builtinFont = GetBuiltinResources().GetDefaultFont();
	const TShared<const PackageResourceMetaData> builtinMetaData = GetPackageManager().GetResourceMetaData(builtinFont.GetId());
	B3D_TEST_ASSERT(builtinMetaData != nullptr && builtinMetaData->ParentId.Empty())
}

void ImporterTestSuite::TestPackageSubresourceInvalidParent()
{
	const HStringTable parent = StringTable::Create();
	const HStringTable table = StringTable::Create();

	const TShared<Package> package = Package::Create("package");

	LoggingScope logScope(*this);
	logScope.ExpectError("Folders cannot have a parent");
	logScope.ExpectError("A resource cannot be its own parent");
	logScope.ExpectError("A subresource needs both the ID and the data version of its parent");

	const UUID parentDataVersion = UUIDGenerator::GenerateRandom();
	package->AddResource(Path("folder"), TShared<Resource>(), parent.GetId(), parentDataVersion);
	package->AddResource(Path("folder"), TShared<Resource>(), UUID::kEmpty, parentDataVersion);
	package->AddResource(Path("table"), table, table.GetId(), parentDataVersion);
	package->AddResource(Path("table"), table, parent.GetId());
	package->AddResource(Path("table"), table, UUID::kEmpty, parentDataVersion);

	B3D_TEST_ASSERT(package->IsEmpty())
}

void ImporterTestSuite::TestPackageManagerSubresourceLookup()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-subresource-lookup-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path parentPackagePath = Path::Combine(folder, String("parent") + Package::kPackageExtension);
	const Path firstPackagePath = Path::Combine(folder, String("first") + Package::kPackageExtension);
	const Path secondPackagePath = Path::Combine(folder, String("second") + Package::kPackageExtension);
	ScopeGuard unloadPackages([&]()
	{
		GetPackageManager().UnloadPackage(parentPackagePath);
		GetPackageManager().UnloadPackage(firstPackagePath);
		GetPackageManager().UnloadPackage(secondPackagePath);
	});

	PackageManager& packageManager = GetPackageManager();

	const HStringTable parent = StringTable::Create();
	const HStringTable firstSubresource = StringTable::Create();
	const HStringTable secondSubresource = StringTable::Create();
	const HStringTable thirdSubresource = StringTable::Create();

	// Returns the IDs of the subresources of @p parentId, sorted. The package manager must return the entry of each as its registered package holds it.
	const auto fnCreateSortedSubresourceIdList = [this, &packageManager](const UUID& parentId)
	{
		Vector<UUID> ids = packageManager.CreateSubresourceIdList(parentId);
		for(const UUID& id : ids)
		{
			const TShared<const PackageResourceMetaData> metaData = packageManager.GetResourceMetaData(id);
			B3D_TEST_ASSERT(metaData != nullptr && metaData->ParentId == parentId)

			TUnique<PackageReadLock> readLock;
			if(const TOptional<Path> packagePath = packageManager.TryGetPackagePathForResource(id); packagePath.has_value())
				packageManager.AcquireReadLock(*packagePath, AcquirePackageReadLockOptions(false), readLock);

			B3D_TEST_ASSERT(readLock != nullptr && readLock->GetPackage() != nullptr && readLock->GetPackage()->GetResourceMetaData(id) == metaData)
		}

		std::sort(ids.begin(), ids.end());
		return ids;
	};

	const auto fnCreateSortedIdList = [](Vector<UUID> ids)
	{
		std::sort(ids.begin(), ids.end());
		return ids;
	};

	const TShared<Package> parentPackage = Package::Create("parent");
	parentPackage->AddResource(Path("parent"), parent);

	// Subresources are found once their package is registered, whether or not the parent's package is
	const UUID parentDataVersion = parentPackage->GetResourceMetaData(parent.GetId())->DataVersion;
	const TShared<Package> firstPackage = Package::Create("first");
	firstPackage->AddResource(Path("first"), firstSubresource, parent.GetId(), parentDataVersion);
	firstPackage->AddResource(Path("second"), secondSubresource, parent.GetId(), parentDataVersion);
	B3D_TEST_ASSERT(packageManager.SavePackage(firstPackage, firstPackagePath, PackageManagerSavePackageOptions()) != nullptr)

	const TShared<Package> secondPackage = Package::Create("second");
	secondPackage->AddResource(Path("third"), thirdSubresource, parent.GetId(), parentDataVersion);
	B3D_TEST_ASSERT(packageManager.SavePackage(secondPackage, secondPackagePath, PackageManagerSavePackageOptions()) != nullptr)

	B3D_TEST_ASSERT(fnCreateSortedSubresourceIdList(parent.GetId()) == fnCreateSortedIdList({ firstSubresource.GetId(), secondSubresource.GetId(), thirdSubresource.GetId() }))

	B3D_TEST_ASSERT(packageManager.SavePackage(parentPackage, parentPackagePath, PackageManagerSavePackageOptions()) != nullptr)
	B3D_TEST_ASSERT(fnCreateSortedSubresourceIdList(parent.GetId()).size() == 3)
	B3D_TEST_ASSERT(packageManager.CreateSubresourceIdList(firstSubresource.GetId()).empty())

	// Saving a package again replaces its subresources
	{
		TShared<Package> changedPackage;
		{
			TUnique<PackageReadLock> readLock;
			B3D_TEST_ASSERT(packageManager.AcquireReadLock(firstPackagePath, AcquirePackageReadLockOptions(false), readLock) == AcquirePackageLockResult::Acquired)
			if(readLock == nullptr)
				return;

			changedPackage = readLock->GetPackage()->Clone();
		}

		changedPackage->RemoveResource(Path("second"), false);

		// Leaves room for the user meta-data below
		PackageManagerSavePackageOptions saveOptions;
		saveOptions.MetaDataPaddingByteCount = 1024;

		B3D_TEST_ASSERT(packageManager.SavePackage(changedPackage, firstPackagePath, saveOptions) != nullptr)
		B3D_TEST_ASSERT(fnCreateSortedSubresourceIdList(parent.GetId()) == fnCreateSortedIdList({ firstSubresource.GetId(), thirdSubresource.GetId() }))
		B3D_TEST_ASSERT(packageManager.GetResourceMetaData(secondSubresource.GetId()) == nullptr)
	}

	// Saving the package's meta-data refreshes its entries, so the package manager returns the user meta-data set on one
	{
		const TShared<PackageResourceUserMetaData> userMetaData = B3DMakeShared<PackageResourceUserMetaData>();
		{
			TUnique<PackageWriteLock> writeLock;
			B3D_TEST_ASSERT(packageManager.AcquireWriteLock(firstPackagePath, AcquirePackageWriteLockOptions(), writeLock) == AcquirePackageLockResult::Acquired)
			if(writeLock == nullptr)
				return;

			writeLock->GetPackage()->SetResourceMetaData(Path("first"), userMetaData);
			B3D_TEST_ASSERT(packageManager.SavePackageMetaData(*writeLock))
		}

		B3D_TEST_ASSERT(fnCreateSortedSubresourceIdList(parent.GetId()) == fnCreateSortedIdList({ firstSubresource.GetId(), thirdSubresource.GetId() }))

		const TShared<const PackageResourceMetaData> firstMetaData = packageManager.GetResourceMetaData(firstSubresource.GetId());
		B3D_TEST_ASSERT(firstMetaData != nullptr && firstMetaData->AdditionalMetaData == userMetaData)
	}

	// Unloading a package removes its subresources, while unloading the parent's package changes nothing
	packageManager.UnloadPackage(secondPackagePath);
	B3D_TEST_ASSERT(fnCreateSortedSubresourceIdList(parent.GetId()) == fnCreateSortedIdList({ firstSubresource.GetId() }))
	B3D_TEST_ASSERT(packageManager.GetResourceMetaData(thirdSubresource.GetId()) == nullptr)

	packageManager.UnloadPackage(parentPackagePath);
	B3D_TEST_ASSERT(fnCreateSortedSubresourceIdList(parent.GetId()) == fnCreateSortedIdList({ firstSubresource.GetId() }))

	packageManager.UnloadPackage(firstPackagePath);
	B3D_TEST_ASSERT(packageManager.CreateSubresourceIdList(parent.GetId()).empty())
}

void ImporterTestSuite::TestPackageManagerSubresourceReadLocks()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-subresource-locks-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path parentPackagePath = Path::Combine(folder, String("parent") + Package::kPackageExtension);
	const Path otherPackagePath = Path::Combine(folder, String("other") + Package::kPackageExtension);
	ScopeGuard unloadPackages([&]()
	{
		GetPackageManager().UnloadPackage(parentPackagePath);
		GetPackageManager().UnloadPackage(otherPackagePath);
	});

	PackageManager& packageManager = GetPackageManager();

	const HStringTable parent = StringTable::Create();
	const HStringTable ownPackageSubresource = StringTable::Create();
	const HStringTable firstOtherPackageSubresource = StringTable::Create();
	const HStringTable secondOtherPackageSubresource = StringTable::Create();

	const TShared<Package> parentPackage = Package::Create("parent");
	parentPackage->AddResource(Path("parent"), parent);

	const UUID parentDataVersion = parentPackage->GetResourceMetaData(parent.GetId())->DataVersion;
	parentPackage->AddResource(Path("subresource"), ownPackageSubresource, parent.GetId(), parentDataVersion);

	// The last two belong to another data version, and to another resource
	const TShared<Package> otherPackage = Package::Create("other");
	otherPackage->AddResource(Path("first"), firstOtherPackageSubresource, parent.GetId(), parentDataVersion);
	otherPackage->AddResource(Path("second"), secondOtherPackageSubresource, parent.GetId(), parentDataVersion);
	otherPackage->AddResource(Path("other-version"), StringTable::Create(), parent.GetId(), UUIDGenerator::GenerateRandom());
	otherPackage->AddResource(Path("other-parent"), StringTable::Create(), UUIDGenerator::GenerateRandom(), parentDataVersion);

	B3D_TEST_ASSERT(packageManager.SavePackage(parentPackage, parentPackagePath, PackageManagerSavePackageOptions()) != nullptr)
	B3D_TEST_ASSERT(packageManager.SavePackage(otherPackage, otherPackagePath, PackageManagerSavePackageOptions()) != nullptr)

	const auto fnTryWriteLock = [&packageManager](const Path& packagePath)
	{
		TUnique<PackageWriteLock> writeLock;
		return packageManager.AcquireWriteLock(packagePath, AcquirePackageWriteLockOptions(false, false), writeLock);
	};

	TUnique<PackageReadLock> parentReadLock;
	B3D_TEST_ASSERT(packageManager.AcquireReadLock(parentPackagePath, AcquirePackageReadLockOptions(false), parentReadLock) == AcquirePackageLockResult::Acquired)
	if(parentReadLock == nullptr)
		return;

	B3D_TEST_ASSERT(packageManager.AcquireSubresourceReadLocks(*parentReadLock, ownPackageSubresource.GetId()).empty())

	Vector<SubresourceReadLock> subresourceReadLocks = packageManager.AcquireSubresourceReadLocks(*parentReadLock, parent.GetId());

	Vector<UUID> subresourceIds;
	for(const SubresourceReadLock& subresourceReadLock : subresourceReadLocks)
	{
		const UUID& subresourceId = subresourceReadLock.MetaData->Id;
		const TShared<Package>& expectedPackage = subresourceId == ownPackageSubresource.GetId() ? parentPackage : otherPackage;

		B3D_TEST_ASSERT(subresourceReadLock.PackageReadLock->GetPackage() == expectedPackage)
		B3D_TEST_ASSERT(subresourceReadLock.MetaData == expectedPackage->GetResourceMetaData(subresourceId))
		subresourceIds.push_back(subresourceId);
	}

	Vector<UUID> expectedSubresourceIds = { ownPackageSubresource.GetId(), firstOtherPackageSubresource.GetId(), secondOtherPackageSubresource.GetId() };
	std::sort(subresourceIds.begin(), subresourceIds.end());
	std::sort(expectedSubresourceIds.begin(), expectedSubresourceIds.end());
	B3D_TEST_ASSERT(subresourceIds == expectedSubresourceIds)

	// Each lock keeps its package locked, also after another lock on the same package is released
	while(!subresourceReadLocks.empty())
	{
		const bool isInOwnPackage = subresourceReadLocks.back().MetaData->Id == ownPackageSubresource.GetId();
		B3D_TEST_ASSERT(fnTryWriteLock(isInOwnPackage ? parentPackagePath : otherPackagePath) == AcquirePackageLockResult::NotAcquiredReadLockHeld)
		subresourceReadLocks.pop_back();
	}

	B3D_TEST_ASSERT(fnTryWriteLock(otherPackagePath) == AcquirePackageLockResult::Acquired)

	parentReadLock = nullptr;
	B3D_TEST_ASSERT(fnTryWriteLock(parentPackagePath) == AcquirePackageLockResult::Acquired)
}

void ImporterTestSuite::TestPackageManagerSubresourceReadLocksDuringWrite()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-subresource-locks-write-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path parentPackagePath = Path::Combine(folder, String("parent") + Package::kPackageExtension);
	const Path otherPackagePath = Path::Combine(folder, String("other") + Package::kPackageExtension);
	const Path movedPackagePath = Path::Combine(folder, String("moved") + Package::kPackageExtension);

	PackageManager& packageManager = GetPackageManager();

	const HStringTable parent = StringTable::Create();
	const HStringTable ownPackageSubresource = StringTable::Create();
	const HStringTable savedSubresource = StringTable::Create();

	const TShared<Package> parentPackage = Package::Create("parent");
	parentPackage->AddResource(Path("parent"), parent);

	const UUID parentId = parent.GetId();
	const UUID parentDataVersion = parentPackage->GetResourceMetaData(parentId)->DataVersion;
	parentPackage->AddResource(Path("subresource"), ownPackageSubresource, parentId, parentDataVersion);

	const TShared<Package> otherPackage = Package::Create("other");
	otherPackage->AddResource(Path("old"), StringTable::Create(), parentId, parentDataVersion);

	const TShared<Package> changedOtherPackage = Package::Create("other");
	changedOtherPackage->AddResource(Path("new"), savedSubresource, parentId, parentDataVersion);

	B3D_TEST_ASSERT(packageManager.SavePackage(parentPackage, parentPackagePath, PackageManagerSavePackageOptions()) != nullptr)
	B3D_TEST_ASSERT(packageManager.SavePackage(otherPackage, otherPackagePath, PackageManagerSavePackageOptions()) != nullptr)

	struct ReaderState
	{
		Vector<UUID> SubresourceIds;
		std::atomic<u32> FinishedThreadCount { 0 };
	};

	// Calls @p fnWrite, which changes the other package, and starts a thread that locks the subresources while @p fnWrite holds the write lock.
	// Returns true if the thread waits for it, and then finds @p expectedSubresourceIds. A hung thread would keep every later write waiting too.
	const auto fnFindsDuringWrite = [&](Vector<UUID> expectedSubresourceIds, const std::function<void()>& fnWrite)
	{
		const TShared<ReaderState> state = B3DMakeShared<ReaderState>();
		Vector<std::thread> readers;
		bool hasWaited = false;

		HEvent connection = packageManager.OnPackageFileWillChange.Connect([&](const Package&, const Path&)
		{
			readers.emplace_back([state, parentPackagePath, parentId]()
			{
				{
					TUnique<PackageReadLock> parentReadLock;
					GetPackageManager().AcquireReadLock(parentPackagePath, AcquirePackageReadLockOptions(false), parentReadLock);
					if(parentReadLock != nullptr)
					{
						for(const SubresourceReadLock& subresourceReadLock : GetPackageManager().AcquireSubresourceReadLocks(*parentReadLock, parentId))
							state->SubresourceIds.push_back(subresourceReadLock.MetaData->Id);
					}
				}

				state->FinishedThreadCount.fetch_add(1);
			});

			std::this_thread::sleep_for(std::chrono::milliseconds(100));
			hasWaited = state->FinishedThreadCount.load() == 0;
		});

		fnWrite();
		connection.Disconnect();

		if(!JoinThreadsUnlessHung(readers, state->FinishedThreadCount))
			return false;

		std::sort(state->SubresourceIds.begin(), state->SubresourceIds.end());
		std::sort(expectedSubresourceIds.begin(), expectedSubresourceIds.end());
		return hasWaited && state->SubresourceIds == expectedSubresourceIds;
	};

	const bool findsSavedSubresources = fnFindsDuringWrite({ ownPackageSubresource.GetId(), savedSubresource.GetId() }, [&]()
	{
		B3D_TEST_ASSERT(packageManager.SavePackage(changedOtherPackage, otherPackagePath, PackageManagerSavePackageOptions()) != nullptr)
	});

	B3D_TEST_ASSERT(findsSavedSubresources)
	if(!findsSavedSubresources)
		return;

	const bool findsMovedSubresources = fnFindsDuringWrite({ ownPackageSubresource.GetId(), savedSubresource.GetId() }, [&]()
	{
		TUnique<PackageWriteLock> writeLock;
		B3D_TEST_ASSERT(packageManager.AcquireWriteLock(otherPackagePath, AcquirePackageWriteLockOptions(), writeLock) == AcquirePackageLockResult::Acquired)
		B3D_TEST_ASSERT(writeLock != nullptr && packageManager.ChangePhysicalPackagePath(*writeLock, movedPackagePath))
	});

	B3D_TEST_ASSERT(findsMovedSubresources)
	if(!findsMovedSubresources)
		return;

	const bool findsRemainingSubresources = fnFindsDuringWrite({ ownPackageSubresource.GetId() }, [&]() { packageManager.UnloadPackage(movedPackagePath); });
	B3D_TEST_ASSERT(findsRemainingSubresources)
	if(findsRemainingSubresources)
		packageManager.UnloadPackage(parentPackagePath);
}

void ImporterTestSuite::TestPackageManagerSubresourceReadLocksWithWaitingWriter()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-subresource-locks-waiting-writer-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("package") + Package::kPackageExtension);
	PackageManager& packageManager = GetPackageManager();

	const HStringTable parent = StringTable::Create();
	const UUID parentId = parent.GetId();
	{
		const TShared<Package> package = Package::Create("package");
		package->AddResource(Path("parent"), parent);
		package->AddResource(Path("subresource"), StringTable::Create(), parentId, package->GetResourceMetaData(parentId)->DataVersion);
		B3D_TEST_ASSERT(packageManager.SavePackage(package, packagePath, PackageManagerSavePackageOptions()) != nullptr)
	}

	struct ThreadState
	{
		TUnique<PackageReadLock> ParentReadLock;
		std::atomic<bool> WriterAcquired { false };
		std::atomic<u32> FinishedWriterCount { 0 };
		std::atomic<u32> SubresourceCount { 0 };
		std::atomic<u32> FinishedReaderCount { 0 };
	};

	const TShared<ThreadState> state = B3DMakeShared<ThreadState>();
	B3D_TEST_ASSERT(packageManager.AcquireReadLock(packagePath, AcquirePackageReadLockOptions(false), state->ParentReadLock) == AcquirePackageLockResult::Acquired)
	if(state->ParentReadLock == nullptr)
		return;

	Vector<std::thread> writers;
	writers.emplace_back([packagePath, state]()
	{
		{
			TUnique<PackageWriteLock> writeLock;
			state->WriterAcquired.store(GetPackageManager().AcquireWriteLock(packagePath, AcquirePackageWriteLockOptions(), writeLock) == AcquirePackageLockResult::Acquired);
		}

		state->FinishedWriterCount.fetch_add(1);
	});

	// The writer waits for the read lock before the subresources are locked
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	B3D_TEST_ASSERT(state->FinishedWriterCount.load() == 0)

	Vector<std::thread> readers;
	readers.emplace_back([parentId, state]()
	{
		state->SubresourceCount.store((u32)GetPackageManager().AcquireSubresourceReadLocks(*state->ParentReadLock, parentId).size());
		state->FinishedReaderCount.fetch_add(1);
	});

	const bool readerFinished = JoinThreadsUnlessHung(readers, state->FinishedReaderCount);
	B3D_TEST_ASSERT(readerFinished)
	B3D_TEST_ASSERT(state->SubresourceCount.load() == 1)

	// A hung reader still uses the lock
	if(readerFinished)
		state->ParentReadLock = nullptr;

	const bool writerFinished = JoinThreadsUnlessHung(writers, state->FinishedWriterCount);
	B3D_TEST_ASSERT(writerFinished)
	B3D_TEST_ASSERT(state->WriterAcquired.load())

	if(writerFinished)
		packageManager.UnloadPackage(packagePath);
}

void ImporterTestSuite::TestPackageTrackedRejectsChanges()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-tracked-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("package") + Package::kPackageExtension);
	ScopeGuard unloadPackage([&packagePath]() { GetPackageManager().UnloadPackage(packagePath); });

	const Path tablePath("table");
	const HStringTable table = StringTable::Create();

	const TShared<Package> package = Package::Create("package");
	package->AddResource(tablePath, table);
	B3D_TEST_ASSERT(GetPackageManager().SavePackage(package, packagePath, PackageManagerSavePackageOptions()) != nullptr)

	const UUID packageId = package->GetPackageId();

	{
		LoggingScope logScope(*this);
		logScope.ExpectError("Cannot change the package ID");
		logScope.ExpectError("Cannot add a resource");
		logScope.ExpectError("Cannot remove a resource");
		logScope.ExpectError("Cannot change a resource in");
		logScope.ExpectError("Cannot change a resource path");

		package->SetPackageId(UUIDGenerator::GenerateRandom());
		package->AddResource(Path("other"), StringTable::Create());
		package->RemoveResource(tablePath, false);
		package->RemoveResource(table.GetId(), false);
		package->SetResource(table.GetShared(), true);
		B3D_TEST_ASSERT(!package->SetResourcePath(tablePath, Path("renamed"), false))
	}

	B3D_TEST_ASSERT(package->GetPackageId() == packageId)
	B3D_TEST_ASSERT(package->GetResourceCount() == 1)
	B3D_TEST_ASSERT(package->Contains(tablePath))

	// User meta-data stays changeable, for PackageManager::SavePackageMetaData()
	const TShared<PackageResourceUserMetaData> userMetaData = B3DMakeShared<PackageResourceUserMetaData>();
	package->SetResourceMetaData(tablePath, userMetaData);
	B3D_TEST_ASSERT(package->GetResourceMetaData(tablePath)->AdditionalMetaData == userMetaData)

	// Clones are never tracked
	const TShared<Package> clonedPackage = package->Clone();
	clonedPackage->AddResource(Path("other"), StringTable::Create());
	B3D_TEST_ASSERT(clonedPackage->GetResourceCount() == 2)

	// Once unloaded, the package is no longer tracked
	GetPackageManager().UnloadPackage(packagePath);
	package->AddResource(Path("other"), StringTable::Create());
	B3D_TEST_ASSERT(package->GetResourceCount() == 2)
}

void ImporterTestSuite::TestPackageManagerSaveRejectsTrackedPackage()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-save-tracked-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("package") + Package::kPackageExtension);
	const Path otherPackagePath = Path::Combine(folder, String("other") + Package::kPackageExtension);
	ScopeGuard unloadPackages([&packagePath, &otherPackagePath]()
	{
		GetPackageManager().UnloadPackage(packagePath);
		GetPackageManager().UnloadPackage(otherPackagePath);
	});

	PackageManager& packageManager = GetPackageManager();

	const TShared<Package> package = Package::Create("package");
	package->AddResource(Path("table"), StringTable::Create());
	B3D_TEST_ASSERT(packageManager.SavePackage(package, packagePath, PackageManagerSavePackageOptions()) != nullptr)

	{
		LoggingScope logScope(*this);
		logScope.ExpectError("The package is tracked by the package manager");

		B3D_TEST_ASSERT(packageManager.SavePackage(package, packagePath, PackageManagerSavePackageOptions()) == nullptr)
		B3D_TEST_ASSERT(packageManager.SavePackage(package, otherPackagePath, PackageManagerSavePackageOptions()) == nullptr)
	}

	B3D_TEST_ASSERT(!FileSystem::Exists(otherPackagePath))

	TShared<Package> clonedPackage;
	{
		TUnique<PackageReadLock> readLock;
		B3D_TEST_ASSERT(packageManager.AcquireReadLock(packagePath, AcquirePackageReadLockOptions(false), readLock) == AcquirePackageLockResult::Acquired)
		if(readLock == nullptr)
			return;

		clonedPackage = readLock->GetPackage()->Clone();
	}

	clonedPackage->AddResource(Path("other"), StringTable::Create());
	B3D_TEST_ASSERT(packageManager.SavePackage(clonedPackage, packagePath, PackageManagerSavePackageOptions()) != nullptr)

	TUnique<PackageReadLock> readLock;
	B3D_TEST_ASSERT(packageManager.AcquireReadLock(packagePath, AcquirePackageReadLockOptions(false), readLock) == AcquirePackageLockResult::Acquired)
	B3D_TEST_ASSERT(readLock != nullptr && readLock->GetPackage() == clonedPackage && clonedPackage->GetResourceCount() == 2)
}

void ImporterTestSuite::TestStreamingDataSaveAndLoad()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-streaming-data-save-load-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const String name = "streamable";
	const Path packagePath = Path::Combine(folder, name + Package::kPackageExtension);
	const Path resourcePath(packagePath.ToString() + "/" + name);
	ScopeGuard unloadPackage([&packagePath]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packagePath);
	});

	const auto fnCreatePart = [](u32 byteCount, u8 seed)
	{
		const TShared<MemoryDataStream> part = B3DMakeShared<MemoryDataStream>(byteCount);
		for(u32 byteIndex = 0; byteIndex < byteCount; ++byteIndex)
			part->Data()[byteIndex] = (u8)(seed + byteIndex * 7);

		return part;
	};

	// One part larger than 64 KiB, so it spans more than one read of the package file
	const Vector<TShared<MemoryDataStream>> parts = { fnCreatePart(16, 1), fnCreatePart(100 * 1024, 2), fnCreatePart(1, 3) };

	UUID resourceId;
	{
		const HResource resource = UnitTestStreamableResource::Create(parts);
		resourceId = resource.GetId();

		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(resource, folder, name, ResourceSaveOptions(true, true)))
	}

	GetResources().UnloadAllUnused();

	// The StreamingData are uncompressed subresources of the resource, each with meta-data of the resource's data version
	Vector<UUID> streamingDataIds;
	{
		TUnique<PackageReadLock> packageReadLock;
		B3D_TEST_ASSERT(GetPackageManager().AcquireReadLock(packagePath, AcquirePackageReadLockOptions(), packageReadLock) == AcquirePackageLockResult::Acquired)
		if(packageReadLock == nullptr || packageReadLock->GetPackage() == nullptr)
			return;

		const TShared<Package>& package = packageReadLock->GetPackage();
		const TShared<const PackageResourceMetaData> resourceMetaData = package->GetResourceMetaData(resourceId);
		B3D_TEST_ASSERT(resourceMetaData != nullptr && resourceMetaData->Flags.IsSet(PackageResourceFlag::HasStreamingData))
		if(resourceMetaData == nullptr)
			return;

		B3D_TEST_ASSERT(package->GetResourceCount() == (u32)parts.size() + 1)

		Vector<u32> partIndices;
		for(const StreamingDataPackageEntry& streamingDataPackageEntry : StreamingData::CreatePackageEntryList(resourceId))
		{
			streamingDataIds.push_back(streamingDataPackageEntry.Id);

			const UnitTestStreamingMetaData* const metaData = streamingDataPackageEntry.MetaData->As<UnitTestStreamingMetaData>();
			const TShared<const PackageResourceMetaData> streamingDataMetaData = package->GetResourceMetaData(streamingDataPackageEntry.Id);
			B3D_TEST_ASSERT(metaData != nullptr && streamingDataMetaData != nullptr)
			if(metaData == nullptr || streamingDataMetaData == nullptr)
				continue;

			partIndices.push_back(metaData->PartIndex);

			// Stored under its name, which names the part it holds
			B3D_TEST_ASSERT(streamingDataPackageEntry.ParentDataVersion == resourceMetaData->DataVersion)
			B3D_TEST_ASSERT(streamingDataMetaData->ParentId == resourceId)
			B3D_TEST_ASSERT(streamingDataMetaData->ParentDataVersion == resourceMetaData->DataVersion)
			B3D_TEST_ASSERT(streamingDataMetaData->Path == Path(name + ".StreamingData/Part" + ToString(metaData->PartIndex)))
			B3D_TEST_ASSERT(streamingDataMetaData->CompressionType == CompressionType::Uncompressed)
			B3D_TEST_ASSERT(!streamingDataMetaData->Flags.IsSet(PackageResourceFlag::HasStreamingData))
		}

		std::sort(partIndices.begin(), partIndices.end());
		const Vector<u32> expectedPartIndices = { 0, 1, 2 };
		B3D_TEST_ASSERT(partIndices == expectedPartIndices)
	}

	const TShared<std::atomic<u32>> streamingDataDeserializationCount = B3DMakeShared<std::atomic<u32>>(0);
	UnitTestStreamingData::sOnDeserialize = [streamingDataDeserializationCount](const UUID&) { streamingDataDeserializationCount->fetch_add(1); };
	ScopeGuard clearDeserializeHook([]() { UnitTestStreamingData::sOnDeserialize = nullptr; });

	const auto fnTestLoad = [&](const ResourceLoadOptions& loadOptions)
	{
		HResource loadedHandle = GetResources().Load(resourcePath, loadOptions);
		B3D_TEST_ASSERT(loadedHandle != nullptr)
		if(loadedHandle == nullptr)
			return;

		loadedHandle.BlockUntilLoaded();

		const TShared<UnitTestStreamableResource> loadedResource = B3DRTTICast<UnitTestStreamableResource>(loadedHandle.GetShared());
		B3D_TEST_ASSERT(loadedResource != nullptr)
		if(loadedResource == nullptr)
			return;

		// Asked once to load all of its StreamingData, and told if a thread waits for it
		B3D_TEST_ASSERT(loadedResource->LoadStreamingDataCallCount == 1)
		B3D_TEST_ASSERT(loadedResource->LoadFlags.IsSet(StreamingDataLoadFlag::Blocking) == !loadOptions.AsynchronousLoad)
		B3D_TEST_ASSERT(loadedResource->AssignedStreamingDataCount == (u32)parts.size())
		B3D_TEST_ASSERT(loadedResource->Parts.size() == parts.size())
		for(u32 partIndex = 0; partIndex < (u32)loadedResource->Parts.size() && partIndex < (u32)parts.size(); ++partIndex)
		{
			const TShared<MemoryDataStream>& loadedPart = loadedResource->Parts[partIndex];
			B3D_TEST_ASSERT(loadedPart != nullptr && loadedPart->Size() == parts[partIndex]->Size())
			if(loadedPart != nullptr && loadedPart->Size() == parts[partIndex]->Size())
				B3D_TEST_ASSERT(memcmp(loadedPart->Data(), parts[partIndex]->Data(), loadedPart->Size()) == 0)
		}

		// The StreamingData themselves aren't loaded
		B3D_TEST_ASSERT(streamingDataDeserializationCount->load() == 0)
		for(const UUID& streamingDataId : streamingDataIds)
			B3D_TEST_ASSERT(!GetResources().IsLoaded(streamingDataId))

		loadedHandle = nullptr;

		// If the resource stayed loaded, the next load would return it instead of loading it
		B3D_TEST_ASSERT(UnloadUnusedResources({ resourceId }))
	};

	fnTestLoad(ResourceLoadOptions(true));
	fnTestLoad(ResourceLoadOptions(false));
	fnTestLoad(ResourceLoadOptions(true, false));

	// A StreamingData loaded by its own ID is a resource like any other, with the same events
	const UUID streamingDataId = !streamingDataIds.empty() ? streamingDataIds[0] : UUID::kEmpty;
	std::atomic<u32> loadedEventCount { 0 };
	std::atomic<u32> destroyedEventCount { 0 };
	HEvent loadedConnection = GetResources().OnResourceLoaded.Connect([&](const HResource& handle)
	{
		if(handle.GetId() == streamingDataId)
			loadedEventCount++;
	});
	HEvent destroyedConnection = GetResources().OnResourceDestroyed.Connect([&](const UUID& id)
	{
		if(id == streamingDataId)
			destroyedEventCount++;
	});
	ScopeGuard disconnectEvents([&]()
	{
		loadedConnection.Disconnect();
		destroyedConnection.Disconnect();
	});

	HResource streamingDataHandle = GetResources().Load(streamingDataId, ResourceLoadOptions(false));
	B3D_TEST_ASSERT(streamingDataHandle.IsLoaded(false) && loadedEventCount == 1)

	streamingDataHandle = nullptr;
	ResourceListenerManager::Instance().Update();
	GetResources().UnloadAllUnused();
	B3D_TEST_ASSERT(!GetResources().IsLoaded(streamingDataId) && destroyedEventCount == 1)
}

/**
 * Package with an UnitTestStreamableResource named "streamable", whose parts hold the bytes 1 to 10, and 11 to 13. Saved before data blocks were
 * stored with padding.
 */
static const u8 kPackageWithoutDataBlockPadding[] =
{
	0xE1, 0x02, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0xBF, 0x04, 0x00, 0x00, 0x00, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x32, 0x00, 0x03, 0x00, 0x03, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x30, 0x00, 0x02, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x01, 0x00, 0xF6, 0xEF, 0x9F, 0xE6, 0x0B, 0xC6, 0x1E, 0x41, 0x1E, 0x41, 0x84, 0x21, 0xA0, 0x1F, 0xA4, 0x51,
	0x20, 0x00, 0x00, 0x00, 0x0E, 0x00, 0x00, 0x00, 0x73, 0x74, 0x72, 0x65, 0x61, 0x6D, 0x61, 0x62, 0x6C, 0x65, 0x09, 0x00, 0x00, 0x00, 0xBD, 0x04,
	0x00, 0x00, 0x00, 0x10, 0x0A, 0x00, 0x38, 0x97, 0xF7, 0x83, 0x81, 0xD8, 0xB3, 0x43, 0xB3, 0x43, 0x9D, 0x1C, 0x30, 0xBB, 0x33, 0x44, 0x30, 0x00,
	0x09, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x10, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x30, 0x00, 0x07, 0x00, 0x06, 0x00, 0x00, 0x00, 0x30, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x05, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x04, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x20, 0x00, 0x03, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04,
	0x02, 0x00, 0x1F, 0x05, 0x00, 0x00, 0x00, 0x10, 0x01, 0x00, 0x56, 0x7C, 0x8E, 0x59, 0xCD, 0xE8, 0x42, 0x4E, 0x42, 0x4E, 0xB4, 0x94, 0x40, 0x53,
	0xC1, 0x5E, 0x20, 0x00, 0x00, 0x00, 0x23, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x0E, 0x00, 0x00, 0x00, 0x73, 0x74,
	0x72, 0x65, 0x61, 0x6D, 0x61, 0x62, 0x6C, 0x65, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0D, 0x00, 0x00, 0x00, 0xBD, 0x04, 0x00,
	0x00, 0x00, 0x10, 0x0A, 0x00, 0xE6, 0x82, 0x49, 0x59, 0xDD, 0xEE, 0xF9, 0x4D, 0xF9, 0x4D, 0xB6, 0x35, 0x76, 0xBD, 0xE8, 0xF4, 0x30, 0x00, 0x09,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x08, 0x00, 0x56, 0x7C, 0x8E, 0x59, 0xCD, 0xE8, 0x42, 0x4E, 0x42, 0x4E, 0xB4, 0x94, 0x40, 0x53, 0xC1,
	0x5E, 0x30, 0x00, 0x07, 0x00, 0x07, 0x00, 0x00, 0x00, 0x30, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x05, 0x00, 0x02, 0x00, 0x00,
	0x00, 0x00, 0x04, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x03, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x02,
	0x00, 0x1D, 0x05, 0x00, 0x00, 0x00, 0x10, 0x01, 0x00, 0x00, 0x64, 0x42, 0x88, 0x48, 0x99, 0xC2, 0x4C, 0xC2, 0x4C, 0xA9, 0x2E, 0x4A, 0x96, 0xD4,
	0xF6, 0x20, 0x00, 0x00, 0x00, 0x3A, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x50, 0x61, 0x72,
	0x74, 0x30, 0x00, 0x24, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x1C, 0x00, 0x00, 0x00, 0x73, 0x74, 0x72, 0x65, 0x61, 0x6D, 0x61, 0x62, 0x6C,
	0x65, 0x2E, 0x53, 0x74, 0x72, 0x65, 0x61, 0x6D, 0x69, 0x6E, 0x67, 0x44, 0x61, 0x74, 0x61, 0x11, 0x00, 0x00, 0x00, 0xBD, 0x04, 0x00, 0x00, 0x00,
	0x10, 0x0A, 0x00, 0xD2, 0x21, 0x26, 0xAD, 0x14, 0x91, 0xBB, 0x41, 0xBB, 0x41, 0xA1, 0x01, 0xCA, 0x7B, 0x2A, 0x37, 0x30, 0x00, 0x09, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x10, 0x08, 0x00, 0x56, 0x7C, 0x8E, 0x59, 0xCD, 0xE8, 0x42, 0x4E, 0x42, 0x4E, 0xB4, 0x94, 0x40, 0x53, 0xC1, 0x5E, 0x30,
	0x00, 0x07, 0x00, 0x08, 0x00, 0x00, 0x00, 0x30, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x05, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00,
	0x04, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x03, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x02, 0x00, 0x1D,
	0x05, 0x00, 0x00, 0x00, 0x10, 0x01, 0x00, 0x5B, 0x84, 0xB4, 0x6F, 0xA6, 0x88, 0x88, 0x48, 0x88, 0x48, 0x9A, 0x66, 0x2F, 0x52, 0xC6, 0x0D, 0x20,
	0x00, 0x00, 0x00, 0x3A, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x50, 0x61, 0x72, 0x74, 0x31,
	0x00, 0x24, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x1C, 0x00, 0x00, 0x00, 0x73, 0x74, 0x72, 0x65, 0x61, 0x6D, 0x61, 0x62, 0x6C, 0x65, 0x2E,
	0x53, 0x74, 0x72, 0x65, 0x61, 0x6D, 0x69, 0x6E, 0x67, 0x44, 0x61, 0x74, 0x61, 0x15, 0x00, 0x00, 0x00, 0x1E, 0x05, 0x00, 0x00, 0x20, 0x00, 0x00,
	0x00, 0x10, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00, 0x00, 0x1B, 0x05, 0x00,
	0x00, 0x20, 0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x64, 0x42, 0x88, 0x48, 0x99, 0xC2, 0x4C, 0xC2, 0x4C, 0xA9,
	0x2E, 0x4A, 0x96, 0xD4, 0xF6, 0x5B, 0x84, 0xB4, 0x6F, 0xA6, 0x88, 0x88, 0x48, 0x88, 0x48, 0x9A, 0x66, 0x2F, 0x52, 0xC6, 0x0D, 0x19, 0x00, 0x00,
	0x00, 0x2F, 0x04, 0x00, 0x00, 0x1D, 0x00, 0x00, 0x00, 0x2F, 0x04, 0x00, 0x00, 0x21, 0x00, 0x00, 0x00, 0x2F, 0x04, 0x00, 0x00, 0x56, 0x7C, 0x8E,
	0x59, 0xCD, 0xE8, 0x42, 0x4E, 0x42, 0x4E, 0xB4, 0x94, 0x40, 0x53, 0xC1, 0x5E, 0x45, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5B, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x64, 0x42, 0x88, 0x48, 0x99, 0xC2, 0x4C, 0xC2, 0x4C, 0xA9, 0x2E, 0x4A, 0x96, 0xD4, 0xF6, 0xA0, 0x03, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x5B, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5B, 0x84, 0xB4, 0x6F, 0xA6, 0x88, 0x88, 0x48, 0x88, 0x48, 0x9A,
	0x66, 0x2F, 0x52, 0xC6, 0x0D, 0xFB, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x54, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x68, 0x58, 0x05,
	0x00, 0x00, 0x00, 0x1F, 0x05, 0x00, 0x00, 0x28, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0xF1, 0x03, 0x00, 0x00, 0x00, 0x10, 0x00, 0x42, 0x01,
	0x00, 0x00, 0x40, 0x01, 0x12, 0x44, 0x04, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x64, 0x00, 0x00, 0x00, 0x20, 0x00, 0x03,
	0x01, 0x13, 0x90, 0x00, 0x00, 0x10, 0x02, 0x00, 0x56, 0x7C, 0x8E, 0x59, 0xCD, 0xE8, 0x42, 0x4E, 0x42, 0x4E, 0xB4, 0x94, 0x40, 0x53, 0xC1, 0x5E,
	0x30, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x2F, 0x04, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x1D, 0x05, 0x00, 0x00,
	0x07, 0x00, 0x00, 0x00, 0x1A, 0x05, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
	0x09, 0x0A, 0x07, 0x00, 0x00, 0x00, 0x64, 0x00, 0x00, 0x00, 0x20, 0x00, 0x03, 0x00, 0x09, 0x00, 0x00, 0x00, 0x50, 0x61, 0x72, 0x74, 0x30, 0x00,
	0x10, 0x02, 0x00, 0x00, 0x64, 0x42, 0x88, 0x48, 0x99, 0xC2, 0x4C, 0xC2, 0x4C, 0xA9, 0x2E, 0x4A, 0x96, 0xD4, 0xF6, 0x30, 0x00, 0x01, 0x00, 0x02,
	0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x2F, 0x04, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x1D, 0x05, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x1A,
	0x05, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x0B, 0x0C, 0x0D, 0x07, 0x00, 0x00, 0x00, 0x64, 0x00, 0x00, 0x00, 0x20, 0x00,
	0x03, 0x00, 0x09, 0x00, 0x00, 0x00, 0x50, 0x61, 0x72, 0x74, 0x31, 0x00, 0x10, 0x02, 0x00, 0x5B, 0x84, 0xB4, 0x6F, 0xA6, 0x88, 0x88, 0x48, 0x88,
	0x48, 0x9A, 0x66, 0x2F, 0x52, 0xC6, 0x0D, 0x30, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x2F, 0x04, 0x00, 0x00,
};

void ImporterTestSuite::TestStreamingDataWithoutPadding()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-streaming-data-without-padding-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("streamable") + Package::kPackageExtension);
	ScopeGuard unloadPackage([&packagePath]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packagePath);
	});

	{
		const TShared<DataStream> stream = FileSystem::CreateAndOpenFile(packagePath);
		stream->Write(kPackageWithoutDataBlockPadding, sizeof(kPackageWithoutDataBlockPadding));
		stream->Close();
	}

	// The resource's entry predates PackageResourceFlag::HasStreamingData, so the resource loads without its parts, and without an error
	{
		const HResource handle = GetResources().Load(Path(packagePath.ToString() + "/streamable"), ResourceLoadOptions(true));
		B3D_TEST_ASSERT(handle != nullptr)
		if(handle == nullptr)
			return;

		handle.BlockUntilLoaded();

		const TShared<UnitTestStreamableResource> resource = B3DRTTICast<UnitTestStreamableResource>(handle.GetShared());
		B3D_TEST_ASSERT(resource != nullptr && resource->LoadStreamingDataCallCount == 1 && resource->AssignedStreamingDataCount == 0)
	}

	// The StreamingData still load, each from its unpadded data block
	const Vector<Vector<u8>> expectedParts = { { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 }, { 11, 12, 13 } };
	for(u32 partIndex = 0; partIndex < (u32)expectedParts.size(); ++partIndex)
	{
		const HResource handle = GetResources().Load(Path(packagePath.ToString() + "/streamable.StreamingData/Part" + ToString(partIndex)), ResourceLoadOptions(false));
		const TShared<StreamingData> streamingData = handle != nullptr ? B3DRTTICast<StreamingData>(handle.GetShared()) : nullptr;
		const TShared<MemoryDataStream> data = streamingData != nullptr ? streamingData->GetData() : nullptr;
		B3D_TEST_ASSERT(data != nullptr && Vector<u8>(data->Data(), data->Data() + data->Size()) == expectedParts[partIndex])
	}
}

void ImporterTestSuite::TestStreamingDataInOtherPackages()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-streaming-data-other-packages-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path resourcePackagePath = Path::Combine(folder, String("resource") + Package::kPackageExtension);
	const Path firstPackagePath = Path::Combine(folder, String("first") + Package::kPackageExtension);
	const Path secondPackagePath = Path::Combine(folder, String("second") + Package::kPackageExtension);
	ScopeGuard unloadPackages([&]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(resourcePackagePath);
		GetPackageManager().UnloadPackage(firstPackagePath);
		GetPackageManager().UnloadPackage(secondPackagePath);
	});

	PackageManager& packageManager = GetPackageManager();

	const auto fnCreatePart = [](u32 byteCount, u8 value)
	{
		const TShared<MemoryDataStream> part = B3DMakeShared<MemoryDataStream>(byteCount);
		memset(part->Data(), value, byteCount);
		return part;
	};

	{
		const HResource resource = UnitTestStreamableResource::Create({ fnCreatePart(32, 1), fnCreatePart(64, 2) });
		IStreamable* const streamable = resource->AsInterface<IStreamable>();
		B3D_TEST_ASSERT(streamable != nullptr)
		if(streamable == nullptr)
			return;

		const Vector<TShared<StreamingData>> streamingData = streamable->CreateStreamingData({});
		B3D_TEST_ASSERT(streamingData.size() == 2)
		if(streamingData.size() != 2)
			return;

		const TShared<Package> resourcePackage = Package::Create("resource");
		resourcePackage->AddResource(Path("resource"), resource);

		const TShared<Package> firstPackage = Package::Create("first");
		StreamingData::AddToPackages(*resourcePackage, resource.GetId(), { streamingData[0] }, *firstPackage, Path::kBlank);

		const TShared<Package> secondPackage = Package::Create("second");
		StreamingData::AddToPackages(*resourcePackage, resource.GetId(), { streamingData[1] }, *secondPackage, Path::kBlank);

		B3D_TEST_ASSERT(packageManager.SavePackage(resourcePackage, resourcePackagePath, PackageManagerSavePackageOptions()) != nullptr)
		B3D_TEST_ASSERT(packageManager.SavePackage(firstPackage, firstPackagePath, PackageManagerSavePackageOptions()) != nullptr)
		B3D_TEST_ASSERT(packageManager.SavePackage(secondPackage, secondPackagePath, PackageManagerSavePackageOptions()) != nullptr)
	}

	GetResources().UnloadAllUnused();

	const HResource loadedHandle = GetResources().Load(Path(resourcePackagePath.ToString() + "/resource"), ResourceLoadOptions(false));
	B3D_TEST_ASSERT(loadedHandle != nullptr && loadedHandle.IsLoaded(false))
	if(loadedHandle == nullptr || !loadedHandle.IsLoaded(false))
		return;

	const TShared<UnitTestStreamableResource> loadedResource = B3DRTTICast<UnitTestStreamableResource>(loadedHandle.GetShared());
	B3D_TEST_ASSERT(loadedResource != nullptr && loadedResource->AssignedStreamingDataCount == 2 && loadedResource->Parts.size() == 2)
	if(loadedResource == nullptr || loadedResource->Parts.size() != 2)
		return;

	B3D_TEST_ASSERT(loadedResource->Parts[0] != nullptr && loadedResource->Parts[0]->Size() == 32 && loadedResource->Parts[0]->Data()[31] == 1)
	B3D_TEST_ASSERT(loadedResource->Parts[1] != nullptr && loadedResource->Parts[1]->Size() == 64 && loadedResource->Parts[1]->Data()[63] == 2)
}

void ImporterTestSuite::TestStreamingDataLoadDuringPackageMove()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-streaming-data-package-move-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path resourcePackagePath = Path::Combine(folder, String("resource") + Package::kPackageExtension);
	const Path streamingDataPackagePath = Path::Combine(folder, String("streaming-data") + Package::kPackageExtension);
	const Path movedPackagePath = Path::Combine(folder, String("moved") + Package::kPackageExtension);

	PackageManager& packageManager = GetPackageManager();
	const TShared<MemoryDataStream> part = CreateStreamingDataTestBytes(64, 1);
	{
		const HResource resource = UnitTestStreamableResource::Create({ part });

		const TShared<Package> resourcePackage = Package::Create("resource");
		resourcePackage->AddResource(Path("resource"), resource);

		const TShared<Package> streamingDataPackage = Package::Create("streaming-data");
		StreamingData::AddToPackages(*resourcePackage, resource.GetId(), resource->AsInterface<IStreamable>()->CreateStreamingData({}), *streamingDataPackage, Path::kBlank);

		B3D_TEST_ASSERT(packageManager.SavePackage(resourcePackage, resourcePackagePath, PackageManagerSavePackageOptions()) != nullptr)
		B3D_TEST_ASSERT(packageManager.SavePackage(streamingDataPackage, streamingDataPackagePath, PackageManagerSavePackageOptions()) != nullptr)
	}

	GetResources().UnloadAllUnused();

	struct LoaderState
	{
		HResource LoadedHandle;
		std::atomic<u32> FinishedThreadCount { 0 };
	};

	const TShared<LoaderState> state = B3DMakeShared<LoaderState>();
	Vector<std::thread> loaders;
	{
		TUnique<PackageWriteLock> writeLock;
		B3D_TEST_ASSERT(packageManager.AcquireWriteLock(streamingDataPackagePath, AcquirePackageWriteLockOptions(), writeLock) == AcquirePackageLockResult::Acquired)

		loaders.emplace_back([resourcePackagePath, state]()
		{
			state->LoadedHandle = GetResources().Load(Path(resourcePackagePath.ToString() + "/resource"), ResourceLoadOptions(false));
			state->FinishedThreadCount.fetch_add(1);
		});

		// The load waits for the package before it moves
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		B3D_TEST_ASSERT(state->FinishedThreadCount.load() == 0)
		B3D_TEST_ASSERT(writeLock != nullptr && packageManager.ChangePhysicalPackagePath(*writeLock, movedPackagePath))
	}

	const bool allFinished = JoinThreadsUnlessHung(loaders, state->FinishedThreadCount);
	B3D_TEST_ASSERT(allFinished)
	if(!allFinished)
		return;

	B3D_TEST_ASSERT(state->LoadedHandle.IsLoaded(false))
	if(state->LoadedHandle.IsLoaded(false))
	{
		const TShared<UnitTestStreamableResource> loadedResource = B3DRTTICast<UnitTestStreamableResource>(state->LoadedHandle.GetShared());
		B3D_TEST_ASSERT(loadedResource != nullptr && loadedResource->Parts.size() == 1 && loadedResource->Parts[0] != nullptr)
		if(loadedResource != nullptr && loadedResource->Parts.size() == 1 && loadedResource->Parts[0] != nullptr)
			B3D_TEST_ASSERT(loadedResource->Parts[0]->Size() == part->Size() && memcmp(loadedResource->Parts[0]->Data(), part->Data(), part->Size()) == 0)
	}

	state->LoadedHandle = nullptr;
	GetResources().UnloadAllUnused();
	packageManager.UnloadPackage(resourcePackagePath);
	packageManager.UnloadPackage(movedPackagePath);
}

void ImporterTestSuite::TestStreamingDataKeepsIds()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-streaming-data-keeps-ids-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const String name = "streamable";
	const Path packagePath = Path::Combine(folder, name + Package::kPackageExtension);
	const Path resourcePath(packagePath.ToString() + "/" + name);
	ScopeGuard unloadPackage([&packagePath]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packagePath);
	});

	const TShared<MemoryDataStream> firstPart = B3DMakeShared<MemoryDataStream>(8);
	const TShared<MemoryDataStream> secondPart = B3DMakeShared<MemoryDataStream>(8);
	memset(firstPart->Data(), 1, 8);
	memset(secondPart->Data(), 2, 8);

	UUID resourceId;
	{
		const HResource resource = UnitTestStreamableResource::Create({ firstPart, secondPart });
		resourceId = resource.GetId();
		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(resource, folder, name))
	}

	GetResources().UnloadAllUnused();

	const Vector<UUID> savedIds = CreateSortedStreamingDataIdList(resourceId);
	B3D_TEST_ASSERT(savedIds.size() == 2)

	// The loaded resource, saved again, keeps the IDs of its StreamingData
	HResource loadedHandle = GetResources().Load(resourcePath, ResourceLoadOptions(false));
	B3D_TEST_ASSERT(loadedHandle != nullptr && loadedHandle.IsLoaded(false))
	if(loadedHandle == nullptr || !loadedHandle.IsLoaded(false))
		return;

	B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(loadedHandle, folder, name))
	B3D_TEST_ASSERT(CreateSortedStreamingDataIdList(resourceId) == savedIds)

	loadedHandle = nullptr;
	GetResources().UnloadAllUnused();

	// And the saved data still loads
	const HResource reloadedHandle = GetResources().Load(resourcePath, ResourceLoadOptions(false));
	const TShared<UnitTestStreamableResource> reloadedResource = reloadedHandle != nullptr ? B3DRTTICast<UnitTestStreamableResource>(reloadedHandle.GetShared()) : nullptr;
	B3D_TEST_ASSERT(reloadedResource != nullptr && reloadedResource->AssignedStreamingDataCount == 2)

	// With earlier StreamingData for fewer parts, the parts they held keep their IDs, and the others get new ones. Those in another format are ignored.
	const TShared<UnitTestStreamableResource> threePartResource = UnitTestStreamableResource::CreateShared({ firstPart, secondPart, firstPart });
	const Vector<TShared<StreamingData>> threePartStreamingData = threePartResource->CreateStreamingData(
		AddStreamingDataInOtherFormat<UnitTestStreamingMetaData>(StreamingData::CreatePackageEntryList(resourceId)));
	B3D_TEST_ASSERT(threePartStreamingData.size() == 3)

	for(const TShared<StreamingData>& streamingData : threePartStreamingData)
	{
		const UnitTestStreamingMetaData* const metaData = GetStreamingMetaData<UnitTestStreamingMetaData>(*streamingData);
		B3D_TEST_ASSERT(metaData != nullptr)
		if(metaData == nullptr)
			continue;

		const bool hasSavedId = std::find(savedIds.begin(), savedIds.end(), streamingData->GetId()) != savedIds.end();
		B3D_TEST_ASSERT(hasSavedId == (metaData->PartIndex < 2))
	}

	// Without earlier ones, every ID is new
	for(const TShared<StreamingData>& streamingData : threePartResource->CreateStreamingData({}))
		B3D_TEST_ASSERT(std::find(savedIds.begin(), savedIds.end(), streamingData->GetId()) == savedIds.end())
}

void ImporterTestSuite::TestStreamingDataPartlyPresent()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-streaming-data-partly-present-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path resourcePackagePath = Path::Combine(folder, String("resource") + Package::kPackageExtension);
	const Path firstPackagePath = Path::Combine(folder, String("first") + Package::kPackageExtension);
	const Path secondPackagePath = Path::Combine(folder, String("second") + Package::kPackageExtension);
	ScopeGuard unloadPackages([&]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(resourcePackagePath);
		GetPackageManager().UnloadPackage(firstPackagePath);
		GetPackageManager().UnloadPackage(secondPackagePath);
	});

	const Vector<TShared<MemoryDataStream>> parts = { CreateStreamingDataTestBytes(8, 1), CreateStreamingDataTestBytes(16, 2), CreateStreamingDataTestBytes(24, 3) };

	// The first two parts in one package, and the third in another
	{
		const HResource resource = UnitTestStreamableResource::Create(parts);
		const Vector<TShared<StreamingData>> streamingData = resource->AsInterface<IStreamable>()->CreateStreamingData({});
		B3D_TEST_ASSERT(streamingData.size() == 3)
		if(streamingData.size() != 3)
			return;

		const TShared<Package> resourcePackage = Package::Create("resource");
		resourcePackage->AddResource(Path("resource"), resource);

		const TShared<Package> firstPackage = Package::Create("first");
		StreamingData::AddToPackages(*resourcePackage, resource.GetId(), { streamingData[0], streamingData[1] }, *firstPackage, Path::kBlank);

		const TShared<Package> secondPackage = Package::Create("second");
		StreamingData::AddToPackages(*resourcePackage, resource.GetId(), { streamingData[2] }, *secondPackage, Path::kBlank);

		Vector<PackageSaveRequest> requests;
		requests.push_back(PackageSaveRequest(resourcePackage, resourcePackagePath, PackageManagerSavePackageOptions()));
		requests.push_back(PackageSaveRequest(firstPackage, firstPackagePath, PackageManagerSavePackageOptions()));
		requests.push_back(PackageSaveRequest(secondPackage, secondPackagePath, PackageManagerSavePackageOptions()));
		B3D_TEST_ASSERT(GetPackageManager().SavePackages(requests).size() == 3)
	}

	GetResources().UnloadAllUnused();

	// Loads the resource, and checks it holds the parts at @p expectedPartIndices and no others
	const auto fnTestLoad = [&](const Vector<u32>& expectedPartIndices)
	{
		const HResource loadedHandle = GetResources().Load(Path(resourcePackagePath.ToString() + "/resource"), ResourceLoadOptions(false));
		const TShared<UnitTestStreamableResource> loadedResource = loadedHandle != nullptr ? B3DRTTICast<UnitTestStreamableResource>(loadedHandle.GetShared()) : nullptr;
		B3D_TEST_ASSERT(loadedResource != nullptr && loadedResource->AssignedStreamingDataCount == (u32)expectedPartIndices.size())
		B3D_TEST_ASSERT(loadedResource != nullptr && loadedResource->Parts.size() == parts.size())
		if(loadedResource == nullptr || loadedResource->Parts.size() != parts.size())
			return;

		for(u32 partIndex = 0; partIndex < (u32)parts.size(); ++partIndex)
		{
			const TShared<MemoryDataStream>& loadedPart = loadedResource->Parts[partIndex];
			const bool isExpected = std::find(expectedPartIndices.begin(), expectedPartIndices.end(), partIndex) != expectedPartIndices.end();
			if(!isExpected)
			{
				B3D_TEST_ASSERT(loadedPart == nullptr)
				continue;
			}

			B3D_TEST_ASSERT(loadedPart != nullptr && loadedPart->Size() == parts[partIndex]->Size())
			if(loadedPart != nullptr && loadedPart->Size() == parts[partIndex]->Size())
				B3D_TEST_ASSERT(memcmp(loadedPart->Data(), parts[partIndex]->Data(), loadedPart->Size()) == 0)
		}
	};

	fnTestLoad({ 0, 1, 2 });
	GetResources().UnloadAllUnused();

	// Without the second package, the resource gets the parts that are there, and nothing is logged
	GetPackageManager().UnloadPackage(secondPackagePath);
	{
		LoggingScope logScope(*this);
		fnTestLoad({ 0, 1 });
	}
}

void ImporterTestSuite::TestStreamingDataNone()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-streaming-data-none-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path withoutStreamingDataPath = Path::Combine(folder, String("without-streaming-data") + Package::kPackageExtension);
	const Path resourcePackagePath = Path::Combine(folder, String("resource") + Package::kPackageExtension);
	const Path streamingDataPackagePath = Path::Combine(folder, String("streaming-data") + Package::kPackageExtension);
	ScopeGuard unloadPackages([&]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(withoutStreamingDataPath);
		GetPackageManager().UnloadPackage(resourcePackagePath);
		GetPackageManager().UnloadPackage(streamingDataPackagePath);
	});

	// Loads the resource at @p resourcePath, and checks it gets no StreamingData, with an error
	const auto fnTestLoadWithoutBulkData = [this](const Path& resourcePath)
	{
		LoggingScope logScope(*this);
		logScope.ExpectError("No readable streaming data matches the data version");

		const HResource loadedHandle = GetResources().Load(resourcePath, ResourceLoadOptions(false));
		const TShared<UnitTestStreamableResource> loadedResource = loadedHandle != nullptr ? B3DRTTICast<UnitTestStreamableResource>(loadedHandle.GetShared()) : nullptr;
		B3D_TEST_ASSERT(loadedResource != nullptr && loadedResource->LoadStreamingDataCallCount == 1 && loadedResource->AssignedStreamingDataCount == 0)
	};

	// Saved without its StreamingData, which no warning reports
	{
		const HResource resource = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(8, 1) });

		const TShared<Package> package = Package::Create("without-streaming-data");
		package->AddResource(Path("resource"), resource);

		LoggingScope logScope(*this);
		B3D_TEST_ASSERT(GetPackageManager().SavePackage(package, withoutStreamingDataPath, PackageManagerSavePackageOptions()) != nullptr)
	}

	GetResources().UnloadAllUnused();
	fnTestLoadWithoutBulkData(Path(withoutStreamingDataPath.ToString() + "/resource"));
	GetResources().UnloadAllUnused();

	// Saved with its StreamingData in a package that isn't registered when it loads
	{
		const HResource resource = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(8, 2) });

		const TShared<Package> resourcePackage = Package::Create("resource");
		resourcePackage->AddResource(Path("resource"), resource);

		const TShared<Package> streamingDataPackage = Package::Create("streaming-data");
		StreamingData::AddToPackages(*resourcePackage, resource.GetId(), resource->AsInterface<IStreamable>()->CreateStreamingData({}), *streamingDataPackage,
			Path::kBlank);

		Vector<PackageSaveRequest> requests;
		requests.push_back(PackageSaveRequest(resourcePackage, resourcePackagePath, PackageManagerSavePackageOptions()));
		requests.push_back(PackageSaveRequest(streamingDataPackage, streamingDataPackagePath, PackageManagerSavePackageOptions()));
		B3D_TEST_ASSERT(GetPackageManager().SavePackages(requests).size() == 2)
	}

	GetResources().UnloadAllUnused();
	GetPackageManager().UnloadPackage(streamingDataPackagePath);
	fnTestLoadWithoutBulkData(Path(resourcePackagePath.ToString() + "/resource"));
}

void ImporterTestSuite::TestStreamingDataObsolete()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-streaming-data-obsolete-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path resourcePackagePath = Path::Combine(folder, String("resource") + Package::kPackageExtension);
	const Path streamingDataPackagePath = Path::Combine(folder, String("streaming-data") + Package::kPackageExtension);
	ScopeGuard unloadPackages([&]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(resourcePackagePath);
		GetPackageManager().UnloadPackage(streamingDataPackagePath);
	});

	PackageManager& packageManager = GetPackageManager();

	{
		const HResource resource = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(8, 1), CreateStreamingDataTestBytes(8, 2) });

		const TShared<Package> resourcePackage = Package::Create("resource");
		resourcePackage->AddResource(Path("resource"), resource);

		const TShared<Package> streamingDataPackage = Package::Create("streaming-data");
		StreamingData::AddToPackages(*resourcePackage, resource.GetId(), resource->AsInterface<IStreamable>()->CreateStreamingData({}), *streamingDataPackage,
			Path::kBlank);

		Vector<PackageSaveRequest> requests;
		requests.push_back(PackageSaveRequest(resourcePackage, resourcePackagePath, PackageManagerSavePackageOptions()));
		requests.push_back(PackageSaveRequest(streamingDataPackage, streamingDataPackagePath, PackageManagerSavePackageOptions()));
		B3D_TEST_ASSERT(packageManager.SavePackages(requests).size() == 2)
	}

	GetResources().UnloadAllUnused();

	// The resource saved again with a new object, without its StreamingData, which belong to its previous data version
	{
		TShared<Package> changedPackage;
		{
			TUnique<PackageReadLock> readLock;
			packageManager.AcquireReadLock(resourcePackagePath, AcquirePackageReadLockOptions(false), readLock);
			if(readLock != nullptr && readLock->GetPackage() != nullptr)
				changedPackage = readLock->GetPackage()->Clone();
		}

		const TShared<Resource> resource = changedPackage != nullptr ? changedPackage->DeserializeResource(Path("resource")) : nullptr;
		B3D_TEST_ASSERT(resource != nullptr)
		if(resource == nullptr)
			return;

		changedPackage->SetResource(resource);
		B3D_TEST_ASSERT(packageManager.SavePackage(changedPackage, resourcePackagePath, PackageManagerSavePackageOptions()) != nullptr)
	}

	// It loads without them, and the error counts them
	LoggingScope logScope(*this);
	logScope.ExpectError("2 entries of other versions");

	const HResource loadedHandle = GetResources().Load(Path(resourcePackagePath.ToString() + "/resource"), ResourceLoadOptions(false));
	const TShared<UnitTestStreamableResource> loadedResource = loadedHandle != nullptr ? B3DRTTICast<UnitTestStreamableResource>(loadedHandle.GetShared()) : nullptr;
	B3D_TEST_ASSERT(loadedResource != nullptr && loadedResource->AssignedStreamingDataCount == 0)
}

void ImporterTestSuite::TestStreamingDataFormats()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-streaming-data-formats-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const StreamingDataFormat firstFormat("FirstFormat");
	const StreamingDataFormat secondFormat("SecondFormat");

	const Path resourcePackagePath = Path::Combine(folder, String("resource") + Package::kPackageExtension);
	const Path firstPackagePath = Path::Combine(folder, String("first") + Package::kPackageExtension);
	const Path secondPackagePath = Path::Combine(folder, String("second") + Package::kPackageExtension);
	const Path obsoletePackagePath = Path::Combine(folder, String("obsolete") + Package::kPackageExtension);
	const Vector<StreamingDataFormat> previousFormats = GetResources().GetSupportedStreamingDataFormats();
	ScopeGuard cleanup([&]()
	{
		GetResources().UnloadAllUnused();
		GetResources().SetSupportedStreamingDataFormats(previousFormats);
		for(const Path& packagePath : { resourcePackagePath, firstPackagePath, secondPackagePath, obsoletePackagePath })
			GetPackageManager().UnloadPackage(packagePath);
	});

	// Creates StreamingData for the part at @p partIndex. The seed, which is the value of its first byte, tells which one a load used.
	const auto fnCreateStreamingData = [](u32 partIndex, const StreamingDataFormat& format, u8 seed) -> TShared<StreamingData>
	{
		const TShared<UnitTestStreamingMetaData> metaData = B3DMakeShared<UnitTestStreamingMetaData>(partIndex);
		metaData->Format = format;

		const TShared<UnitTestStreamingData> streamingData = UnitTestStreamingData::CreateShared(metaData, CreateStreamingDataTestBytes(16, seed));
		streamingData->SetId(UUIDGenerator::GenerateRandom());
		streamingData->SetName("Part" + ToString(partIndex));
		return streamingData;
	};

	// Part 0 is in every format, part 1 in the generic and second, part 2 only in the generic, and part 3 only in the first
	UUID resourceId;
	UUID firstFormatId;
	{
		const HResource resource = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(16, 0), CreateStreamingDataTestBytes(16, 0),
			CreateStreamingDataTestBytes(16, 0), CreateStreamingDataTestBytes(16, 0) });
		resourceId = resource.GetId();

		const TShared<Package> resourcePackage = Package::Create("resource");
		resourcePackage->AddResource(Path("resource"), resource);
		StreamingData::AddToPackages(*resourcePackage, resourceId, { fnCreateStreamingData(0, StreamingDataFormat(), 10), fnCreateStreamingData(1, StreamingDataFormat(), 11),
			fnCreateStreamingData(2, StreamingDataFormat(), 12) }, *resourcePackage, Path("Generic"));

		const TShared<StreamingData> firstFormatStreamingData = fnCreateStreamingData(0, firstFormat, 20);
		firstFormatId = firstFormatStreamingData->GetId();

		const TShared<Package> firstPackage = Package::Create("first");
		StreamingData::AddToPackages(*resourcePackage, resourceId, { firstFormatStreamingData, fnCreateStreamingData(3, firstFormat, 23) }, *firstPackage, Path::kBlank);

		const TShared<Package> secondPackage = Package::Create("second");
		StreamingData::AddToPackages(*resourcePackage, resourceId, { fnCreateStreamingData(0, secondFormat, 30), fnCreateStreamingData(1, secondFormat, 31) }, *secondPackage, Path::kBlank);

		// The same resource with another data version, whose StreamingData in a supported format must not replace the current one
		const TShared<Package> obsoleteResourcePackage = Package::Create("obsolete-resource");
		obsoleteResourcePackage->AddResource(Path("resource"), resource);
		B3D_TEST_ASSERT(obsoleteResourcePackage->GetResourceMetaData(resourceId)->DataVersion != resourcePackage->GetResourceMetaData(resourceId)->DataVersion)

		const TShared<Package> obsoletePackage = Package::Create("obsolete");
		StreamingData::AddToPackages(*obsoleteResourcePackage, resourceId, { fnCreateStreamingData(2, firstFormat, 42) }, *obsoletePackage, Path::kBlank);

		Vector<PackageSaveRequest> requests;
		requests.push_back(PackageSaveRequest(resourcePackage, resourcePackagePath, PackageManagerSavePackageOptions()));
		requests.push_back(PackageSaveRequest(firstPackage, firstPackagePath, PackageManagerSavePackageOptions()));
		requests.push_back(PackageSaveRequest(secondPackage, secondPackagePath, PackageManagerSavePackageOptions()));
		requests.push_back(PackageSaveRequest(obsoletePackage, obsoletePackagePath, PackageManagerSavePackageOptions()));
		B3D_TEST_ASSERT(GetPackageManager().SavePackages(requests).size() == 4)
	}

	GetResources().UnloadAllUnused();

	// The package files store the format and name of their StreamingData
	for(const Path& packagePath : { resourcePackagePath, firstPackagePath, secondPackagePath, obsoletePackagePath })
		GetPackageManager().UnloadPackage(packagePath);

	GetPackageManager().LoadPackages(folder);
	{
		const TShared<const PackageResourceMetaData> entry = GetPackageManager().GetResourceMetaData(firstFormatId);
		const TShared<const StreamingMetaData> metaData = entry != nullptr ? B3DRTTICast<StreamingMetaData>(entry->ResourceMetaData) : nullptr;
		B3D_TEST_ASSERT(metaData != nullptr && metaData->Format == firstFormat && entry->GetResourceName() == "Part0")
	}

	// Loads the resource with the given formats supported, and checks the first byte of each part. Zero stands for a part that is missing.
	const auto fnTestLoad = [&](const Vector<StreamingDataFormat>& supportedFormats, const Vector<u32>& expectedFirstBytes)
	{
		GetResources().SetSupportedStreamingDataFormats(supportedFormats);

		LoggingScope logScope(*this);
		if(std::find(expectedFirstBytes.begin(), expectedFirstBytes.end(), 0u) != expectedFirstBytes.end())
			logScope.ExpectError("1 of its parts, such as 'Part3', are only stored in formats that aren't supported");

		{
			const HResource loadedHandle = GetResources().Load(Path(resourcePackagePath.ToString() + "/resource"), ResourceLoadOptions(false));
			const TShared<UnitTestStreamableResource> loadedResource = loadedHandle != nullptr ? B3DRTTICast<UnitTestStreamableResource>(loadedHandle.GetShared()) : nullptr;
			B3D_TEST_ASSERT(loadedResource != nullptr)
			if(loadedResource == nullptr)
				return;

			Vector<u32> firstBytes;
			for(const TShared<MemoryDataStream>& part : loadedResource->Parts)
				firstBytes.push_back(part != nullptr ? part->Data()[0] : 0);

			B3D_TEST_ASSERT(firstBytes == expectedFirstBytes)
		}

		B3D_TEST_ASSERT(UnloadUnusedResources({ resourceId }))
	};

	fnTestLoad({ firstFormat, secondFormat }, { 20, 31, 12, 23 });
	fnTestLoad({ secondFormat, firstFormat }, { 30, 31, 12, 23 });
	fnTestLoad({ firstFormat }, { 20, 11, 12, 23 });
	fnTestLoad({ secondFormat }, { 30, 31, 12, 0 });
	fnTestLoad({}, { 10, 11, 12, 0 });
}

void ImporterTestSuite::TestStreamingDataTwoResources()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-streaming-data-two-resources-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("package") + Package::kPackageExtension);
	ScopeGuard unloadPackage([&packagePath]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packagePath);
	});

	const Vector<TShared<MemoryDataStream>> firstParts = { CreateStreamingDataTestBytes(8, 1), CreateStreamingDataTestBytes(16, 2) };
	const Vector<TShared<MemoryDataStream>> secondParts = { CreateStreamingDataTestBytes(24, 3) };

	// Both in one package, each with its StreamingData in a folder of its own
	{
		const HResource firstResource = UnitTestStreamableResource::Create(firstParts);
		const HResource secondResource = UnitTestStreamableResource::Create(secondParts);

		const TShared<Package> package = Package::Create("package");
		package->AddResource(Path("first"), firstResource);
		package->AddResource(Path("second"), secondResource);
		StreamingData::AddToPackages(*package, firstResource.GetId(), firstResource->AsInterface<IStreamable>()->CreateStreamingData({}), *package,
			Path("first.StreamingData"));
		StreamingData::AddToPackages(*package, secondResource.GetId(), secondResource->AsInterface<IStreamable>()->CreateStreamingData({}), *package,
			Path("second.StreamingData"));

		B3D_TEST_ASSERT(GetPackageManager().SavePackage(package, packagePath, PackageManagerSavePackageOptions()) != nullptr)
	}

	GetResources().UnloadAllUnused();

	// Loads the resource named @p name, and checks it holds @p expectedParts
	const auto fnTestLoad = [this, &packagePath](const String& name, const Vector<TShared<MemoryDataStream>>& expectedParts)
	{
		const HResource loadedHandle = GetResources().Load(Path(packagePath.ToString() + "/" + name), ResourceLoadOptions(false));
		const TShared<UnitTestStreamableResource> loadedResource = loadedHandle != nullptr ? B3DRTTICast<UnitTestStreamableResource>(loadedHandle.GetShared()) : nullptr;
		B3D_TEST_ASSERT(loadedResource != nullptr && loadedResource->AssignedStreamingDataCount == (u32)expectedParts.size())
		B3D_TEST_ASSERT(loadedResource != nullptr && loadedResource->Parts.size() == expectedParts.size())
		if(loadedResource == nullptr || loadedResource->Parts.size() != expectedParts.size())
			return;

		for(u32 partIndex = 0; partIndex < (u32)expectedParts.size(); ++partIndex)
		{
			const TShared<MemoryDataStream>& loadedPart = loadedResource->Parts[partIndex];
			B3D_TEST_ASSERT(loadedPart != nullptr && loadedPart->Size() == expectedParts[partIndex]->Size())
			if(loadedPart != nullptr && loadedPart->Size() == expectedParts[partIndex]->Size())
				B3D_TEST_ASSERT(memcmp(loadedPart->Data(), expectedParts[partIndex]->Data(), loadedPart->Size()) == 0)
		}
	};

	fnTestLoad("first", firstParts);
	fnTestLoad("second", secondParts);
}

void ImporterTestSuite::TestStreamingDataLoadOperation()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-streaming-data-load-operation-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path resourcePackagePath = Path::Combine(folder, String("resource") + Package::kPackageExtension);
	const Path streamingDataPackagePath = Path::Combine(folder, String("streaming-data") + Package::kPackageExtension);
	const Path dependantPackagePath = Path::Combine(folder, String("dependant") + Package::kPackageExtension);
	const Path resourcePath(resourcePackagePath.ToString() + "/resource");
	const Path dependantPath(dependantPackagePath.ToString() + "/dependant");

	UUID resourceId;
	const auto fnUnload = [this, &resourceId]() { B3D_TEST_ASSERT(UnloadUnusedResources({ resourceId })) };

	ScopeGuard cleanup([&]()
	{
		UnitTestStreamableResource::sOnLoadStreamingData = nullptr;
		fnUnload();
		GetPackageManager().UnloadPackage(dependantPackagePath);
		GetPackageManager().UnloadPackage(resourcePackagePath);
		GetPackageManager().UnloadPackage(streamingDataPackagePath);
	});

	PackageManager& packageManager = GetPackageManager();
	const TShared<MemoryDataStream> part = CreateStreamingDataTestBytes(300 * 1024, 1);
	{
		const HResource resource = UnitTestStreamableResource::Create({ part });
		resourceId = resource.GetId();

		const TShared<Package> resourcePackage = Package::Create("resource");
		resourcePackage->AddResource(Path("resource"), resource);

		const TShared<Package> streamingDataPackage = Package::Create("streaming-data");
		StreamingData::AddToPackages(*resourcePackage, resourceId, resource->AsInterface<IStreamable>()->CreateStreamingData({}), *streamingDataPackage, Path::kBlank);

		B3D_TEST_ASSERT(packageManager.SavePackage(resourcePackage, resourcePackagePath, PackageManagerSavePackageOptions()) != nullptr)
		B3D_TEST_ASSERT(packageManager.SavePackage(streamingDataPackage, streamingDataPackagePath, PackageManagerSavePackageOptions()) != nullptr)

		const HResource dependant = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(8, 1) });
		B3DRTTICast<UnitTestStreamableResource>(dependant.GetShared())->Dependency = resource;
		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(dependant, folder, "dependant"))
	}

	fnUnload();

	// An asynchronous load returns while the package of the StreamingData is locked for writing, and finishes once it isn't
	{
		TUnique<PackageWriteLock> writeLock;
		B3D_TEST_ASSERT(packageManager.AcquireWriteLock(streamingDataPackagePath, AcquirePackageWriteLockOptions(), writeLock) == AcquirePackageLockResult::Acquired)

		// On another thread, so that the test fails instead of hanging if the load waits before it returns
		HResource resource;
		SignalEvent loadReturned;
		std::thread loadThread([&]()
		{
			resource = GetResources().Load(resourcePath, ResourceLoadOptions(true, false));
			loadReturned.Signal();
		});

		const bool isLoadReturned = loadReturned.WaitFor(std::chrono::seconds(10));
		B3D_TEST_ASSERT(isLoadReturned && !resource.IsLoaded(false) && GetResources().GetLoadProgress(resource) == 0.0f)

		writeLock = nullptr;
		loadThread.join();
		resource.BlockUntilLoaded(false);
		B3D_TEST_ASSERT(resource.IsLoaded(false) && GetResources().GetLoadProgress(resource) == 1.0f)
	}

	fnUnload();

	// While the operation is open, neither the resource nor the one that depends on it is loaded, and both of its packages stay locked
	{
		TAsyncOp<Result> heldOperation;
		SignalEvent loadStarted;
		UnitTestStreamableResource::sOnLoadStreamingData = [&](const UUID& id)
		{
			if(id == resourceId)
			{
				loadStarted.Signal();
				return heldOperation;
			}

			TAsyncOp<Result> completedOperation;
			completedOperation.CompleteOperation(Result::Success());
			return completedOperation;
		};

		const HResource dependant = GetResources().Load(dependantPath, ResourceLoadOptions(true, true));
		B3D_TEST_ASSERT(loadStarted.WaitFor(std::chrono::seconds(10)))

		const HResource resource = GetResources().GetOrCreateResourceHandle(resourceId);
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		B3D_TEST_ASSERT(!dependant.IsLoaded(false) && !resource.IsLoaded(false))

		for(const Path& packagePath : { resourcePackagePath, streamingDataPackagePath })
		{
			TUnique<PackageWriteLock> writeLock;
			B3D_TEST_ASSERT(packageManager.AcquireWriteLock(packagePath, AcquirePackageWriteLockOptions(false, false), writeLock) == AcquirePackageLockResult::NotAcquiredReadLockHeld)
		}

		heldOperation.CompleteOperation(Result::Success());
		dependant.BlockUntilLoaded(false);
		UnitTestStreamableResource::sOnLoadStreamingData = nullptr;

		B3D_TEST_ASSERT(dependant.IsLoaded(false) && resource.IsLoaded(false))
		for(const Path& packagePath : { resourcePackagePath, streamingDataPackagePath })
		{
			TUnique<PackageWriteLock> writeLock;
			B3D_TEST_ASSERT(packageManager.AcquireWriteLock(packagePath, AcquirePackageWriteLockOptions(), writeLock) == AcquirePackageLockResult::Acquired)
		}
	}

	fnUnload();

	// Loads the resource, and checks it holds its part
	const auto fnTestLoad = [&]()
	{
		const HResource resource = GetResources().Load(resourcePath, ResourceLoadOptions(false, false));
		const TShared<UnitTestStreamableResource> loadedResource = resource != nullptr ? B3DRTTICast<UnitTestStreamableResource>(resource.GetShared()) : nullptr;
		B3D_TEST_ASSERT(loadedResource != nullptr && loadedResource->Parts.size() == 1 && loadedResource->Parts[0] != nullptr)
		if(loadedResource == nullptr || loadedResource->Parts.size() != 1 || loadedResource->Parts[0] == nullptr)
			return;

		const TShared<MemoryDataStream>& loadedPart = loadedResource->Parts[0];
		B3D_TEST_ASSERT(loadedPart->Size() == part->Size() && memcmp(loadedPart->Data(), part->Data(), part->Size()) == 0)
	};

	// If the operation fails, so does the load, and the handle holds no resource. Loading again works, and the handle gets the resource.
	{
		UnitTestStreamableResource::sOnLoadStreamingData = [](const UUID&)
		{
			TAsyncOp<Result> failedOperation;
			failedOperation.CompleteOperation(Result::Fail("Test failure."));
			return failedOperation;
		};

		HResource resource;
		{
			LoggingScope logScope(*this);
			logScope.ExpectError("Its bulk data failed to load: Test failure.");

			resource = GetResources().Load(resourcePath, ResourceLoadOptions(false, false));
		}

		UnitTestStreamableResource::sOnLoadStreamingData = nullptr;

		B3D_TEST_ASSERT(resource != nullptr && !resource.IsLoaded(false))
		B3D_TEST_ASSERT(!GetResources().IsLoaded(resourceId))

		fnTestLoad();
		B3D_TEST_ASSERT(resource.IsLoaded(false))
	}

	fnUnload();

	// So does a load whose StreamingData can't be read, because their file ends too early
	{
		const auto fnWriteStreamingDataPackageFile = [&streamingDataPackagePath](const Vector<u8>& bytes, size_t byteCount)
		{
			const TShared<DataStream> stream = FileSystem::CreateAndOpenFile(streamingDataPackagePath);
			stream->Write(bytes.data(), byteCount);
			stream->Close();
		};

		const Vector<u8> fileBytes = ReadFileBytes(streamingDataPackagePath);
		fnWriteStreamingDataPackageFile(fileBytes, fileBytes.size() / 2);
		{
			LoggingScope logScope(*this);
			logScope.ExpectError("Cannot read streaming data");
			logScope.ExpectError("Its bulk data failed to load");

			const HResource resource = GetResources().Load(resourcePath, ResourceLoadOptions(false, false));
			B3D_TEST_ASSERT(resource != nullptr && !resource.IsLoaded(false))
		}

		fnWriteStreamingDataPackageFile(fileBytes, fileBytes.size());
		fnTestLoad();
	}
}

void ImporterTestSuite::TestStreamingDataLoadDuringSaves()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-streaming-data-load-during-saves-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	struct State
	{
		UUID ResourceId;
		Path ResourcePackagePath;
		Path StreamingDataPackagePath; /**< Same as ResourcePackagePath if one package holds both. */
		std::atomic<bool> IsSaveFinished { false };
		std::atomic<u32> FinishedThreadCount { 0 };
		std::atomic<u32> FailedSaveCount { 0 };
		std::atomic<u32> LoadCount { 0 };
		std::atomic<u32> InvalidLoadCount { 0 };
	};

	// Saves a version of the resource whose parts are all filled with @p value. Returns true if the save succeeded.
	const auto fnTrySave = [](const State& state, u8 value)
	{
		Vector<TShared<MemoryDataStream>> parts;
		for(u32 byteCount : { 16, 300 * 1024, 5000 })
		{
			parts.push_back(B3DMakeShared<MemoryDataStream>(byteCount));
			memset(parts.back()->Data(), value, byteCount);
		}

		const TShared<UnitTestStreamableResource> resource = UnitTestStreamableResource::CreateShared(parts);
		resource->SetId(state.ResourceId);

		const bool isSharedPackage = state.ResourcePackagePath == state.StreamingDataPackagePath;
		const TShared<Package> resourcePackage = Package::Create("resource");
		const TShared<Package> streamingDataPackage = isSharedPackage ? resourcePackage : Package::Create("streaming-data");
		resourcePackage->AddResource(Path("resource"), resource);
		StreamingData::AddToPackages(*resourcePackage, state.ResourceId, resource->CreateStreamingData(StreamingData::CreatePackageEntryList(state.ResourceId)),
			*streamingDataPackage, Path("StreamingData"));

		Vector<PackageSaveRequest> requests;
		requests.push_back(PackageSaveRequest(resourcePackage, state.ResourcePackagePath, PackageManagerSavePackageOptions()));
		if(!isSharedPackage)
			requests.push_back(PackageSaveRequest(streamingDataPackage, state.StreamingDataPackagePath, PackageManagerSavePackageOptions()));

		return GetPackageManager().SavePackages(requests).size() == requests.size();
	};

	// Loads the resource on two threads while a third saves it. Returns false if a thread hung.
	const auto fnTestLoads = [&](const Path& resourcePackagePath, const Path& streamingDataPackagePath)
	{
		const TShared<State> state = B3DMakeShared<State>();
		state->ResourceId = UUIDGenerator::GenerateRandom();
		state->ResourcePackagePath = resourcePackagePath;
		state->StreamingDataPackagePath = streamingDataPackagePath;
		B3D_TEST_ASSERT(fnTrySave(*state, 0))

		Vector<std::thread> threads;
		threads.emplace_back([state, fnTrySave]()
		{
			for(u32 version = 1; version <= 30; ++version)
			{
				if(!fnTrySave(*state, (u8)version))
					state->FailedSaveCount.fetch_add(1);
			}

			state->IsSaveFinished.store(true);
			state->FinishedThreadCount.fetch_add(1);
		});

		for(bool isAsynchronous : { false, true })
		{
			threads.emplace_back([state, isAsynchronous]()
			{
				while(!state->IsSaveFinished.load())
				{
					// Releasing the last handle unloads the resource, so most iterations load it again
					const HResource handle = GetResources().Load(state->ResourceId, ResourceLoadOptions(isAsynchronous, false, false));
					handle.BlockUntilLoaded(false);

					const TShared<UnitTestStreamableResource> resource = handle != nullptr ? B3DRTTICast<UnitTestStreamableResource>(handle.GetShared()) : nullptr;
					bool isValid = resource != nullptr && resource->Parts.size() == 3 && resource->Parts[0] != nullptr;
					for(u32 partIndex = 0; isValid && partIndex < 3; ++partIndex)
					{
						const TShared<MemoryDataStream>& part = resource->Parts[partIndex];
						const u8 expectedValue = resource->Parts[0]->Data()[0];
						isValid = part != nullptr && std::all_of(part->Data(), part->Data() + part->Size(), [expectedValue](u8 value) { return value == expectedValue; });
					}

					state->LoadCount.fetch_add(1);
					if(!isValid)
						state->InvalidLoadCount.fetch_add(1);
				}

				state->FinishedThreadCount.fetch_add(1);
			});
		}

		// ResourceListenerManager holds a handle to each loaded resource until its next update
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		while(state->FinishedThreadCount.load() != threads.size() && std::chrono::steady_clock::now() < deadline)
		{
			ResourceListenerManager::Instance().Update();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}

		const bool allFinished = JoinThreadsUnlessHung(threads, state->FinishedThreadCount);
		B3D_TEST_ASSERT(allFinished)
		if(!allFinished)
			return false;

		B3D_TEST_ASSERT(state->FailedSaveCount.load() == 0)
		B3D_TEST_ASSERT(state->LoadCount.load() > 0 && state->InvalidLoadCount.load() == 0)

		ResourceListenerManager::Instance().Update();
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(resourcePackagePath);
		GetPackageManager().UnloadPackage(streamingDataPackagePath);
		return true;
	};

	const Path sharedPackagePath = Path::Combine(folder, String("shared") + Package::kPackageExtension);
	const Path resourcePackagePath = Path::Combine(folder, String("resource") + Package::kPackageExtension);
	const Path streamingDataPackagePath = Path::Combine(folder, String("streaming-data") + Package::kPackageExtension);
	if(fnTestLoads(sharedPackagePath, sharedPackagePath))
		fnTestLoads(resourcePackagePath, streamingDataPackagePath);
}

void ImporterTestSuite::TestStreamingDataReadSourceBytes()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-streaming-data-read-source-bytes-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path firstPath = Path::Combine(folder, Path("first.bin"));
	const Path secondPath = Path::Combine(folder, Path("second.bin"));
	const Path missingPath = Path::Combine(folder, Path("missing.bin"));

	// Creates a file whose bytes don't repeat at a fixed distance, so that a read from a wrong offset is noticed. Returns the bytes.
	const auto fnCreateFile = [](const Path& path, u32 byteCount, u32 seed)
	{
		Vector<u8> bytes(byteCount);
		for(u32 byteIndex = 0; byteIndex < byteCount; ++byteIndex)
			bytes[byteIndex] = (u8)((byteIndex * 2654435761u + seed) >> 24);

		const TShared<DataStream> stream = FileSystem::CreateAndOpenFile(path);
		stream->Write(bytes.data(), bytes.size());
		stream->Close();
		return bytes;
	};

	constexpr u32 kFirstByteCount = 2 * 1024 * 1024 + 123;
	constexpr u32 kSecondByteCount = 5000;
	const Vector<u8> firstBytes = fnCreateFile(firstPath, kFirstByteCount, 1);
	const Vector<u8> secondBytes = fnCreateFile(secondPath, kSecondByteCount, 2);

	const auto fnCreateSource = [](const Path& path, u64 offset, u32 byteCount)
	{
		return StreamingDataSource(StreamingDataPackageEntry(UUIDGenerator::GenerateRandom(), "", nullptr, UUID::kEmpty), StreamingDataLocation(path, offset, byteCount));
	};

	const auto fnCheckBytes = [&](const StreamingDataSource& source, const TShared<MemoryDataStream>& bytes)
	{
		const StreamingDataLocation& location = source.Location;
		const Vector<u8>& fileBytes = location.FilePath == firstPath ? firstBytes : secondBytes;
		B3D_TEST_ASSERT(bytes != nullptr && bytes->Size() == location.ByteCount)
		if(bytes != nullptr && bytes->Size() == location.ByteCount && location.ByteCount != 0)
			B3D_TEST_ASSERT(memcmp(bytes->Data(), fileBytes.data() + location.Offset, location.ByteCount) == 0)
	};

	// Ranges below and above 256 KiB, from both files in turn, one of them empty, one at an unaligned offset, and one that ends with its file
	{
		const Vector<StreamingDataSource> sources =
		{
			fnCreateSource(firstPath, 512, 100),
			fnCreateSource(secondPath, 1024, 2000),
			fnCreateSource(firstPath, 4096, 300 * 1024),
			fnCreateSource(secondPath, 0, 0),
			fnCreateSource(firstPath, 13, 777),
			fnCreateSource(firstPath, 1024 * 1024, kFirstByteCount - 1024 * 1024)
		};

		const Vector<TShared<MemoryDataStream>> sourceBytes = StreamingData::TryReadSourceBytes(sources);
		B3D_TEST_ASSERT(sourceBytes.size() == sources.size())
		for(u32 sourceIndex = 0; sourceIndex < (u32)sourceBytes.size() && sourceIndex < (u32)sources.size(); ++sourceIndex)
			fnCheckBytes(sources[sourceIndex], sourceBytes[sourceIndex]);

		B3D_TEST_ASSERT(StreamingData::TryReadSourceBytes({}).empty())
	}

	// Ranges that can't be read in full don't affect the others
	{
		const Vector<StreamingDataSource> sources =
		{
			fnCreateSource(firstPath, kFirstByteCount - 10, 20),
			fnCreateSource(firstPath, 512, 100),
			fnCreateSource(firstPath, kFirstByteCount + 4096, 16),
			fnCreateSource(missingPath, 0, 32),
			fnCreateSource(secondPath, 0, kSecondByteCount)
		};

		LoggingScope logScope(*this);
		logScope.ExpectWarning("File doesn't exist");
		logScope.ExpectError("Read 10 of its 20 bytes");
		logScope.ExpectError("Read 0 of its 16 bytes");
		logScope.ExpectError("Read 0 of its 32 bytes");

		const Vector<TShared<MemoryDataStream>> sourceBytes = StreamingData::TryReadSourceBytes(sources);
		B3D_TEST_ASSERT(sourceBytes.size() == sources.size())
		if(sourceBytes.size() == sources.size())
		{
			B3D_TEST_ASSERT(sourceBytes[0] == nullptr && sourceBytes[2] == nullptr && sourceBytes[3] == nullptr)
			fnCheckBytes(sources[1], sourceBytes[1]);
			fnCheckBytes(sources[4], sourceBytes[4]);
		}
	}

	// No file stays open
	B3D_TEST_ASSERT(CanOpenForWriting(firstPath) && CanOpenForWriting(secondPath))
}

void ImporterTestSuite::TestStreamingDataAddToPackagesRejects()
{
	const HResource resource = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(8, 1), CreateStreamingDataTestBytes(8, 2) });
	const Vector<TShared<StreamingData>> streamingData = resource->AsInterface<IStreamable>()->CreateStreamingData({});

	const TShared<Package> resourcePackage = Package::Create("resource");
	const TShared<Package> streamingDataPackage = Package::Create("streaming-data");

	// An empty list, and a resource without an entry, add nothing
	{
		LoggingScope logScope(*this);
		logScope.ExpectError("None are given");
		logScope.ExpectError("has no entry for the resource");

		StreamingData::AddToPackages(*resourcePackage, resource.GetId(), {}, *streamingDataPackage, Path::kBlank);
		StreamingData::AddToPackages(*resourcePackage, resource.GetId(), streamingData, *streamingDataPackage, Path::kBlank);
	}

	B3D_TEST_ASSERT(streamingDataPackage->GetResourceCount() == 0)

	// StreamingData without meta-data is skipped, and the others are added with the resource's data version
	resourcePackage->AddResource(Path("resource"), resource);

	const TShared<UnitTestStreamingData> withoutMetaData = UnitTestStreamingData::CreateShared(nullptr, CreateStreamingDataTestBytes(8, 3));
	withoutMetaData->SetName("WithoutMetaData");

	Vector<TShared<StreamingData>> streamingDataAndOneWithoutMetaData = streamingData;
	streamingDataAndOneWithoutMetaData.push_back(withoutMetaData);
	{
		LoggingScope logScope(*this);
		logScope.ExpectError("It has no streaming meta-data");

		StreamingData::AddToPackages(*resourcePackage, resource.GetId(), streamingDataAndOneWithoutMetaData, *streamingDataPackage, Path::kBlank);
	}

	B3D_TEST_ASSERT(streamingDataPackage->GetResourceCount() == (u32)streamingData.size())
	B3D_TEST_ASSERT(!streamingDataPackage->Contains(withoutMetaData->GetId()))

	const UUID& resourceDataVersion = resourcePackage->GetResourceMetaData(resource.GetId())->DataVersion;
	for(const TShared<StreamingData>& addedStreamingData : streamingData)
	{
		const TShared<StreamingMetaData> metaData = addedStreamingData->GetStreamingMetaData();
		const TShared<const PackageResourceMetaData> entry = streamingDataPackage->GetResourceMetaData(addedStreamingData->GetId());
		B3D_TEST_ASSERT(entry != nullptr && entry->ParentId == resource.GetId() && entry->ParentDataVersion == resourceDataVersion)
		B3D_TEST_ASSERT(entry != nullptr && metaData != nullptr && entry->ResourceMetaData == metaData)
	}
}

void ImporterTestSuite::TestStreamingDataPackageEntryList()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-streaming-data-information-list-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("package") + Package::kPackageExtension);
	ScopeGuard unloadPackage([&packagePath]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packagePath);
	});

	// A resource with two StreamingData and a subresource that isn't StreamingData
	const HResource resource = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(8, 1), CreateStreamingDataTestBytes(8, 2) });
	const HStringTable table = StringTable::Create();
	const Vector<TShared<StreamingData>> streamingData = resource->AsInterface<IStreamable>()->CreateStreamingData({});

	const TShared<Package> package = Package::Create("package");
	package->AddResource(Path("resource"), resource);
	package->AddResource(Path("table"), table, resource.GetId(), package->GetResourceMetaData(resource.GetId())->DataVersion);
	StreamingData::AddToPackages(*package, resource.GetId(), streamingData, *package, Path("resource.StreamingData"));
	B3D_TEST_ASSERT(GetPackageManager().SavePackage(package, packagePath, PackageManagerSavePackageOptions()) != nullptr)

	Vector<UUID> expectedIds;
	for(const TShared<StreamingData>& entry : streamingData)
		expectedIds.push_back(entry->GetId());

	std::sort(expectedIds.begin(), expectedIds.end());
	B3D_TEST_ASSERT(CreateSortedStreamingDataIdList(resource.GetId()) == expectedIds)

	// Each comes with the meta-data its registered package's entry holds
	for(const StreamingDataPackageEntry& streamingDataPackageEntry : StreamingData::CreatePackageEntryList(resource.GetId()))
	{
		const TShared<const PackageResourceMetaData> entry = GetPackageManager().GetResourceMetaData(streamingDataPackageEntry.Id);
		B3D_TEST_ASSERT(entry != nullptr && entry->ResourceMetaData == streamingDataPackageEntry.MetaData)
	}

	B3D_TEST_ASSERT(StreamingData::CreatePackageEntryList(table.GetId()).empty())
	B3D_TEST_ASSERT(StreamingData::CreatePackageEntryList(UUIDGenerator::GenerateRandom()).empty())
}

void ImporterTestSuite::TestPackageHasStreamingDataFlag()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-has-streaming-data-flag-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const HTexture texture = Texture::Create(TextureCreateInformation::Create2D(PF_RGBA8, 4, 4));
	const HResource streamableResource = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(8, 1) });
	const HStringTable table = StringTable::Create();

	const TShared<Package> package = Package::Create("package");
	package->AddResource(Path("texture"), texture);
	package->AddResource(Path("streamable"), streamableResource);
	package->AddResource(Path("table"), table);
	package->AddResource(Path("folder"), TShared<Resource>());
	package->SetResource(table.GetShared());

	// Checks only the texture and the streamable resource have the flag
	const auto fnTestFlags = [this](const Package& package)
	{
		const auto fnHasFlag = [&package](const char* path)
		{
			const TShared<const PackageResourceMetaData> metaData = package.GetResourceMetaData(Path(path));
			return metaData != nullptr && metaData->Flags.IsSet(PackageResourceFlag::HasStreamingData);
		};

		B3D_TEST_ASSERT(fnHasFlag("texture") && fnHasFlag("streamable"))
		B3D_TEST_ASSERT(!fnHasFlag("table") && !fnHasFlag("folder"))
	};

	fnTestFlags(*package);

	// The flag is stored in the file
	const Path packagePath = Path::Combine(folder, String("package") + Package::kPackageExtension);
	B3D_TEST_ASSERT(SavePackageToFile(*package, packagePath, SavePackageOptions()))

	const TShared<Package> loadedPackage = Package::Load(packagePath);
	B3D_TEST_ASSERT(loadedPackage != nullptr)
	if(loadedPackage != nullptr)
		fnTestFlags(*loadedPackage);
}

void ImporterTestSuite::TestGpuResourceDataAccess()
{
	using Access = GpuResourceData::Access;

	const TShared<PixelData> pixels = PixelData::Create(4, 4, 1, PF_RGBA8);
	B3D_TEST_ASSERT(pixels->Lock(Access::Write))
	memset(pixels->GetData(), 0x55, pixels->GetSize());
	pixels->Unlock();

	{
		const TShared<PixelData> destination = PixelData::Create(2, 2, 1, PF_RGBA8);
		B3D_TEST_ASSERT(destination->Lock(Access::Read))

		LoggingScope logScope(*this);
		logScope.ExpectError("GpuResourceData::");
		*destination = *pixels;
		destination->Unlock();

		B3D_TEST_ASSERT(destination->GetData() == pixels->GetData() && destination->GetSize() == pixels->GetSize())
	}

	{
		const TShared<PixelData> destination = PixelData::Create(2, 2, 1, PF_RGBA8);
		B3D_TEST_ASSERT(destination->Lock(Access::Write))

		LoggingScope logScope(*this);
		logScope.ExpectError("GpuResourceData::");
		destination->FreeInternalBuffer();
		destination->Unlock();

		B3D_TEST_ASSERT(destination->GetData() == nullptr)
	}

	const TShared<MeshData> geometry = CreateStreamingTestMeshData(3, 3, IT_32BIT, { 0 });
	const TShared<MorphShapeDeltas> deltas = MorphShapeDeltas::Create(3, 0, 1);

	const GpuResourceData* inputs[] = { pixels.get(), geometry.get(), deltas.get() };
	for(const GpuResourceData* data : inputs)
	{
		B3D_TEST_ASSERT(data->Lock(Access::Read))
		B3D_TEST_ASSERT(data->Lock(Access::Read))
		B3D_TEST_ASSERT(!data->Lock(Access::Write))
		data->Unlock();
		B3D_TEST_ASSERT(data->IsLocked() && !data->Lock(Access::Write))
		data->Unlock();

		B3D_TEST_ASSERT(data->Lock(Access::Write))
		B3D_TEST_ASSERT(!data->Lock(Access::Read) && !data->Lock(Access::Write))
		data->Unlock();
		B3D_TEST_ASSERT(!data->IsLocked())
	}

	TextureCreateInformation textureInformation = TextureCreateInformation::CreateFromPixelData(*pixels);
	textureInformation.Usage |= TextureUsageFlag::CPUCached;
	const HTexture texture = Texture::Create(textureInformation, pixels);
	B3D_TEST_ASSERT(texture->GetCachedData() == pixels)

	const TShared<PixelData> replacement = texture->GetProperties().AllocBuffer(0, 0);
	memset(replacement->GetData(), 0xAA, replacement->GetSize());
	texture->WriteData(replacement).BlockUntilComplete(false);

	B3D_TEST_ASSERT(texture->GetCachedData() == replacement && pixels->GetData()[0] == 0x55)
	B3D_TEST_ASSERT(!pixels->IsLocked() && !replacement->IsLocked())

	const TShared<PixelData> pixelReadback = texture->GetProperties().AllocBuffer(0, 0);
	texture->ReadData(pixelReadback).BlockUntilComplete(false);
	B3D_TEST_ASSERT(!pixelReadback->IsLocked() && pixelReadback->GetData()[0] == 0xAA)

	const HMesh mesh = Mesh::Create(3, 3, geometry->GetVertexDescription(), MeshFlag::Static | MeshFlag::KeepCPUCopy);
	B3D_TEST_ASSERT(!mesh->GetCachedData() && !mesh->GetCachedMorphShapeDeltas())

	B3D_TEST_ASSERT(geometry->Lock(Access::Read))
	mesh->WriteData(geometry).BlockUntilComplete(false);
	B3D_TEST_ASSERT(geometry->IsLocked())
	geometry->Unlock();

	B3D_TEST_ASSERT(mesh->GetCachedData() == geometry && !geometry->IsLocked())

	const TShared<MeshData> nextGeometry = CreateStreamingTestMeshData(3, 3, IT_32BIT, { 0 });
	mesh->WriteData(nextGeometry).BlockUntilComplete(false);
	B3D_TEST_ASSERT(mesh->GetCachedData() == nextGeometry && !nextGeometry->IsLocked())

	const TShared<MeshData> meshReadback = mesh->AllocBuffer();
	mesh->ReadData(meshReadback).BlockUntilComplete(false);
	B3D_TEST_ASSERT(!meshReadback->IsLocked())
}

void ImporterTestSuite::TestTextureStreamingDataSaveAndLoad()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-texture-streaming-data-save-load-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const String name = "texture";
	const Path packagePath = Path::Combine(folder, name + Package::kPackageExtension);
	const Path resourcePath(packagePath.ToString() + "/" + name);
	ScopeGuard unloadPackage([&packagePath]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packagePath);
	});

	// All 10 mip levels of 600x300 RGBA8: mip 0 is 703 KiB, mip 1 176 KiB, and mip 2 (44 KiB) is the first smaller than a GPU page
	TextureCreateInformation createInformation = TextureCreateInformation::Create2D(PF_RGBA8, 600, 300);
	createInformation.MipMapCount = 9;

	UUID textureId;
	Vector<TShared<PixelData>> writtenPixels;
	{
		const HTexture texture = Texture::Create(createInformation);
		textureId = texture.GetId();
		writtenPixels = WriteTexturePattern(*texture);

		// Uncompressed, so the size of the texture's own entry shows whether it holds the pixels
		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(texture, folder, name, ResourceSaveOptions(true, false)))
	}

	GetResources().UnloadAllUnused();

	{
		TUnique<PackageReadLock> packageReadLock;
		B3D_TEST_ASSERT(GetPackageManager().AcquireReadLock(packagePath, AcquirePackageReadLockOptions(), packageReadLock) == AcquirePackageLockResult::Acquired)
		if(packageReadLock == nullptr || packageReadLock->GetPackage() == nullptr)
			return;

		const TShared<Package>& package = packageReadLock->GetPackage();
		const TShared<const PackageResourceMetaData> textureMetaData = package->GetResourceMetaData(textureId);
		B3D_TEST_ASSERT(textureMetaData != nullptr && textureMetaData->Flags.IsSet(PackageResourceFlag::HasStreamingData))
		if(textureMetaData == nullptr)
			return;

		// First mip level and mip level count of each StreamingData, by first mip level
		Map<u32, u32> mipLevelCounts;
		Vector<StreamingDataSource> coarseLevels;
		Vector<StreamingDataSource> fineLevels;
		for(const StreamingDataPackageEntry& streamingDataPackageEntry : StreamingData::CreatePackageEntryList(textureId))
		{
			const TextureStreamingMetaData* const metaData = streamingDataPackageEntry.MetaData->As<TextureStreamingMetaData>();
			B3D_TEST_ASSERT(metaData != nullptr)
			if(metaData == nullptr)
				continue;

			B3D_TEST_ASSERT(metaData->Face == 0 && metaData->PixelFormat == PF_RGBA8)
			B3D_TEST_ASSERT(streamingDataPackageEntry.ParentDataVersion == textureMetaData->DataVersion)
			mipLevelCounts[metaData->FirstMipLevel] = metaData->MipLevelCount;

			const TOptional<StreamingDataLocation> location = package->TryGetStreamingDataLocation(streamingDataPackageEntry.Id);
			B3D_TEST_ASSERT(location.has_value())
			if(location)
			{
				if(metaData->FirstMipLevel == 0)
					fineLevels.emplace_back(streamingDataPackageEntry, *location);
				else
					coarseLevels.emplace_back(streamingDataPackageEntry, *location);
			}

			const TShared<const PackageResourceMetaData> streamingDataMetaData = package->GetResourceMetaData(streamingDataPackageEntry.Id);
			B3D_TEST_ASSERT(streamingDataMetaData != nullptr && streamingDataMetaData->ParentId == textureId)
		}

		const Map<u32, u32> expectedMipLevelCounts = { { 0, 1 }, { 1, 1 }, { 2, 8 } };
		B3D_TEST_ASSERT(mipLevelCounts == expectedMipLevelCounts)
		B3D_TEST_ASSERT(package->GetResourceCount() == 4)

		// The pixels are only in the StreamingData
		const u64 textureByteCount = package->GetResourceSizeInDataStream(textureId);
		B3D_TEST_ASSERT(textureByteCount > 0 && textureByteCount < 4 * 1024)

		// Stream in mip zero after using the coarse levels. Both loads target the same texture.
		const auto fnTestStreamIn = [&](TextureUsageFlags usage)
		{
			TextureCreateInformation information = createInformation;
			information.Usage |= usage;
			const HTexture destination = Texture::Create(information);
			const bool isVirtual = usage.IsSet(TextureUsageFlag::Virtual);

			if(isVirtual)
			{
				// Mip zero alone would leave a hole between it and the coarsest level.
				const TAsyncOp<Result> incomplete = destination->LoadStreamingData(fineLevels, StreamingDataLoadFlag::StreamIn);
				incomplete.BlockUntilComplete(false);
				B3D_TEST_ASSERT(!incomplete.GetReturnValue().IsSuccessful())
			}

			const TAsyncOp<Result> coarse = destination->LoadStreamingData(coarseLevels, StreamingDataLoadFlag::StreamIn | StreamingDataLoadFlag::Blocking);
			coarse.BlockUntilComplete(false);
			B3D_TEST_ASSERT(coarse.GetReturnValue().IsSuccessful())
			if(!coarse.GetReturnValue().IsSuccessful())
				return;

			if(isVirtual)
			{
				GetRenderThread().PostCommand([this, proxy = B3DGetRenderProxy(destination)]
				{
					B3D_TEST_ASSERT(proxy->GetResidentMipLevel() == 1)
					B3D_TEST_ASSERT(!proxy->GetPageTable()->IsCommitted(proxy->GetVirtualLayout()->GetMipLevelPages(0, 0)))
				}, "Check initial virtual texture residency", true);
			}

			const TShared<PixelData> pixels = destination->GetProperties().AllocBuffer(0, 1);
			destination->ReadData(pixels, 0, 1).BlockUntilComplete(false);
			B3D_TEST_ASSERT(memcmp(pixels->GetData(), writtenPixels[1]->GetData(), pixels->GetSize()) == 0)

			if(isVirtual && !fineLevels.empty())
			{
				// A failed read must leave mip zero inaccessible, even if its pages have already been committed.
				Vector<StreamingDataSource> unreadable = fineLevels;
				unreadable.front().Location.Offset += 4 * 1024 * 1024;

				LoggingScope logScope(*this);
				if(!gGpuAsyncUploads)
					logScope.ExpectError("Cannot read streaming data");

				const TAsyncOp<Result> failed = destination->LoadStreamingData(unreadable, StreamingDataLoadFlag::StreamIn);
				failed.BlockUntilComplete(false);
				B3D_TEST_ASSERT(!failed.GetReturnValue().IsSuccessful())

				GetRenderThread().PostCommand([this, proxy = B3DGetRenderProxy(destination)]
				{
					B3D_TEST_ASSERT(proxy->GetResidentMipLevel() == 1)
				}, "Check residency after a failed upload", true);
			}

			const TAsyncOp<Result> fine = destination->LoadStreamingData(fineLevels, StreamingDataLoadFlag::StreamIn);
			fine.BlockUntilComplete(false);
			B3D_TEST_ASSERT(fine.GetReturnValue().IsSuccessful())
			if(!fine.GetReturnValue().IsSuccessful())
				return;

			if(isVirtual)
			{
				GetRenderThread().PostCommand([this, proxy = B3DGetRenderProxy(destination)]
				{
					B3D_TEST_ASSERT(proxy->GetResidentMipLevel() == 0)
					B3D_TEST_ASSERT(proxy->GetPageTable()->IsCommitted(proxy->GetVirtualLayout()->GetMipLevelPages(0, 0)))
				}, "Check extended virtual texture residency", true);
			}

			if(usage.IsSet(TextureUsageFlag::CPUCached))
			{
				for(u32 mipLevel : { 0u, 1u })
				{
					const TShared<PixelData> cached = destination->GetProperties().AllocBuffer(0, mipLevel);
					destination->ReadCachedData(*cached, 0, mipLevel);
					B3D_TEST_ASSERT(memcmp(cached->GetData(), writtenPixels[mipLevel]->GetData(), cached->GetSize()) == 0)
				}
			}

			CheckTextureHoldsPixels(*this, *destination, writtenPixels);
		};

		const TShared<GpuDevice> device = GetApplication().GetPrimaryGpuDevice();
		if(device && device->GetCapabilities().BackendName != "Null")
		{
			fnTestStreamIn(TextureUsageFlag::Default);
			fnTestStreamIn(TextureUsageFlag::CPUCached);
			if(device->GetCapabilities().HasCapability(RSC_VIRTUAL_TEXTURES))
				fnTestStreamIn(TextureUsageFlag::Virtual);
		}
	}

	const auto fnTestLoad = [&](const ResourceLoadOptions& loadOptions)
	{
		HResource loadedHandle = GetResources().Load(resourcePath, loadOptions);
		B3D_TEST_ASSERT(loadedHandle != nullptr)
		if(loadedHandle == nullptr)
			return;

		loadedHandle.BlockUntilLoaded();

		const TShared<Texture> loadedTexture = B3DRTTICast<Texture>(loadedHandle.GetShared());
		B3D_TEST_ASSERT(loadedTexture != nullptr)
		if(loadedTexture != nullptr)
			CheckTextureHoldsPixels(*this, *loadedTexture, writtenPixels);

		loadedHandle = nullptr;
		GetResources().UnloadAllUnused();
	};

	fnTestLoad(ResourceLoadOptions(false));
	fnTestLoad(ResourceLoadOptions(true));
}

void ImporterTestSuite::TestLoadFromPackageWithStreamingData()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-load-next-to-streaming-data-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("package") + Package::kPackageExtension);
	ScopeGuard unloadPackage([&packagePath]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packagePath);
	});

	constexpr u32 kMaterialCount = 4;
	const String parameterName = "gUVOffset";

	TextureCreateInformation createInformation = TextureCreateInformation::Create2D(PF_RGBA8, 300, 300);
	createInformation.MipMapCount = 8;

	Vector<TShared<PixelData>> writtenPixels;
	{
		const TShared<Package> package = Package::Create("package");

		const HTexture texture = Texture::Create(createInformation);
		writtenPixels = WriteTexturePattern(*texture);
		package->AddResource(Path("texture"), texture);
		StreamingData::AddToPackages(*package, texture.GetId(), texture->CreateStreamingData({}), *package, Path("texture.StreamingData"));

		// The values of a material's parameters are a small data block
		for(u32 materialIndex = 0; materialIndex < kMaterialCount; ++materialIndex)
		{
			const HMaterial material = Material::Create(GetBuiltinResources().GetBuiltinShader(BuiltinShader::Standard));
			material->SetVec2(parameterName, Vector2((float)materialIndex, 0.5f));
			package->AddResource(Path("material" + ToString(materialIndex)), material);
		}

		// Uncompressed, so that the resources are deserialized straight from the file
		PackageManagerSavePackageOptions saveOptions;
		saveOptions.Compress = false;
		B3D_TEST_ASSERT(GetPackageManager().SavePackage(package, packagePath, saveOptions) != nullptr)
	}

	GetResources().UnloadAllUnused();

	for(const bool isAsynchronous : { false, true })
	{
		const ResourceLoadOptions loadOptions(isAsynchronous);

		HTexture texture = GetResources().Load<Texture>(Path(packagePath.ToString() + "/texture"), loadOptions);
		Vector<HMaterial> materials;
		for(u32 materialIndex = 0; materialIndex < kMaterialCount; ++materialIndex)
			materials.push_back(GetResources().Load<Material>(Path(packagePath.ToString() + "/material" + ToString(materialIndex)), loadOptions));

		texture.BlockUntilLoaded();
		B3D_TEST_ASSERT(texture.IsLoaded(false))
		if(texture.IsLoaded(false))
			CheckTextureHoldsPixels(*this, *texture, writtenPixels);

		for(u32 materialIndex = 0; materialIndex < kMaterialCount; ++materialIndex)
		{
			const HMaterial& material = materials[materialIndex];
			material.BlockUntilLoaded();

			B3D_TEST_ASSERT(material.IsLoaded(false))
			if(material.IsLoaded(false))
				B3D_TEST_ASSERT(material->GetVec2(parameterName) == Vector2((float)materialIndex, 0.5f))
		}

		texture = nullptr;
		materials.clear();
		GetResources().UnloadAllUnused();
	}
}

void ImporterTestSuite::TestTextureStreamingDataCubemapCpuCached()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-texture-streaming-data-cubemap-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const String name = "cubemap";
	const Path packagePath = Path::Combine(folder, name + Package::kPackageExtension);
	const Path resourcePath(packagePath.ToString() + "/" + name);
	ScopeGuard unloadPackage([&packagePath]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packagePath);
	});

	// Mip 0 of a 128x128 RGBA8 face is exactly a GPU page, so it is stored alone, and the tail starts at mip 1
	TextureCreateInformation createInformation = TextureCreateInformation::Create2D(PF_RGBA8, 128, 128, TextureUsageFlag::Default | TextureUsageFlag::CPUCached);
	createInformation.Type = TEX_TYPE_CUBE_MAP;
	createInformation.MipMapCount = 7;

	Vector<TShared<PixelData>> writtenPixels;
	{
		const HTexture texture = Texture::Create(createInformation);
		writtenPixels = WriteTexturePattern(*texture);

		// Each StreamingData holds its face's levels one after another, as the CPU copy has them
		const Vector<TShared<StreamingData>> streamingData = texture->CreateStreamingData({});
		B3D_TEST_ASSERT(streamingData.size() == 12)
		if(streamingData.size() != 12)
			return;

		for(u32 entryIndex = 0; entryIndex < 12; entryIndex++)
		{
			const TextureStreamingMetaData* const metaData = GetStreamingMetaData<TextureStreamingMetaData>(*streamingData[entryIndex]);
			B3D_TEST_ASSERT(metaData != nullptr)
			if(metaData == nullptr)
				continue;

			const bool isMipTail = entryIndex % 2 == 1;
			B3D_TEST_ASSERT(metaData->Face == entryIndex / 2 && metaData->PixelFormat == PF_RGBA8)
			B3D_TEST_ASSERT(metaData->FirstMipLevel == (isMipTail ? 1 : 0) && metaData->MipLevelCount == (isMipTail ? 7 : 1))
			if(metaData->Face >= 6 || metaData->FirstMipLevel + metaData->MipLevelCount > 8)
				continue;

			const TShared<MemoryDataStream>& bytes = streamingData[entryIndex]->GetData();
			u32 levelOffset = 0;
			for(u32 mipLevel = metaData->FirstMipLevel; mipLevel < metaData->FirstMipLevel + metaData->MipLevelCount; mipLevel++)
			{
				const TShared<PixelData>& levelPixels = writtenPixels[texture->GetProperties().MapToSubresourceIndex(metaData->Face, mipLevel)];
				B3D_TEST_ASSERT(levelOffset + levelPixels->GetSize() <= bytes->Size())
				if(levelOffset + levelPixels->GetSize() > bytes->Size())
					break;

				B3D_TEST_ASSERT(memcmp(bytes->Data() + levelOffset, levelPixels->GetData(), levelPixels->GetSize()) == 0)
				levelOffset += levelPixels->GetSize();
			}

			B3D_TEST_ASSERT(levelOffset == bytes->Size())
		}

		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(texture, folder, name))
	}

	GetResources().UnloadAllUnused();

	// TextureRTTI doesn't serialize the usage, so the loaded texture keeps no CPU copy, but the GPU has every face
	for(bool isAsynchronous : { false, true })
	{
		HResource loadedHandle = GetResources().Load(resourcePath, ResourceLoadOptions(isAsynchronous));
		loadedHandle.BlockUntilLoaded();

		const TShared<Texture> loadedTexture = loadedHandle != nullptr ? B3DRTTICast<Texture>(loadedHandle.GetShared()) : nullptr;
		B3D_TEST_ASSERT(loadedTexture != nullptr)
		if(loadedTexture == nullptr)
			return;

		B3D_TEST_ASSERT(loadedTexture->GetProperties().GetFaceCount() == 6)
		CheckTextureHoldsPixels(*this, *loadedTexture, writtenPixels);

		loadedHandle = nullptr;
		ResourceListenerManager::Instance().Update();
		GetResources().UnloadAllUnused();
	}
}

void ImporterTestSuite::TestTextureStreamingDataConvertsFormat()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-texture-streaming-data-converts-format-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const HTexture texture = Texture::Create(TextureCreateInformation::Create2D(PF_BGRA8, 4, 4, TextureUsageFlag::Default | TextureUsageFlag::CPUCached));

	B3D_TEST_ASSERT(!texture->GetCachedData())

	// Saving an unwritten cached level must not expose uninitialized memory.
	const TShared<PixelData> unwritten = texture->GetProperties().AllocBuffer(0, 0);
	memset(unwritten->GetData(), 0xFF, unwritten->GetSize());
	texture->ReadCachedData(*unwritten, 0, 0);
	B3D_TEST_ASSERT(std::all_of(unwritten->GetData(), unwritten->GetData() + unwritten->GetSize(), [](u8 value) { return value == 0; }))

	// RGBA8 bytes, different for each pixel and spanning the whole byte range
	constexpr u32 kPixelCount = 4 * 4;
	const TShared<MemoryDataStream> bytes = B3DMakeShared<MemoryDataStream>(kPixelCount * 4);
	for(u32 pixelIndex = 0; pixelIndex < kPixelCount; pixelIndex++)
	{
		u8* const pixel = bytes->Data() + pixelIndex * 4;
		pixel[0] = (u8)(pixelIndex * 17);
		pixel[1] = (u8)(255 - pixelIndex * 13);
		pixel[2] = (u8)(pixelIndex * 7 + 2);
		pixel[3] = (u8)(255 - pixelIndex);
	}

	const TShared<TextureStreamingMetaData> metaData = B3DMakeShared<TextureStreamingMetaData>(0, 0, 1, PF_RGBA8);
	const TShared<TextureStreamingData> streamingData = TextureStreamingData::CreateShared(metaData, bytes);
	streamingData->SetId(UUIDGenerator::GenerateRandom());

	const TShared<Package> package = Package::Create("texture");
	package->AddResource(Path("texture"), texture);
	StreamingData::AddToPackages(*package, texture.GetId(), { streamingData }, *package, Path::kBlank);
	B3D_TEST_ASSERT(SavePackageToFile(*package, Path::Combine(folder, String("texture") + Package::kPackageExtension), SavePackageOptions()))

	const TOptional<StreamingDataLocation> location = package->TryGetStreamingDataLocation(streamingData->GetId());
	B3D_TEST_ASSERT(location.has_value())
	if(!location.has_value())
		return;

	// Loads the StreamingData into @p destination, from @p sourceLocation. Returns true if that succeeded.
	const auto fnTryLoad = [&](const HTexture& destination, const StreamingDataLocation& sourceLocation)
	{
		const Vector<StreamingDataSource> sources = { StreamingDataSource(StreamingDataPackageEntry(streamingData->GetId(), "", metaData, UUID::kEmpty), sourceLocation) };
		const TAsyncOp<Result> loadOperation = destination->LoadStreamingData(sources, StreamingDataLoadFlag::Blocking);
		loadOperation.BlockUntilComplete(false);

		return loadOperation.GetReturnValue().IsSuccessful();
	};

	B3D_TEST_ASSERT(fnTryLoad(texture, *location))

	// The CPU copy holds the pixels in BGRA8: blue, green, red and alpha bytes
	const TShared<PixelData> cachedPixels = texture->GetProperties().AllocBuffer(0, 0);
	texture->ReadCachedData(*cachedPixels, 0, 0);
	for(u32 pixelIndex = 0; pixelIndex < kPixelCount; pixelIndex++)
	{
		const u8* const rgbaPixel = bytes->Data() + pixelIndex * 4;
		const u8* const bgraPixel = cachedPixels->GetData() + pixelIndex * 4;
		B3D_TEST_ASSERT(bgraPixel[0] == rgbaPixel[2] && bgraPixel[1] == rgbaPixel[1] && bgraPixel[2] == rgbaPixel[0] && bgraPixel[3] == rgbaPixel[3])
	}

	CheckTextureHoldsPixels(*this, *texture, { cachedPixels });

	// A texture in the format of the StreamingData gets the same bytes, in its CPU copy and on the GPU
	const HTexture sameFormatTexture = Texture::Create(TextureCreateInformation::Create2D(PF_RGBA8, 4, 4, TextureUsageFlag::Default | TextureUsageFlag::CPUCached));
	B3D_TEST_ASSERT(fnTryLoad(sameFormatTexture, *location))

	const TShared<PixelData> sameFormatPixels = sameFormatTexture->GetProperties().AllocBuffer(0, 0);
	sameFormatTexture->ReadCachedData(*sameFormatPixels, 0, 0);
	B3D_TEST_ASSERT(sameFormatPixels->GetSize() == bytes->Size() && memcmp(sameFormatPixels->GetData(), bytes->Data(), bytes->Size()) == 0)
	CheckTextureHoldsPixels(*this, *sameFormatTexture, { sameFormatPixels });

	// StreamingData of another size than the levels it holds is skipped, which doesn't fail the load
	{
		LoggingScope logScope(*this);
		logScope.ExpectError("bytes instead of");
		B3D_TEST_ASSERT(fnTryLoad(texture, StreamingDataLocation(location->FilePath, location->Offset, 8)))
	}

	// One that can't be read fails it
	{
		LoggingScope logScope(*this);
		logScope.ExpectError("Cannot read streaming data");
		B3D_TEST_ASSERT(!fnTryLoad(texture, StreamingDataLocation(location->FilePath, location->Offset + 1024 * 1024, location->ByteCount)))
	}
}

void ImporterTestSuite::TestTextureStreamingDataKeepsIds()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-texture-streaming-data-keeps-ids-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const String name = "texture";
	const Path packagePath = Path::Combine(folder, name + Package::kPackageExtension);
	const Path resourcePath(packagePath.ToString() + "/" + name);
	ScopeGuard unloadPackage([&packagePath]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packagePath);
	});

	// Mip 0 and mip 1 of 256x256 RGBA8 have a StreamingData each, and the tail starts at mip 2
	TextureCreateInformation createInformation = TextureCreateInformation::Create2D(PF_RGBA8, 256, 256);
	createInformation.MipMapCount = 8;

	UUID textureId;
	Vector<TShared<PixelData>> writtenPixels;
	{
		const HTexture texture = Texture::Create(createInformation);
		textureId = texture.GetId();
		writtenPixels = WriteTexturePattern(*texture);

		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(texture, folder, name))
	}

	GetResources().UnloadAllUnused();

	const Vector<UUID> savedIds = CreateSortedStreamingDataIdList(textureId);
	B3D_TEST_ASSERT(savedIds.size() == 3)

	// The loaded texture, saved again, keeps the IDs of its StreamingData
	HResource loadedHandle = GetResources().Load(resourcePath, ResourceLoadOptions(false));
	B3D_TEST_ASSERT(loadedHandle != nullptr && loadedHandle.IsLoaded(false))
	if(loadedHandle == nullptr || !loadedHandle.IsLoaded(false))
		return;

	B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(loadedHandle, folder, name))
	B3D_TEST_ASSERT(CreateSortedStreamingDataIdList(textureId) == savedIds)

	// Also if the same parts are stored in another format
	{
		Vector<UUID> ids;
		for(const TShared<StreamingData>& streamingData : loadedHandle->AsInterface<IStreamable>()->CreateStreamingData(AddStreamingDataInOtherFormat<TextureStreamingMetaData>(StreamingData::CreatePackageEntryList(textureId))))
			ids.push_back(streamingData->GetId());

		std::sort(ids.begin(), ids.end());
		B3D_TEST_ASSERT(ids == savedIds)
	}

	loadedHandle = nullptr;
	GetResources().UnloadAllUnused();

	// And the pixels saved from the loaded texture load again
	const HResource reloadedHandle = GetResources().Load(resourcePath, ResourceLoadOptions(false));
	const TShared<Texture> reloadedTexture = reloadedHandle != nullptr ? B3DRTTICast<Texture>(reloadedHandle.GetShared()) : nullptr;
	B3D_TEST_ASSERT(reloadedTexture != nullptr)
	if(reloadedTexture != nullptr)
		CheckTextureHoldsPixels(*this, *reloadedTexture, writtenPixels);
}

void ImporterTestSuite::TestTextureStreamingDataFormats()
{
	const TShared<GpuDevice> device = GetApplication().GetPrimaryGpuDevice();
	if(device == nullptr)
		return;

	const TShared<TextureStreamingMetaData> metaData = B3DMakeShared<TextureStreamingMetaData>(0, 0, 1, PF_RGBA8);
	metaData->Format = StreamingDataFormat("UnknownFormat");

	// Loads StreamingData whose size only its format explains. Returns the error message.
	const auto fnLoad = [&metaData](TextureUsageFlags usage, StreamingDataLoadFlags flags)
	{
		const HTexture texture = Texture::Create(TextureCreateInformation::Create2D(PF_RGBA8, 4, 4, usage));
		const Vector<StreamingDataSource> sources = { StreamingDataSource(StreamingDataPackageEntry(UUIDGenerator::GenerateRandom(), "", metaData, UUID::kEmpty),
			StreamingDataLocation(Path("unknown-format.b3d"), 0, 7)) };

		const TAsyncOp<Result> loadOperation = texture->LoadStreamingData(sources, flags);
		loadOperation.BlockUntilComplete(false);

		const Result result = loadOperation.GetReturnValue();
		return result.IsSuccessful() ? String() : result.GetFullErrorMessage();
	};

	const bool previousAsyncUploads = gGpuAsyncUploads;
	ScopeGuard restoreAsyncUploads([previousAsyncUploads]() { gGpuAsyncUploads.Set(previousAsyncUploads); });

	for(const bool asyncUploads : { true, false })
	{
		gGpuAsyncUploads.Set(asyncUploads);

		// No loader knows the format, which only the uploader finds out
		B3D_TEST_ASSERT(fnLoad(TextureUsageFlag::Default, StreamingDataLoadFlag::StreamIn).find("No loader supports") != String::npos)

		for(const TextureUsageFlag usage : { TextureUsageFlag::CPUCached, TextureUsageFlag::RenderTarget })
			B3D_TEST_ASSERT(fnLoad(usage, StreamingDataLoadFlag::StreamIn).find("isn't in the generic format") != String::npos)

		B3D_TEST_ASSERT(fnLoad(TextureUsageFlag::Default, StreamingDataLoadFlag::Blocking).find("isn't in the generic format") != String::npos)
	}
}

void ImporterTestSuite::TestMeshStreamingDataSaveAndLoad()
{
	struct TestCase
	{
		const char* Name;
		u32 VertexCount;
		u32 IndexCount;
		IndexType IndexType;
		Vector<u32> StreamIndices;
		MeshFlags Flags;
		bool HasMorphShapes;
	};

	const TestCase testCases[] = {
		{ "no-indices", 9, 0, IT_32BIT, { 0, 1 }, MeshFlag::Static, false },
		{ "sixteen-bit-indices", 8, 9, IT_16BIT, { 0 }, MeshFlag::Static, false },
		{ "several-streams", 20000, 60000, IT_32BIT, { 0, 1, 3 }, MeshFlag::Static, false },
		{ "dynamic", 100, 300, IT_32BIT, { 0, 1 }, MeshFlag::Dynamic, false },
		{ "cpu-copy-morph-shapes", 100, 300, IT_32BIT, { 0, 1 }, MeshFlag::Static | MeshFlag::KeepCPUCopy, true },
		{ "unaligned-morph-shapes", 100, 297, IT_16BIT, { 0, 1 }, MeshFlag::Static | MeshFlag::KeepCPUCopy, true },
	};

	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-mesh-streaming-data-save-load-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	for(const TestCase& testCase : testCases)
	{
		const String name = testCase.Name;
		const Path packagePath = Path::Combine(folder, name + Package::kPackageExtension);
		const Path resourcePath(packagePath.ToString() + "/" + name);
		ScopeGuard unloadPackage([&packagePath]()
		{
			GetResources().UnloadAllUnused();
			GetPackageManager().UnloadPackage(packagePath);
		});

		const TShared<MeshData> meshData = CreateStreamingTestMeshData(testCase.VertexCount, testCase.IndexCount, testCase.IndexType, testCase.StreamIndices);
		const Bounds bounds = meshData->CalculateBounds();

		MeshCreateInformation meshInformation;
		meshInformation.SubMeshes = { SubMesh(0, testCase.IndexCount, DOT_TRIANGLE_LIST) };
		meshInformation.Flags = testCase.Flags;

		TShared<MorphShapeDeltas> morphShapeDeltas;
		if(testCase.HasMorphShapes)
		{
			const Vector<Vector<MorphVertex>> shapeVertices = {
				{ MorphVertex(Vector3(1.0f, 2.0f, 3.0f), Vector3(0.0f, 1.0f, 0.0f), 5), MorphVertex(Vector3(4.0f, 5.0f, 6.0f), Vector3(1.0f, 0.0f, 0.0f), 99) },
				{ MorphVertex(Vector3(7.0f, 8.0f, 9.0f), Vector3(0.0f, 0.0f, 1.0f), 5) } };
			morphShapeDeltas = MorphShapeDeltas::Create(testCase.VertexCount, shapeVertices);

			const TShared<MorphChannel> channel = MorphChannel::Create("Channel", { MorphShape::Create("First", 0.5f), MorphShape::Create("Second", 1.0f) });
			meshInformation.MorphShapes = MorphShapes::Create({ channel }, testCase.VertexCount);
		}

		UUID meshId;
		{
			const HMesh mesh = Mesh::Create(meshInformation, meshData, morphShapeDeltas);
			meshId = mesh.GetId();

			B3D_TEST_ASSERT(AreBoundsEqual(mesh->GetProperties().Bounds, bounds))
			if(testCase.Flags.IsSet(MeshFlag::KeepCPUCopy))
			{
				B3D_TEST_ASSERT(mesh->GetCachedData() == meshData)
				B3D_TEST_ASSERT(mesh->GetCachedMorphShapeDeltas() == morphShapeDeltas)
			}

			if(testCase.HasMorphShapes)
			{
				// Replace just the deltas. The package should contain the new deltas and the original geometry.
				const Vector<Vector<MorphVertex>> updatedShapes = {
					{ MorphVertex(Vector3(2.0f, 3.0f, 4.0f), Vector3(1.0f, 0.0f, 0.0f), 5) },
					{ MorphVertex(Vector3(5.0f, 6.0f, 7.0f), Vector3(0.0f, 1.0f, 0.0f), 5) } };
				morphShapeDeltas = MorphShapeDeltas::Create(testCase.VertexCount, updatedShapes);
				mesh->WriteData(nullptr, morphShapeDeltas);

				B3D_TEST_ASSERT(AreBoundsEqual(mesh->GetProperties().Bounds, bounds))
				if(testCase.Flags.IsSet(MeshFlag::KeepCPUCopy))
				{
					B3D_TEST_ASSERT(mesh->GetCachedData() == meshData)
					B3D_TEST_ASSERT(mesh->GetCachedMorphShapeDeltas() == morphShapeDeltas)
				}
			}

			// Uncompressed, so the size of the mesh's own entry shows whether it holds the bulk data
			B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(mesh, folder, name, ResourceSaveOptions(true, false)))
		}

		GetResources().UnloadAllUnused();

		{
			TUnique<PackageReadLock> packageReadLock;
			B3D_TEST_ASSERT(GetPackageManager().AcquireReadLock(packagePath, AcquirePackageReadLockOptions(), packageReadLock) == AcquirePackageLockResult::Acquired)
			if(packageReadLock == nullptr || packageReadLock->GetPackage() == nullptr)
				return;

			const TShared<Package>& package = packageReadLock->GetPackage();
			const TShared<const PackageResourceMetaData> meshMetaData = package->GetResourceMetaData(meshId);
			B3D_TEST_ASSERT(meshMetaData != nullptr && meshMetaData->Flags.IsSet(PackageResourceFlag::HasStreamingData))
			B3D_TEST_ASSERT(package->GetResourceCount() == 2)

			const u64 meshByteCount = package->GetResourceSizeInDataStream(meshId);
			B3D_TEST_ASSERT(meshByteCount > 0 && meshByteCount < 2 * 1024)

			const Vector<StreamingDataPackageEntry> streamingDataEntries = StreamingData::CreatePackageEntryList(meshId);
			B3D_TEST_ASSERT(streamingDataEntries.size() == 1)
			if(streamingDataEntries.size() != 1)
				return;

			const TShared<const PackageResourceMetaData> streamingDataMetaData = package->GetResourceMetaData(streamingDataEntries[0].Id);
			B3D_TEST_ASSERT(streamingDataMetaData != nullptr && streamingDataMetaData->Path.GetFilename() == "LOD0")

			const MeshStreamingMetaData* const metaData = streamingDataEntries[0].MetaData->As<MeshStreamingMetaData>();
			B3D_TEST_ASSERT(metaData != nullptr && metaData->FirstLevelOfDetail == 0 && metaData->LevelsOfDetail.size() == 1)
			if(metaData == nullptr || metaData->LevelsOfDetail.size() != 1)
				return;

			// A stream the mesh doesn't have is listed too, as empty
			Vector<u32> expectedStreamByteCounts(testCase.StreamIndices.back() + 1, 0);
			for(u32 entryIndex = 0; entryIndex < (u32)testCase.StreamIndices.size(); ++entryIndex)
				expectedStreamByteCounts[testCase.StreamIndices[entryIndex]] = testCase.VertexCount * (entryIndex == 0 ? 12 : 8);

			const MeshLevelOfDetailByteCounts& byteCounts = metaData->LevelsOfDetail[0];
			B3D_TEST_ASSERT(byteCounts.IndexByteCount == testCase.IndexCount * (testCase.IndexType == IT_16BIT ? 2 : 4))
			B3D_TEST_ASSERT(byteCounts.VertexStreamByteCounts == expectedStreamByteCounts)
			B3D_TEST_ASSERT(byteCounts.MorphVertexRangeByteCount == (testCase.HasMorphShapes ? (testCase.VertexCount + 1) * 4 : 0))
			B3D_TEST_ASSERT(byteCounts.MorphDeltaByteCount == (morphShapeDeltas ? morphShapeDeltas->GetDeltas().Size() : 0))

			const TOptional<StreamingDataLocation> location = package->TryGetStreamingDataLocation(streamingDataEntries[0].Id);
			B3D_TEST_ASSERT(location.has_value() && location->ByteCount == meshData->GetSize() + byteCounts.MorphVertexRangeByteCount + byteCounts.MorphDeltaByteCount)
		}

		const Vector<UUID> savedIds = CreateSortedStreamingDataIdList(meshId);

		// Saves the loaded mesh again after the first load, so the second one loads what was read back from a loaded mesh
		for(const bool isAsynchronous : { false, true })
		{
			HResource loadedHandle = GetResources().Load(resourcePath, ResourceLoadOptions(isAsynchronous));
			loadedHandle.BlockUntilLoaded();

			const TShared<Mesh> loadedMesh = loadedHandle != nullptr ? B3DRTTICast<Mesh>(loadedHandle.GetShared()) : nullptr;
			B3D_TEST_ASSERT(loadedMesh != nullptr)
			if(loadedMesh == nullptr)
				return;

			CheckMeshHoldsData(*this, *loadedMesh, *meshData, bounds);

			const TShared<const MeshData> cachedData = loadedMesh->GetCachedData();
			const TShared<const MorphShapeDeltas> cachedMorphShapeDeltas = loadedMesh->GetCachedMorphShapeDeltas();
			if(testCase.Flags.IsSet(MeshFlag::KeepCPUCopy))
			{
				B3D_TEST_ASSERT(cachedData != nullptr && cachedData->GetSize() == meshData->GetSize() && memcmp(cachedData->GetData(), meshData->GetData(), meshData->GetSize()) == 0)
				B3D_TEST_ASSERT(cachedMorphShapeDeltas != nullptr && AreMorphShapeDeltasEqual(*cachedMorphShapeDeltas, *morphShapeDeltas))

				if(cachedData && cachedMorphShapeDeltas)
				{
					const u8* const source = cachedData->GetData() + cachedData->GetSize();
					const bool aligned = reinterpret_cast<size_t>(source) % alignof(u32) == 0;
					B3D_TEST_ASSERT((cachedMorphShapeDeltas->GetData() == source) == aligned)
					B3D_TEST_ASSERT(reinterpret_cast<size_t>(cachedMorphShapeDeltas->GetData()) % alignof(u32) == 0)
				}
			}
			else
				B3D_TEST_ASSERT(cachedData == nullptr && cachedMorphShapeDeltas == nullptr)

			if(!isAsynchronous)
			{
				B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(loadedHandle, folder, name))
				B3D_TEST_ASSERT(CreateSortedStreamingDataIdList(meshId) == savedIds)
			}

			loadedHandle = nullptr;
			GetResources().UnloadAllUnused();
		}
	}
}

void ImporterTestSuite::TestMeshStreamingDataMismatch()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-mesh-streaming-data-mismatch-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const TShared<MeshData> meshData = CreateStreamingTestMeshData(8, 12, IT_32BIT, { 0, 1 });
	const HMesh mesh = Mesh::Create(meshData, MeshFlag::Static);

	const Vector<TShared<StreamingData>> streamingData = mesh->CreateStreamingData({});
	const MeshStreamingMetaData* const metaData = streamingData.size() == 1 ? GetStreamingMetaData<MeshStreamingMetaData>(*streamingData[0]) : nullptr;
	B3D_TEST_ASSERT(metaData != nullptr)
	if(metaData == nullptr)
		return;

	const TShared<Package> package = Package::Create("mesh");
	package->AddResource(Path("mesh"), mesh);
	StreamingData::AddToPackages(*package, mesh.GetId(), streamingData, *package, Path::kBlank);
	B3D_TEST_ASSERT(SavePackageToFile(*package, Path::Combine(folder, String("mesh") + Package::kPackageExtension), SavePackageOptions()))

	const TOptional<StreamingDataLocation> location = package->TryGetStreamingDataLocation(streamingData[0]->GetId());
	B3D_TEST_ASSERT(location.has_value())
	if(!location.has_value())
		return;

	// Loads the StreamingData into @p destination, with the meta-data and from the location given. Returns true if that succeeded.
	const auto fnTryLoad = [&](const HMesh& destination, const TShared<const StreamingMetaData>& sourceMetaData, const StreamingDataLocation& sourceLocation)
	{
		const Vector<StreamingDataSource> sources = { StreamingDataSource(StreamingDataPackageEntry(streamingData[0]->GetId(), "", sourceMetaData, UUID::kEmpty), sourceLocation) };
		const TAsyncOp<Result> loadOperation = destination->LoadStreamingData(sources, StreamingDataLoadFlag::Blocking);
		loadOperation.BlockUntilComplete(false);

		return loadOperation.GetReturnValue().IsSuccessful();
	};

	// Creates a mesh whose data is all zeroes, so that fnIsZeroed() shows whether a load changed its CPU copy
	const auto fnCreateDestination = [](u32 vertexCount, u32 indexCount, const Vector<u32>& streamIndices)
	{
		const TShared<MeshData> destinationData = CreateStreamingTestMeshData(vertexCount, indexCount, IT_32BIT, streamIndices);
		memset(destinationData->GetIndexData(), 0, destinationData->GetSize());

		return Mesh::Create(destinationData, MeshFlag::Static | MeshFlag::KeepCPUCopy);
	};

	const auto fnIsZeroed = [](const HMesh& destination)
	{
		const TShared<const MeshData> cachedData = destination->GetCachedData();
		return std::all_of(cachedData->GetData(), cachedData->GetData() + cachedData->GetSize(), [](u8 value) { return value == 0; });
	};

	const TShared<const StreamingMetaData> savedMetaData = streamingData[0]->GetStreamingMetaData();
	const HMesh destination = fnCreateDestination(8, 12, { 0, 1 });

	// Meshes with another vertex count, index count or layout of the same size
	for(const HMesh& otherMesh : { fnCreateDestination(9, 12, { 0, 1 }), fnCreateDestination(8, 15, { 0, 1 }), fnCreateDestination(8, 12, { 1, 0 }) })
	{
		LoggingScope logScope(*this);
		logScope.ExpectError("don't match the mesh");
		B3D_TEST_ASSERT(fnTryLoad(otherMesh, savedMetaData, *location) && fnIsZeroed(otherMesh))
	}

	// Meta-data that doesn't describe all of the bytes
	{
		LoggingScope logScope(*this);
		logScope.ExpectError("don't match the mesh");
		B3D_TEST_ASSERT(fnTryLoad(destination, savedMetaData, StreamingDataLocation(location->FilePath, location->Offset, location->ByteCount - 4)) && fnIsZeroed(destination))
	}

	// A level of detail the mesh doesn't have
	{
		const TShared<MeshStreamingMetaData> otherLevelMetaData = B3DMakeShared<MeshStreamingMetaData>();
		otherLevelMetaData->FirstLevelOfDetail = 1;
		otherLevelMetaData->LevelsOfDetail = metaData->LevelsOfDetail;

		LoggingScope logScope(*this);
		logScope.ExpectError("only has level 0");
		B3D_TEST_ASSERT(fnTryLoad(destination, otherLevelMetaData, *location) && fnIsZeroed(destination))
	}

	// A format other than the generic one, which is also ignored when the mesh creates StreamingData again
	{
		const Vector<StreamingDataPackageEntry> entries = AddStreamingDataInOtherFormat<MeshStreamingMetaData>({ StreamingDataPackageEntry(streamingData[0]->GetId(), "", savedMetaData, UUID::kEmpty) });
		const Vector<TShared<StreamingData>> newStreamingData = mesh->CreateStreamingData(entries);
		B3D_TEST_ASSERT(newStreamingData.size() == 1 && newStreamingData[0]->GetId() == streamingData[0]->GetId())

		LoggingScope logScope(*this);
		logScope.ExpectError("meshes only support the generic format");
		B3D_TEST_ASSERT(fnTryLoad(destination, entries[0].MetaData, *location) && fnIsZeroed(destination))
	}

	// Meta-data of another type of resource
	{
		LoggingScope logScope(*this);
		logScope.ExpectError("isn't mesh streaming meta-data");
		B3D_TEST_ASSERT(fnTryLoad(destination, B3DMakeShared<TextureStreamingMetaData>(0, 0, 1, PF_RGBA8), *location) && fnIsZeroed(destination))
	}

	// Bytes that can't be read fail the load
	{
		LoggingScope logScope(*this);
		logScope.ExpectError("Cannot read streaming data");
		B3D_TEST_ASSERT(!fnTryLoad(destination, savedMetaData, StreamingDataLocation(location->FilePath, location->Offset + 1024 * 1024, location->ByteCount)))
	}

	// The saved StreamingData loads into a mesh it matches, whose bounds stay the same
	const Bounds destinationBounds = destination->GetProperties().Bounds;
	B3D_TEST_ASSERT(fnTryLoad(destination, savedMetaData, *location))
	CheckMeshHoldsData(*this, *destination, *meshData, destinationBounds);

	// Stream directly into the unused buffers of an existing mesh without a CPU copy.
	const HMesh streamed = Mesh::Create(8, 12, meshData->GetVertexDescription(), MeshFlag::Static);
	const Bounds streamedBounds = streamed->GetProperties().Bounds;
	const Vector<StreamingDataSource> sources = { StreamingDataSource(StreamingDataPackageEntry(streamingData[0]->GetId(), "", savedMetaData, UUID::kEmpty), *location) };
	const TAsyncOp<Result> load = streamed->LoadStreamingData(sources, StreamingDataLoadFlag::StreamIn);
	load.BlockUntilComplete(false);
	B3D_TEST_ASSERT(load.GetReturnValue().IsSuccessful())
	if(load.GetReturnValue().IsSuccessful())
		CheckMeshHoldsData(*this, *streamed, *meshData, streamedBounds);
}

void ImporterTestSuite::TestMeshDataFallback()
{
	const TShared<MeshData> meshData = CreateStreamingTestMeshData(500, 900, IT_32BIT, { 0, 1 });
	const Bounds bounds = meshData->CalculateBounds();
	const HMesh mesh = Mesh::Create(meshData, MeshFlag::Static);

	// Serialized without the flag, outside any package, the mesh holds its data, and decoding it writes them
	BinarySerializer serializer;
	const TShared<MemoryDataStream> encodedStream = B3DMakeShared<MemoryDataStream>();
	B3D_TEST_ASSERT(serializer.Encode(mesh.Get(), encodedStream))
	B3D_TEST_ASSERT(encodedStream->Size() > meshData->GetSize())

	encodedStream->Seek(0);
	const TShared<Mesh> decodedMesh = B3DRTTICast<Mesh>(serializer.Decode(encodedStream, (u32)encodedStream->Size()));
	B3D_TEST_ASSERT(decodedMesh != nullptr)
	if(decodedMesh != nullptr)
		CheckMeshHoldsData(*this, *decodedMesh, *meshData, bounds);

	// Serialized with the flag, it leaves them out, but keeps its bounds
	RTTIOperationContext streamingDataContext;
	streamingDataContext.Flags = SerializationFlag::StreamingData;

	const TShared<MemoryDataStream> encodedWithoutDataStream = B3DMakeShared<MemoryDataStream>();
	B3D_TEST_ASSERT(serializer.Encode(mesh.Get(), encodedWithoutDataStream, streamingDataContext))
	B3D_TEST_ASSERT(encodedWithoutDataStream->Size() < 2 * 1024)

	encodedWithoutDataStream->Seek(0);
	const TShared<Mesh> decodedWithoutData = B3DRTTICast<Mesh>(serializer.Decode(encodedWithoutDataStream, (u32)encodedWithoutDataStream->Size()));
	B3D_TEST_ASSERT(decodedWithoutData != nullptr && AreBoundsEqual(decodedWithoutData->GetProperties().Bounds, bounds))
	B3D_TEST_ASSERT(decodedWithoutData != nullptr && decodedWithoutData->GetProperties().VertexCount == 500 && decodedWithoutData->GetProperties().IndexCount == 900)
}

void ImporterTestSuite::TestMeshSaveAfterWrite()
{
	struct TestCase
	{
		const char* Name;
		MeshFlags Flags;
		bool IsWrittenOnRenderThread;
		bool IsSyncedAfterWrite;
	};

	const TestCase testCases[] = {
		{ "main-thread", MeshFlag::Static, false, false },
		{ "main-thread-synced", MeshFlag::Static, false, true },
		{ "main-thread-cpu-copy", MeshFlag::Static | MeshFlag::KeepCPUCopy, false, false },
		{ "render-thread", MeshFlag::Static, true, false },
		{ "render-thread-synced", MeshFlag::Static, true, true },
		{ "render-thread-cpu-copy", MeshFlag::Static | MeshFlag::KeepCPUCopy, true, false },
	};

	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-mesh-save-after-write-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const u32 vertexCount = 100;
	for(const TestCase& testCase : testCases)
	{
		const String name = testCase.Name;
		const Path packagePath = Path::Combine(folder, name + Package::kPackageExtension);
		ScopeGuard unloadPackage([&packagePath]()
		{
			GetResources().UnloadAllUnused();
			GetPackageManager().UnloadPackage(packagePath);
		});

		// Twice as large as the mesh is created with
		const TShared<MeshData> writtenData = CreateStreamingTestMeshData(vertexCount, 300, IT_32BIT, { 0, 1 });
		float* const positions = (float*)writtenData->GetStreamData(0);
		for(u32 floatIndex = 0; floatIndex < vertexCount * 3; ++floatIndex)
			positions[floatIndex] *= 2.0f;

		const Bounds writtenBounds = writtenData->CalculateBounds();

		{
			const TShared<MeshData> initialData = CreateStreamingTestMeshData(vertexCount, 300, IT_32BIT, { 0, 1 });
			const HMesh mesh = Mesh::Create(initialData, testCase.Flags);
			B3D_TEST_ASSERT(!AreBoundsEqual(mesh->GetProperties().Bounds, writtenBounds))

			if(testCase.IsWrittenOnRenderThread)
			{
				GetRenderThread().PostCommand([renderProxy = B3DGetRenderProxy(mesh), writtenData] { renderProxy->WriteData(*writtenData); },
					"TestMeshSaveAfterWrite", true);
			}
			else
			{
				mesh->WriteData(writtenData);

				if(testCase.Flags.IsSet(MeshFlag::KeepCPUCopy))
				{
					B3D_TEST_ASSERT(!AreBoundsEqual(initialData->CalculateBounds(), writtenBounds))
					B3D_TEST_ASSERT(AreBoundsEqual(mesh->GetCachedData()->CalculateBounds(), writtenBounds))
				}
			}

			if(testCase.IsSyncedAfterWrite)
				mesh->SyncToRenderProxy();

			B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(mesh, folder, name))
		}

		GetResources().UnloadAllUnused();

		const HMesh loadedMesh = GetResources().Load<Mesh>(Path(packagePath.ToString() + "/" + name), ResourceLoadOptions(false));
		B3D_TEST_ASSERT_MSG(loadedMesh.IsLoaded(false) && AreBoundsEqual(loadedMesh->GetProperties().Bounds, writtenBounds), name)
		if(loadedMesh.IsLoaded(false))
			CheckMeshHoldsData(*this, *loadedMesh, *writtenData, writtenBounds);
	}
}

void ImporterTestSuite::TestTexturePixelFallback()
{
	TextureCreateInformation createInformation = TextureCreateInformation::Create2D(PF_RGBA8, 64, 64);
	createInformation.MipMapCount = 6;

	const HTexture texture = Texture::Create(createInformation);
	const Vector<TShared<PixelData>> writtenPixels = WriteTexturePattern(*texture);
	const u32 pixelByteCount = PixelUtility::GetMipLevelRangeMemorySize(64, 64, 1, PF_RGBA8, 0, 7);

	// Serialized without the flag, outside any package, the texture holds its pixels, and decoding it writes them
	BinarySerializer serializer;
	const TShared<MemoryDataStream> encodedStream = B3DMakeShared<MemoryDataStream>();
	B3D_TEST_ASSERT(serializer.Encode(texture.Get(), encodedStream))
	B3D_TEST_ASSERT(encodedStream->Size() > pixelByteCount)

	encodedStream->Seek(0);
	const TShared<Texture> decodedTexture = B3DRTTICast<Texture>(serializer.Decode(encodedStream, (u32)encodedStream->Size()));
	B3D_TEST_ASSERT(decodedTexture != nullptr)
	if(decodedTexture != nullptr)
		CheckTextureHoldsPixels(*this, *decodedTexture, writtenPixels);

	// Serialized with the flag, it leaves them out
	RTTIOperationContext streamingDataContext;
	streamingDataContext.Flags = SerializationFlag::StreamingData;

	const TShared<MemoryDataStream> encodedWithoutPixelsStream = B3DMakeShared<MemoryDataStream>();
	B3D_TEST_ASSERT(serializer.Encode(texture.Get(), encodedWithoutPixelsStream, streamingDataContext))
	B3D_TEST_ASSERT(encodedWithoutPixelsStream->Size() < 4 * 1024)

	// A vector field isn't streamable, so its package entry holds the texture inside it with its pixels
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-texture-pixel-fallback-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const String name = "field";
	const Path packagePath = Path::Combine(folder, name + Package::kPackageExtension);
	const Path resourcePath(packagePath.ToString() + "/" + name);
	ScopeGuard unloadPackage([&packagePath]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packagePath);
	});

	VECTOR_FIELD_DESC fieldDescription;
	fieldDescription.CountX = 4;
	fieldDescription.CountY = 4;
	fieldDescription.CountZ = 4;

	Vector<Vector3> values(4 * 4 * 4);
	for(u32 valueIndex = 0; valueIndex < (u32)values.size(); valueIndex++)
		values[valueIndex] = Vector3((float)valueIndex, (float)(valueIndex % 5) * 0.5f, -(float)valueIndex * 0.25f);

	UUID fieldId;
	Vector<TShared<PixelData>> fieldPixels;
	{
		const HVectorField field = VectorField::Create(fieldDescription, values);
		fieldId = field.GetId();

		TAsyncOp<TShared<PixelData>> readOp = field->GetTexture()->ReadData(0, 0);
		readOp.BlockUntilComplete();
		fieldPixels.push_back(readOp.GetReturnValue());

		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(field, folder, name))
	}

	GetResources().UnloadAllUnused();

	{
		TUnique<PackageReadLock> packageReadLock;
		B3D_TEST_ASSERT(GetPackageManager().AcquireReadLock(packagePath, AcquirePackageReadLockOptions(), packageReadLock) == AcquirePackageLockResult::Acquired)
		if(packageReadLock == nullptr || packageReadLock->GetPackage() == nullptr)
			return;

		const TShared<const PackageResourceMetaData> fieldMetaData = packageReadLock->GetPackage()->GetResourceMetaData(fieldId);
		B3D_TEST_ASSERT(fieldMetaData != nullptr && !fieldMetaData->Flags.IsSet(PackageResourceFlag::HasStreamingData))
		B3D_TEST_ASSERT(packageReadLock->GetPackage()->GetResourceCount() == 1)
	}

	const HResource loadedHandle = GetResources().Load(resourcePath, ResourceLoadOptions(false));
	const TShared<VectorField> loadedField = loadedHandle != nullptr ? B3DRTTICast<VectorField>(loadedHandle.GetShared()) : nullptr;
	B3D_TEST_ASSERT(loadedField != nullptr && loadedField->GetTexture() != nullptr)
	if(loadedField != nullptr && loadedField->GetTexture() != nullptr)
		CheckTextureHoldsPixels(*this, *loadedField->GetTexture(), fieldPixels);
}

/**
 * Package with a 4x4 RGBA8 texture named "texture", with 3 mip levels holding the pixels WriteTexturePattern() writes. Its entry has no
 * PackageResourceFlag::HasStreamingData, so the texture holds its pixels itself.
 */
static const u8 kPackageWithTexturePixelsInside[] =
{
	0xF7, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0xBF, 0x04, 0x00, 0x00, 0x00, 0x04, 0x05, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x08, 0x04, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x32, 0x00, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x30, 0x00, 0x02, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x01, 0x00, 0x69, 0x0D, 0xFA, 0x17, 0xA3, 0x2C, 0x9F, 0x47, 0x9F, 0x47, 0xBA, 0xC7, 0x87, 0x87, 0x5D, 0xEC,
	0x20, 0x00, 0x00, 0x00, 0x0B, 0x00, 0x00, 0x00, 0x74, 0x65, 0x78, 0x74, 0x75, 0x72, 0x65, 0x09, 0x00, 0x00, 0x00, 0xBD, 0x04, 0x00, 0x00, 0x00,
	0x10, 0x0A, 0x00, 0xA5, 0xD9, 0x0E, 0xBE, 0xE5, 0xE0, 0x11, 0x4B, 0x11, 0x4B, 0xAD, 0x59, 0x26, 0x11, 0xB6, 0x04, 0x00, 0x10, 0x08, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x30, 0x00, 0x07, 0x00, 0x03, 0x00, 0x00, 0x00, 0x30,
	0x00, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x20,
	0x00, 0x03, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x02, 0x00, 0xE9, 0x03, 0x00, 0x00, 0x00, 0x10, 0x01, 0x00, 0xEB,
	0x82, 0x70, 0xF4, 0x22, 0x12, 0xC9, 0x4D, 0xC9, 0x4D, 0xAC, 0x2B, 0xA6, 0xFF, 0xFB, 0xF4, 0x20, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x04,
	0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x0B, 0x00, 0x00, 0x00, 0x74, 0x65, 0x78, 0x74, 0x75, 0x72, 0x65, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x0D, 0x00, 0x00, 0x00, 0x2F, 0x04, 0x00, 0x00, 0xEB, 0x82, 0x70, 0xF4, 0x22, 0x12, 0xC9, 0x4D, 0xC9, 0x4D, 0xAC, 0x2B, 0xA6,
	0xFF, 0xFB, 0xF4, 0x23, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x6F, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0xC2, 0x04, 0x48, 0x05, 0x00, 0x00, 0x00, 0xE9, 0x03, 0x00, 0x00, 0x32, 0x00, 0x0C, 0x00, 0x03, 0x00, 0x00, 0x00, 0x02, 0x00,
	0x00, 0x05, 0x08, 0x20, 0x04, 0x00, 0x00, 0x00, 0x00, 0x04, 0x0A, 0x00, 0x08, 0x05, 0x08, 0x00, 0x09, 0x05, 0x18, 0x10, 0x00, 0x04, 0x07, 0x00,
	0x01, 0x01, 0x10, 0x04, 0x01, 0x06, 0x01, 0x1D, 0x00, 0x05, 0x0D, 0x15, 0x00, 0x04, 0x09, 0x15, 0x04, 0x04, 0x03, 0x0D, 0x35, 0x00, 0x02, 0x0D,
	0x08, 0x00, 0x0B, 0x05, 0x18, 0xF0, 0x3C, 0x07, 0x00, 0x00, 0x00, 0x64, 0x00, 0x00, 0x00, 0x20, 0x00, 0x03, 0x00, 0x19, 0x00, 0x00, 0x00, 0x54,
	0x65, 0x6D, 0x70, 0x6F, 0x72, 0x61, 0x72, 0x79, 0x50, 0x69, 0x78, 0x65, 0x6C, 0x73, 0x49, 0x6E, 0x73, 0x69, 0x64, 0x65, 0x00, 0x10, 0x02, 0x00,
	0xEB, 0x82, 0x70, 0xF4, 0x22, 0x12, 0xC9, 0x4D, 0xC9, 0x4D, 0xAC, 0x2B, 0xA6, 0xFF, 0xFB, 0xF4, 0x30, 0x00, 0x01, 0x00, 0x01, 0x9E, 0x10, 0x09,
	0x00, 0x00, 0x00, 0x26, 0x01, 0x8F, 0x04, 0x04, 0x0A, 0x05, 0x51, 0x08, 0x00, 0x04, 0x08, 0x0D, 0x96, 0x08, 0x07, 0x00, 0x40, 0x01, 0x8E, 0x0C,
	0x04, 0x06, 0x00, 0x10, 0x05, 0x08, 0x00, 0x05, 0x0D, 0x20, 0x01, 0x2D, 0x01, 0xA1, 0x3E, 0x91, 0x00, 0x05, 0xBC, 0x00, 0x00, 0x09, 0x9E, 0x10,
	0x00, 0x00, 0x08, 0x01, 0x09, 0x09, 0x40, 0x01, 0x01, 0xF0, 0x49, 0x07, 0x0E, 0x15, 0x1C, 0x23, 0x2A, 0x31, 0x38, 0x3F, 0x46, 0x4D, 0x54, 0x5B,
	0x62, 0x69, 0x70, 0x77, 0x7E, 0x85, 0x8C, 0x93, 0x9A, 0xA1, 0xA8, 0xAF, 0xB6, 0xBD, 0xC4, 0xCB, 0xD2, 0xD9, 0xE0, 0xE7, 0xEE, 0xF5, 0xFC, 0x03,
	0x0A, 0x11, 0x18, 0x1F, 0x26, 0x2D, 0x34, 0x3B, 0x42, 0x49, 0x50, 0x57, 0x5E, 0x65, 0x6C, 0x73, 0x7A, 0x81, 0x88, 0x8F, 0x96, 0x9D, 0xA4, 0xAB,
	0xB2, 0xB9, 0x0B, 0x00, 0x00, 0x00, 0x27, 0x04, 0x00, 0x00, 0x0D, 0x00, 0x00, 0x62, 0xAC, 0x00, 0x09, 0xA4, 0x00, 0x06, 0x0D, 0xBC, 0x46, 0xAC,
	0x00, 0x21, 0x7A, 0x08, 0x00, 0x04, 0x02, 0x0D, 0x08, 0x46, 0xAC, 0x00, 0x05, 0x40, 0x0C, 0x00, 0x00, 0x00, 0x11, 0x3A, 0x85, 0x00, 0x04, 0x0F,
	0x00, 0x09, 0x7C, 0x00, 0x11, 0x6A, 0x28, 0x01, 0x00, 0x04, 0x01, 0x39, 0x04, 0x04, 0x06, 0x0D, 0x08, 0x46, 0x7C, 0x00, 0x05, 0x6E, 0x04, 0x04,
	0x02, 0x0D, 0x08, 0x05, 0x0E, 0x32, 0x28, 0x01, 0x05, 0x40, 0x58, 0x00, 0x00, 0x00, 0x22, 0x29, 0x30, 0x37, 0x13, 0x00, 0x00, 0x00, 0x27, 0x04,
	0x00, 0x00, 0x15, 0x00, 0x00, 0x00, 0x2F, 0x04, 0x00, 0x00,
};

void ImporterTestSuite::TestTextureWithPixelsInside()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-texture-with-pixels-inside-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("texture") + Package::kPackageExtension);
	ScopeGuard unloadPackage([&packagePath]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packagePath);
	});

	{
		const TShared<DataStream> stream = FileSystem::CreateAndOpenFile(packagePath);
		stream->Write(kPackageWithTexturePixelsInside, sizeof(kPackageWithTexturePixelsInside));
		stream->Close();
	}

	// The pixels the package holds
	TextureCreateInformation createInformation = TextureCreateInformation::Create2D(PF_RGBA8, 4, 4);
	createInformation.MipMapCount = 2;
	const Vector<TShared<PixelData>> expectedPixels = WriteTexturePattern(*Texture::Create(createInformation));

	// Loads with them, without looking for StreamingData
	LoggingScope logScope(*this);

	const HResource loadedHandle = GetResources().Load(Path(packagePath.ToString() + "/texture"), ResourceLoadOptions(false));
	const TShared<Texture> loadedTexture = loadedHandle != nullptr ? B3DRTTICast<Texture>(loadedHandle.GetShared()) : nullptr;
	B3D_TEST_ASSERT(loadedTexture != nullptr)
	if(loadedTexture != nullptr)
		CheckTextureHoldsPixels(*this, *loadedTexture, expectedPixels);

	TUnique<PackageReadLock> packageReadLock;
	GetPackageManager().AcquireReadLock(packagePath, AcquirePackageReadLockOptions(false), packageReadLock);
	const TShared<const PackageResourceMetaData> textureMetaData = packageReadLock != nullptr && packageReadLock->GetPackage() != nullptr ?
		packageReadLock->GetPackage()->GetResourceMetaData(Path("texture")) : nullptr;
	B3D_TEST_ASSERT(textureMetaData != nullptr && !textureMetaData->Flags.IsSet(PackageResourceFlag::HasStreamingData))
}

void ImporterTestSuite::TestSaveAsSinglePackageKeepsNoObjects()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-save-as-single-package-keeps-no-objects-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const String name = "texture";
	const Path packagePath = Path::Combine(folder, name + Package::kPackageExtension);
	ScopeGuard unloadPackage([&packagePath]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packagePath);
	});

	TextureCreateInformation createInformation = TextureCreateInformation::Create2D(PF_RGBA8, 256, 256);
	createInformation.MipMapCount = 8;

	const HTexture texture = Texture::Create(createInformation);
	const TShared<Resource> savedTexture = texture.GetShared();
	B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(texture, folder, name, ResourceSaveOptions(true, false)))

	const HTexture loadedTexture = GetResources().Load<Texture>(Path(packagePath.ToString() + "/" + name), ResourceLoadOptions(false));
	B3D_TEST_ASSERT(loadedTexture == texture && loadedTexture.GetShared() == savedTexture)

	TUnique<PackageReadLock> packageReadLock;
	B3D_TEST_ASSERT(GetPackageManager().AcquireReadLock(packagePath, AcquirePackageReadLockOptions(false), packageReadLock) == AcquirePackageLockResult::Acquired)
	if(packageReadLock == nullptr || packageReadLock->GetPackage() == nullptr)
		return;

	const TShared<Package>& package = packageReadLock->GetPackage();
	B3D_TEST_ASSERT(package->GetResourceLoadState(texture.GetId()) == PackageResourceLoadState::Unloaded)

	// The texture's StreamingData are its only subresources
	u32 streamingDataCount = 0;
	const Vector<UUID> resourceIds = package->CreateResourceIdList();
	for(const UUID& resourceId : resourceIds)
	{
		const TShared<const PackageResourceMetaData> resourceMetaData = package->GetResourceMetaData(resourceId);
		if(resourceMetaData == nullptr || resourceMetaData->ParentId != texture.GetId())
			continue;

		streamingDataCount++;
		B3D_TEST_ASSERT(package->GetResourceLoadState(resourceId) == PackageResourceLoadState::Unloaded)
	}

	B3D_TEST_ASSERT(streamingDataCount > 0)
}

void ImporterTestSuite::TestPackageDataVersion()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-data-version-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("package") + Package::kPackageExtension);
	ScopeGuard unloadPackage([&packagePath]() { GetPackageManager().UnloadPackage(packagePath); });

	PackageManager& packageManager = GetPackageManager();

	// Saves the package, and returns the data version of its table. The package keeps no object, so later saves copy the table's data from the file.
	const auto fnSaveAndGetDataVersion = [this, &packageManager, &packagePath](const TShared<Package>& package) -> UUID
	{
		const TUnique<PackageWriteLock> writeLock = package != nullptr ? packageManager.SavePackage(package, packagePath, PackageManagerSavePackageOptions()) : nullptr;
		B3D_TEST_ASSERT(writeLock != nullptr)
		if(writeLock == nullptr)
			return UUID::kEmpty;

		writeLock->GetPackage()->UnloadAllResources();

		const TShared<const PackageResourceMetaData> tableMetaData = writeLock->GetPackage()->GetResourceMetaData(Path("table"));
		return tableMetaData != nullptr ? tableMetaData->DataVersion : UUID::kEmpty;
	};

	// Adding the table gives it a version. Saves keep it, also those that serialize the table from its object, as saves without a file do.
	const TShared<Package> package = CreatePackageWithStringTable("package", "old");
	const TShared<const PackageResourceMetaData> addedMetaData = package->GetResourceMetaData(Path("table"));
	B3D_TEST_ASSERT(addedMetaData != nullptr && !addedMetaData->DataVersion.Empty())
	if(addedMetaData == nullptr)
		return;

	const UUID firstDataVersion = addedMetaData->DataVersion;
	for(u32 saveIndex = 0; saveIndex < 2; saveIndex++)
	{
		B3D_TEST_ASSERT(package->Save(B3DMakeShared<MemoryDataStream>(), SavePackageOptions()).IsSuccessful())
		B3D_TEST_ASSERT(package->GetResourceMetaData(Path("table"))->DataVersion == firstDataVersion)
	}

	B3D_TEST_ASSERT(fnSaveAndGetDataVersion(package) == firstDataVersion)

	// A save that copies the table's data from the file keeps its version, also to another file
	TShared<Package> clone;
	TShared<Package> otherFileClone;
	{
		TUnique<PackageReadLock> readLock;
		packageManager.AcquireReadLock(packagePath, AcquirePackageReadLockOptions(false), readLock);
		if(readLock != nullptr && readLock->GetPackage() != nullptr)
		{
			clone = readLock->GetPackage()->Clone();
			otherFileClone = readLock->GetPackage()->Clone();
		}

		B3D_TEST_ASSERT(otherFileClone != nullptr)
		if(otherFileClone == nullptr)
			return;

		const TShared<DataStream> otherFileStream = FileSystem::CreateAndOpenFile(Path::Combine(folder, String("other") + Package::kPackageExtension));
		B3D_TEST_ASSERT(otherFileClone->Save(otherFileStream, SavePackageOptions()).IsSuccessful())
		otherFileStream->Close();
	}
	B3D_TEST_ASSERT(otherFileClone->GetResourceMetaData(Path("table"))->DataVersion == firstDataVersion)
	B3D_TEST_ASSERT(fnSaveAndGetDataVersion(clone) == firstDataVersion)

	// Giving the package a changed object gives the table a new version, which the save keeps
	const TShared<Package> changedClone = CloneWithChangedStringTable(packagePath, "new");
	const TShared<const PackageResourceMetaData> changedMetaData = changedClone != nullptr ? changedClone->GetResourceMetaData(Path("table")) : nullptr;
	B3D_TEST_ASSERT(changedMetaData != nullptr && !changedMetaData->DataVersion.Empty() && changedMetaData->DataVersion != firstDataVersion)
	if(changedMetaData == nullptr)
		return;

	B3D_TEST_ASSERT(fnSaveAndGetDataVersion(changedClone) == changedMetaData->DataVersion)
}

void ImporterTestSuite::TestStreamingDataAddToOtherPackage()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-streaming-data-add-to-other-package-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const String name = "texture";
	const Path texturePackagePath = Path::Combine(folder, name + Package::kPackageExtension);
	const Path streamingDataPackagePath = Path::Combine(folder, String("streaming-data") + Package::kPackageExtension);
	const Path streamingDataFolder("textures/texture");
	ScopeGuard unloadPackages([&texturePackagePath, &streamingDataPackagePath]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(texturePackagePath);
		GetPackageManager().UnloadPackage(streamingDataPackagePath);
	});

	// 10 mip levels of 600x300 RGBA8: mips 0 and 1 are stored alone, and the tail holds the rest
	TextureCreateInformation createInformation = TextureCreateInformation::Create2D(PF_RGBA8, 600, 300);
	createInformation.MipMapCount = 9;

	UUID textureId;
	Vector<TShared<PixelData>> writtenPixels;
	{
		const HTexture texture = Texture::Create(createInformation);
		textureId = texture.GetId();
		writtenPixels = WriteTexturePattern(*texture);

		const TShared<Package> texturePackage = Package::Create(name);
		texturePackage->AddResource(Path(name), texture);

		const TShared<Package> streamingDataPackage = Package::Create("streaming-data");
		StreamingData::AddToPackages(*texturePackage, textureId, texture->CreateStreamingData({}), *streamingDataPackage, streamingDataFolder);

		Vector<PackageSaveRequest> requests;
		requests.push_back(PackageSaveRequest(texturePackage, texturePackagePath, PackageManagerSavePackageOptions()));
		requests.push_back(PackageSaveRequest(streamingDataPackage, streamingDataPackagePath, PackageManagerSavePackageOptions()));
		B3D_TEST_ASSERT(GetPackageManager().SavePackages(requests).size() == 2)
	}

	GetResources().UnloadAllUnused();

	{
		TUnique<PackageReadLock> texturePackageReadLock;
		TUnique<PackageReadLock> streamingDataPackageReadLock;
		GetPackageManager().AcquireReadLock(texturePackagePath, AcquirePackageReadLockOptions(false), texturePackageReadLock);
		GetPackageManager().AcquireReadLock(streamingDataPackagePath, AcquirePackageReadLockOptions(false), streamingDataPackageReadLock);
		B3D_TEST_ASSERT(texturePackageReadLock != nullptr && streamingDataPackageReadLock != nullptr)
		if(texturePackageReadLock == nullptr || streamingDataPackageReadLock == nullptr)
			return;

		const TShared<Package>& texturePackage = texturePackageReadLock->GetPackage();
		const TShared<Package>& streamingDataPackage = streamingDataPackageReadLock->GetPackage();

		// The texture's package holds only the texture, and the other package its StreamingData, of its data version
		B3D_TEST_ASSERT(texturePackage->GetResourceCount() == 1)

		const TShared<const PackageResourceMetaData> textureMetaData = texturePackage->GetResourceMetaData(textureId);
		B3D_TEST_ASSERT(textureMetaData != nullptr)
		if(textureMetaData == nullptr)
			return;

		const Vector<StreamingDataPackageEntry> streamingDataPackageEntryList = StreamingData::CreatePackageEntryList(textureId);
		B3D_TEST_ASSERT(streamingDataPackageEntryList.size() == 3)
		B3D_TEST_ASSERT(streamingDataPackage->GetResourceCount() == 3)

		Vector<Path> paths;
		for(const StreamingDataPackageEntry& streamingDataPackageEntry : streamingDataPackageEntryList)
		{
			B3D_TEST_ASSERT(streamingDataPackageEntry.ParentDataVersion == textureMetaData->DataVersion)

			const TShared<const PackageResourceMetaData> streamingDataMetaData = streamingDataPackage->GetResourceMetaData(streamingDataPackageEntry.Id);
			B3D_TEST_ASSERT(streamingDataMetaData != nullptr)
			if(streamingDataMetaData == nullptr)
				continue;

			B3D_TEST_ASSERT(streamingDataMetaData->ParentId == textureId)
			paths.push_back(streamingDataMetaData->Path);
		}

		const Vector<Path> expectedPaths = { Path::Combine(streamingDataFolder, Path("Face0-Mip0")), Path::Combine(streamingDataFolder, Path("Face0-Mip1")),
			Path::Combine(streamingDataFolder, Path("Face0-Mips2-9")) };
		for(const Path& expectedPath : expectedPaths)
			B3D_TEST_ASSERT(std::find(paths.begin(), paths.end(), expectedPath) != paths.end())
	}

	HResource loadedHandle = GetResources().Load(Path(texturePackagePath.ToString() + "/" + name), ResourceLoadOptions(false));
	B3D_TEST_ASSERT(loadedHandle != nullptr)
	if(loadedHandle == nullptr)
		return;

	loadedHandle.BlockUntilLoaded();

	const TShared<Texture> loadedTexture = B3DRTTICast<Texture>(loadedHandle.GetShared());
	B3D_TEST_ASSERT(loadedTexture != nullptr)
	if(loadedTexture != nullptr)
		CheckTextureHoldsPixels(*this, *loadedTexture, writtenPixels);
}

void ImporterTestSuite::TestPackageVersion()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-version-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("streamable") + Package::kPackageExtension);
	const Path savedPackagePath = Path::Combine(folder, String("saved") + Package::kPackageExtension);
	{
		const TShared<DataStream> stream = FileSystem::CreateAndOpenFile(packagePath);
		stream->Write(kPackageWithoutDataBlockPadding, sizeof(kPackageWithoutDataBlockPadding));
		stream->Close();
	}

	// Checks the package's file loads with @p expectedVersion, and its resources and StreamingData deserialize from the file. Returns the loaded package.
	const auto fnTestPackage = [this](const Path& path, PackageVersion expectedVersion)
	{
		const TShared<Package> package = Package::Load(path);
		B3D_TEST_ASSERT(package != nullptr)
		if(package == nullptr)
			return package;

		B3D_TEST_ASSERT(GetPackageVersion(*package) == expectedVersion)

		const Vector<Vector<u8>> expectedParts = { { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 }, { 11, 12, 13 } };
		u32 streamingDataCount = 0;
		for(const UUID& id : package->CreateResourceIdList())
		{
			const TShared<Resource> resource = package->DeserializeResource(id);
			B3D_TEST_ASSERT(resource != nullptr)

			// Saved before StreamingData had a location, and copied unchanged since
			const TShared<StreamingData> streamingData = B3DRTTICast<StreamingData>(resource);
			if(streamingData == nullptr)
				continue;

			B3D_TEST_ASSERT(!package->TryGetStreamingDataLocation(id).has_value())

			const TShared<MemoryDataStream>& data = streamingData->GetData();
			const Vector<u8> bytes = data != nullptr ? Vector<u8>(data->Data(), data->Data() + data->Size()) : Vector<u8>();
			B3D_TEST_ASSERT(bytes == expectedParts[0] || bytes == expectedParts[1])
			streamingDataCount++;
		}

		B3D_TEST_ASSERT(streamingDataCount == (u32)expectedParts.size())
		return package;
	};

	const TShared<Package> package = fnTestPackage(packagePath, PackageVersion::Initial);
	if(package == nullptr)
		return;

	// Replacing only the meta-data keeps the version, as the resource headers stay as they are. It may not fit, as the version is a new field.
	{
		const TShared<DataStream> stream = FileSystem::OpenFile(packagePath, FileAccessFlag::Read | FileAccessFlag::Write);
		package->SaveMetaData(stream);
		stream->Close();

		fnTestPackage(packagePath, PackageVersion::Initial);
	}

	// A failed save keeps the version, as the package still reads from its old file
	{
		const Path movedPackagePath = Path::Combine(folder, String("moved") + Package::kPackageExtension);
		B3D_TEST_ASSERT(FileSystem::Move(packagePath, movedPackagePath))
		{
			LoggingScope logScope(*this);
			logScope.IgnoreWarning("Failed to open file");
			logScope.ExpectError("Original data for resource cannot be found");

			B3D_TEST_ASSERT(!SavePackageToFile(*package, savedPackagePath, SavePackageOptions()))
		}

		B3D_TEST_ASSERT(FileSystem::Move(movedPackagePath, packagePath))
		B3D_TEST_ASSERT(GetPackageVersion(*package) == PackageVersion::Initial)

		for(const UUID& id : package->CreateResourceIdList())
			B3D_TEST_ASSERT(package->DeserializeResource(id) != nullptr)
	}

	// Saving writes the latest version
	B3D_TEST_ASSERT(SavePackageToFile(*package, savedPackagePath, SavePackageOptions()))
	B3D_TEST_ASSERT(GetPackageVersion(*package) == PackageVersion::Latest)

	const TShared<Package> savedPackage = fnTestPackage(savedPackagePath, PackageVersion::Latest);
	if(savedPackage == nullptr)
		return;

	// A version this build doesn't know isn't loaded
	SetPackageVersion(*savedPackage, (PackageVersion)((u32)PackageVersion::Latest + 1));
	{
		const TShared<DataStream> stream = FileSystem::OpenFile(savedPackagePath, FileAccessFlag::Read | FileAccessFlag::Write);
		B3D_TEST_ASSERT(savedPackage->SaveMetaData(stream))
		stream->Close();
	}

	LoggingScope logScope(*this);
	logScope.ExpectError("is newer than the latest supported version");

	B3D_TEST_ASSERT(Package::Load(savedPackagePath) == nullptr)
}

void ImporterTestSuite::TestStreamingDataLocation()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-streaming-data-location-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("package") + Package::kPackageExtension);
	const Path movedPackagePath = Path::Combine(folder, String("moved") + Package::kPackageExtension);
	ScopeGuard unloadPackages([&packagePath, &movedPackagePath]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packagePath);
		GetPackageManager().UnloadPackage(movedPackagePath);
	});

	// Smaller and larger than the size from which StreamingData is aligned to 4 KiB
	const Vector<TShared<MemoryDataStream>> parts = { CreateStreamingDataTestBytes(1000, 1), CreateStreamingDataTestBytes(300 * 1024, 2) };

	const HResource resource = UnitTestStreamableResource::Create(parts);
	IStreamable* const streamable = resource->AsInterface<IStreamable>();
	B3D_TEST_ASSERT(streamable != nullptr)
	if(streamable == nullptr)
		return;

	const Vector<TShared<StreamingData>> createdStreamingData = streamable->CreateStreamingData({});
	B3D_TEST_ASSERT(createdStreamingData.size() == parts.size())
	if(createdStreamingData.size() != parts.size())
		return;

	const TShared<Package> package = Package::Create("package");
	package->AddResource(Path("resource"), resource);
	StreamingData::AddToPackages(*package, resource.GetId(), createdStreamingData, *package, Path::kBlank);

	// Not saved yet
	for(const TShared<StreamingData>& streamingData : createdStreamingData)
		B3D_TEST_ASSERT(!package->TryGetStreamingDataLocation(streamingData->GetId()).has_value())

	{
		const TUnique<PackageWriteLock> writeLock = GetPackageManager().SavePackage(package, packagePath, PackageManagerSavePackageOptions());
		B3D_TEST_ASSERT(writeLock != nullptr)
		if(writeLock == nullptr)
			return;

		CheckStreamingDataLocations(*this, *package, packagePath, createdStreamingData, parts);

		// No location for other resources, or for IDs the package doesn't have
		B3D_TEST_ASSERT(!package->TryGetStreamingDataLocation(resource.GetId()).has_value())
		B3D_TEST_ASSERT(!package->TryGetStreamingDataLocation(UUIDGenerator::GenerateRandom()).has_value())

		// Moving the package's file moves the location with it
		B3D_TEST_ASSERT(GetPackageManager().ChangePhysicalPackagePath(*writeLock, movedPackagePath))
		CheckStreamingDataLocations(*this, *package, movedPackagePath, createdStreamingData, parts);
	}

	// The location is stored in the file
	const TShared<Package> loadedPackage = Package::Load(movedPackagePath);
	B3D_TEST_ASSERT(loadedPackage != nullptr)
	if(loadedPackage == nullptr)
		return;

	CheckStreamingDataLocations(*this, *loadedPackage, movedPackagePath, createdStreamingData, parts);

	// StreamingData changed or added since the last save have no location
	const TShared<Resource> changedStreamingData = loadedPackage->LoadResource(createdStreamingData[0]->GetId());
	B3D_TEST_ASSERT(changedStreamingData != nullptr)
	if(changedStreamingData == nullptr)
		return;

	loadedPackage->SetResource(changedStreamingData, true);
	B3D_TEST_ASSERT(!loadedPackage->TryGetStreamingDataLocation(changedStreamingData->GetId()).has_value())
	B3D_TEST_ASSERT(loadedPackage->TryGetStreamingDataLocation(createdStreamingData[1]->GetId()).has_value())

	const Vector<TShared<StreamingData>> addedStreamingData = streamable->CreateStreamingData({});
	B3D_TEST_ASSERT(!addedStreamingData.empty())
	if(addedStreamingData.empty())
		return;

	loadedPackage->AddResource(Path("added"), addedStreamingData[0], resource.GetId(), loadedPackage->GetResourceMetaData(resource.GetId())->DataVersion);
	B3D_TEST_ASSERT(!loadedPackage->TryGetStreamingDataLocation(addedStreamingData[0]->GetId()).has_value())
}

void ImporterTestSuite::TestStreamingDataLocationAfterRepeatedSaves()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-streaming-data-repeated-saves-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });
	ScopeGuard unloadResources([]() { GetResources().UnloadAllUnused(); });

	const Vector<TShared<MemoryDataStream>> parts = { CreateStreamingDataTestBytes(1000, 1), CreateStreamingDataTestBytes(300 * 1024, 2), CreateStreamingDataTestBytes(5000, 3) };

	const HResource resource = UnitTestStreamableResource::Create(parts);
	IStreamable* const streamable = resource->AsInterface<IStreamable>();
	B3D_TEST_ASSERT(streamable != nullptr)
	if(streamable == nullptr)
		return;

	const Vector<TShared<StreamingData>> createdStreamingData = streamable->CreateStreamingData({});
	B3D_TEST_ASSERT(createdStreamingData.size() == parts.size())
	if(createdStreamingData.size() != parts.size())
		return;

	const HStringTable table = StringTable::Create();

	const TShared<Package> package = Package::Create("package");
	package->AddResource(Path("resource"), resource);
	package->AddResource(Path("table"), table);
	StreamingData::AddToPackages(*package, resource.GetId(), createdStreamingData, *package, Path::kBlank);

	u64 alignmentByteCount = 0;
	for(const TShared<MemoryDataStream>& part : parts)
		alignmentByteCount += StreamingData::GetAlignment((u32)part->Size());

	// Bytes of the file outside of resources: the meta-data, its padding, the resource headers, and the gaps in front of copied StreamingData
	const auto fnCalculateBytesOutsideOfResources = [&package](const Path& path)
	{
		u64 resourceByteCount = 0;
		for(const UUID& id : package->CreateResourceIdList())
			resourceByteCount += package->GetResourceSizeInDataStream(id);

		return FileSystem::GetFileSize(path) - resourceByteCount;
	};

	// Everything is encoded in the first save, so it has no gaps
	const Path firstPath = Path::Combine(folder, String("first") + Package::kPackageExtension);
	B3D_TEST_ASSERT(SavePackageToFile(*package, firstPath, SavePackageOptions()))
	CheckStreamingDataLocations(*this, *package, firstPath, createdStreamingData, parts);

	const u64 bytesOutsideOfResourcesWithoutGaps = fnCalculateBytesOutsideOfResources(firstPath);

	// Each save changes the size of the table and of the meta-data padding, which moves the StreamingData copied after them
	Path savedPath = firstPath;
	for(u32 saveIndex = 1; saveIndex <= 100; ++saveIndex)
	{
		table->SetString("identifier", StringTable::kDefaultLanguage, String((saveIndex * 131) % 3000, 'x'));
		package->SetResource(table.GetShared(), true);

		SavePackageOptions saveOptions;
		saveOptions.MetaDataPaddingByteCount = (saveIndex * 37) % 600;

		savedPath = Path::Combine(folder, String(saveIndex % 2 == 0 ? "first" : "second") + Package::kPackageExtension);
		const bool isSaved = SavePackageToFile(*package, savedPath, saveOptions);
		B3D_TEST_ASSERT(isSaved)
		if(!isSaved)
			return;

		CheckStreamingDataLocations(*this, *package, savedPath, createdStreamingData, parts);

		// The gap in front of each StreamingData is always smaller than its alignment
		const u64 gapByteCount = fnCalculateBytesOutsideOfResources(savedPath) - saveOptions.MetaDataPaddingByteCount - bytesOutsideOfResourcesWithoutGaps;
		B3D_TEST_ASSERT(gapByteCount < alignmentByteCount)
	}

	// StreamingData copied with gaps in front still deserialize
	const TShared<Package> loadedPackage = Package::Load(savedPath);
	B3D_TEST_ASSERT(loadedPackage != nullptr)
	if(loadedPackage == nullptr)
		return;

	CheckStreamingDataLocations(*this, *loadedPackage, savedPath, createdStreamingData, parts);

	for(u32 streamingDataIndex = 0; streamingDataIndex < (u32)createdStreamingData.size(); ++streamingDataIndex)
	{
		const TShared<StreamingData> streamingData = B3DRTTICast<StreamingData>(loadedPackage->DeserializeResource(createdStreamingData[streamingDataIndex]->GetId()));
		const TShared<MemoryDataStream> data = streamingData != nullptr ? streamingData->GetData() : nullptr;
		B3D_TEST_ASSERT(data != nullptr && data->Size() == parts[streamingDataIndex]->Size())
		if(data != nullptr && data->Size() == parts[streamingDataIndex]->Size())
			B3D_TEST_ASSERT(memcmp(data->Data(), parts[streamingDataIndex]->Data(), data->Size()) == 0)
	}
}

void ImporterTestSuite::TestPixelUtilityMipTail()
{
	const auto fnTestMipTailFirstLevel = [this](u32 width, u32 height, PixelFormat format, u32 mipTailByteCountThreshold, u32 expectedMipTailFirstLevel)
	{
		const u32 mipLevelCount = PixelUtility::GetMipmapCount(width, height, 1, format) + 1;
		B3D_TEST_ASSERT(PixelUtility::GetMipTailFirstLevel(width, height, 1, format, mipLevelCount, mipTailByteCountThreshold) == expectedMipTailFirstLevel)
	};

	// The first level smaller than a GPU page: 128x128 BC7 (16 KiB), 64x64 RGBA8 (16 KiB), 256x256 BC1 (32 KiB), 64x64 RG11B10 (16 KiB),
	// 48x48 RGBA8 (9 KiB) and 150x75 RGBA8 (44 KiB)
	fnTestMipTailFirstLevel(4096, 4096, PF_BC7, kGpuPageSize, 5);
	fnTestMipTailFirstLevel(4096, 4096, PF_RGBA8, kGpuPageSize, 6);
	fnTestMipTailFirstLevel(2048, 2048, PF_BC1, kGpuPageSize, 3);
	fnTestMipTailFirstLevel(256, 256, PF_RG11B10F, kGpuPageSize, 2);
	fnTestMipTailFirstLevel(48, 48, PF_RGBA8, kGpuPageSize, 0);
	fnTestMipTailFirstLevel(600, 300, PF_RGBA8, kGpuPageSize, 2);

	// Every level is in the tail when mip 0 is smaller than the threshold, and none is when no level is
	fnTestMipTailFirstLevel(600, 300, PF_RGBA8, 1024 * 1024, 0);
	fnTestMipTailFirstLevel(600, 300, PF_RGBA8, 1, 10);

	// Mip levels 2 to 9 of 600x300 RGBA8: 150x75, 75x37, 37x18, 18x9, 9x4, 4x2, 2x1 and 1x1 pixels
	B3D_TEST_ASSERT(PixelUtility::GetMipLevelRangeMemorySize(600, 300, 1, PF_RGBA8, 2, 8) == 59600)
	B3D_TEST_ASSERT(PixelUtility::GetMipLevelRangeMemorySize(600, 300, 1, PF_RGBA8, 0, 1) == 720000)
}

void ImporterTestSuite::TestResourceLoadMissingDependency()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-resource-missing-dependency-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const String name = "sprite";
	const Path packagePath = Path::Combine(folder, name + Package::kPackageExtension);
	ScopeGuard unloadPackage([&packagePath]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packagePath);
	});

	// The sprite is saved, its texture never is
	{
		const HTexture texture = GetImporter().Import<Texture>(mImagePath, TextureImportOptions::Create());
		B3D_TEST_ASSERT(texture != nullptr)
		if(texture == nullptr)
			return;

		const HSpriteTexture sprite = SpriteTexture::Create(texture);
		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(sprite, folder, name))
	}

	GetResources().UnloadAllUnused();

	HResource loadedHandle;
	{
		LoggingScope logScope(*this);
		logScope.ExpectWarning("doesn't exist");

		loadedHandle = GetResources().Load(Path(packagePath.ToString() + "/" + name), ResourceLoadOptions(false));
	}

	B3D_TEST_ASSERT(loadedHandle != nullptr && loadedHandle.IsLoaded(false))

	// At the second level: A references B, which references C, which is never saved
	const Path packageAPath = Path::Combine(folder, String("missingA") + Package::kPackageExtension);
	const Path packageBPath = Path::Combine(folder, String("missingB") + Package::kPackageExtension);
	ScopeGuard unloadChainPackages([&packageAPath, &packageBPath]()
	{
		ResourceListenerManager::Instance().Update();
		GetResources().UnloadAllUnused();
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packageAPath);
		GetPackageManager().UnloadPackage(packageBPath);
	});

	{
		const HResource resC = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(8, 1) });
		const HResource resB = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(8, 1) });
		const HResource resA = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(8, 1) });
		B3DRTTICast<UnitTestStreamableResource>(resB.GetShared())->Dependency = resC;
		B3DRTTICast<UnitTestStreamableResource>(resA.GetShared())->Dependency = resB;

		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(resB, folder, "missingB"))
		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(resA, folder, "missingA"))
	}

	HResource handleA;
	{
		LoggingScope logScope(*this);
		logScope.ExpectWarning("doesn't exist");

		handleA = GetResources().Load(Path(packageAPath.ToString() + "/missingA"), ResourceLoadOptions(false));
	}

	B3D_TEST_ASSERT(handleA.IsLoaded(false))
	const TShared<UnitTestStreamableResource> resourceA = handleA.IsLoaded(false) ? B3DRTTICast<UnitTestStreamableResource>(handleA.GetShared()) : nullptr;
	B3D_TEST_ASSERT(resourceA != nullptr && resourceA->Dependency.IsLoaded(false))
}

void ImporterTestSuite::TestResourceLoadNoDoubleDeserialization()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-resource-load-dedup-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path depPackagePath = Path::Combine(folder, String("dep") + Package::kPackageExtension);
	const Path resAPackagePath = Path::Combine(folder, String("resA") + Package::kPackageExtension);
	const Path resBPackagePath = Path::Combine(folder, String("resB") + Package::kPackageExtension);
	const Path resAPath(resAPackagePath.ToString() + "/resA");
	const Path resBPath(resBPackagePath.ToString() + "/resB");

	UUID depId;
	UUID resAId;
	UUID resBId;
	ScopeGuard cleanup([&]()
	{
		UnitTestStreamableResource::sOnDeserialize = nullptr;
		UnitTestStreamingData::sOnDeserialize = nullptr;
		ResourceListenerManager::Instance().Update();
		if(!resBId.Empty())
			GetResources().GetOrCreateResourceHandle(resBId).Destroy();
		if(!resAId.Empty())
			GetResources().GetOrCreateResourceHandle(resAId).Destroy();
		if(!depId.Empty())
			GetResources().GetOrCreateResourceHandle(depId).Destroy();
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(resBPackagePath);
		GetPackageManager().UnloadPackage(resAPackagePath);
		GetPackageManager().UnloadPackage(depPackagePath);
	});

	const auto fnCreatePart = [](u32 byteCount, u8 value)
	{
		const TShared<MemoryDataStream> part = B3DMakeShared<MemoryDataStream>(byteCount);
		memset(part->Data(), value, byteCount);
		return part;
	};

	{
		const HResource dep = UnitTestStreamableResource::Create({ fnCreatePart(16, 10) });
		depId = dep.GetId();
		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(dep, folder, "dep"))

		const HResource resA = UnitTestStreamableResource::Create({ fnCreatePart(16, 1), fnCreatePart(32, 2) });
		resAId = resA.GetId();
		B3DRTTICast<UnitTestStreamableResource>(resA.GetShared())->Dependency = dep;
		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(resA, folder, "resA"))

		const HResource resB = UnitTestStreamableResource::Create({ fnCreatePart(16, 3) });
		resBId = resB.GetId();
		B3DRTTICast<UnitTestStreamableResource>(resB.GetShared())->Dependency = dep;
		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(resB, folder, "resB"))
	}

	GetResources().UnloadAllUnused();

	// Collect StreamingData IDs for resA and dep
	const Vector<UUID> resAStreamingIds = CreateSortedStreamingDataIdList(resAId);
	const Vector<UUID> depStreamingIds = CreateSortedStreamingDataIdList(depId);

	// Track OnResourceLoaded / OnResourceDestroyed to ensure StreamingData never trigger external events
	Mutex eventMutex;
	UnorderedSet<UUID> loadedEventIds;
	UnorderedMap<UUID, u32> loadedEventCounts;
	UnorderedSet<UUID> destroyedEventIds;
	HEvent loadedConn = GetResources().OnResourceLoaded.Connect([&](const HResource& handle)
	{
		Lock lock(eventMutex);
		loadedEventIds.insert(handle.GetId());
		loadedEventCounts[handle.GetId()]++;
	});
	HEvent destroyedConn = GetResources().OnResourceDestroyed.Connect([&](const UUID& id)
	{
		Lock lock(eventMutex);
		destroyedEventIds.insert(id);
	});
	ScopeGuard disconnectEvents([&]()
	{
		loadedConn.Disconnect();
		destroyedConn.Disconnect();
	});

	// 1. Concurrent async + async + sync loads of the same resource (with dependencies and StreamingData)
	{
		Mutex countMutex;
		UnorderedMap<UUID, u32> resourceDeserializations;
		UnorderedMap<UUID, u32> streamingDeserializations;
		SignalEvent resADeserializing;
		SignalEvent allowContinue;

		UnitTestStreamableResource::sOnDeserialize = [&](const UUID& id)
		{
			{
				Lock lock(countMutex);
				resourceDeserializations[id]++;
			}
			if(id == resAId)
			{
				resADeserializing.Signal();
				allowContinue.Wait();
			}
		};
		UnitTestStreamingData::sOnDeserialize = [&](const UUID& id)
		{
			Lock lock(countMutex);
			streamingDeserializations[id]++;
		};

		HResource h1 = GetResources().Load(resAPath, ResourceLoadOptions(true, true));
		B3D_TEST_ASSERT(resADeserializing.WaitFor(std::chrono::seconds(10)))

		HResource h2 = GetResources().Load(resAPath, ResourceLoadOptions(true, true));
		HResource h3 = GetResources().Load(resAPath, ResourceLoadOptions(true, false));

		// Trigger a synchronous load on another thread while the async load is in progress; it must wait and not re-deserialize
		SignalEvent syncThreadStarted;
		std::atomic<bool> syncLoadReturned { false };
		HResource h4;
		std::thread syncThread([&]()
		{
			syncThreadStarted.Signal();
			h4 = GetResources().Load(resAPath, ResourceLoadOptions(false, true));
			syncLoadReturned.store(true, std::memory_order_release);
		});

		B3D_TEST_ASSERT(syncThreadStarted.WaitFor(std::chrono::seconds(10)))
		allowContinue.Signal();
		syncThread.join();

		h1.BlockUntilLoaded();
		h2.BlockUntilLoaded();
		h3.BlockUntilLoaded();

		B3D_TEST_ASSERT(syncLoadReturned.load(std::memory_order_acquire))
		B3D_TEST_ASSERT(h4 != nullptr && h4.IsLoaded(false))
		B3D_TEST_ASSERT(h1 == h2 && h2 == h3 && h3 == h4)
		B3D_TEST_ASSERT(resourceDeserializations[resAId] == 1)
		B3D_TEST_ASSERT(resourceDeserializations[depId] == 1)

		{
			const TShared<UnitTestStreamableResource> loadedA = B3DRTTICast<UnitTestStreamableResource>(h4.GetShared());
			const TShared<UnitTestStreamableResource> loadedDependency = loadedA != nullptr ? B3DRTTICast<UnitTestStreamableResource>(loadedA->Dependency.GetShared()) : nullptr;
			B3D_TEST_ASSERT(loadedA != nullptr && loadedA->LoadStreamingDataCallCount == 1)
			B3D_TEST_ASSERT(loadedDependency != nullptr && loadedDependency->LoadStreamingDataCallCount == 1)
		}

		// The synchronous load returns after both handles are marked loaded, which raises the event once each
		{
			Lock lock(eventMutex);
			B3D_TEST_ASSERT(loadedEventCounts[resAId] == 1)
			B3D_TEST_ASSERT(loadedEventCounts[depId] == 1)
		}

		for(const UUID& sdId : resAStreamingIds)
		{
			B3D_TEST_ASSERT(streamingDeserializations[sdId] == 0)
			B3D_TEST_ASSERT(!GetResources().IsLoaded(sdId))
			B3D_TEST_ASSERT(loadedEventIds.find(sdId) == loadedEventIds.end())
			B3D_TEST_ASSERT(destroyedEventIds.find(sdId) == destroyedEventIds.end())
		}
		for(const UUID& sdId : depStreamingIds)
		{
			B3D_TEST_ASSERT(streamingDeserializations[sdId] == 0)
			B3D_TEST_ASSERT(!GetResources().IsLoaded(sdId))
			B3D_TEST_ASSERT(loadedEventIds.find(sdId) == loadedEventIds.end())
			B3D_TEST_ASSERT(destroyedEventIds.find(sdId) == destroyedEventIds.end())
		}

		// Verify all 4 KeepInternalReference counts were accounted for cleanly
		h1.ReleaseInternalReference();
		h2.ReleaseInternalReference();
		h3.ReleaseInternalReference();
		h4.ReleaseInternalReference();
		h1 = nullptr;
		h2 = nullptr;
		h3 = nullptr;
		h4 = nullptr;
		ResourceListenerManager::Instance().Update();
		GetResources().UnloadAllUnused();
		B3D_TEST_ASSERT(!GetResources().IsLoaded(resAId))
		B3D_TEST_ASSERT(!GetResources().IsLoaded(depId))
	}

	// 2. Upgrading an in-progress LoadDependencies=false load to LoadDependencies=true does not re-deserialize self or StreamingData
	{
		Mutex countMutex;
		UnorderedMap<UUID, u32> resourceDeserializations;
		UnorderedMap<UUID, u32> streamingDeserializations;
		SignalEvent resADeserializing;
		SignalEvent allowContinue;

		UnitTestStreamableResource::sOnDeserialize = [&](const UUID& id)
		{
			{
				Lock lock(countMutex);
				resourceDeserializations[id]++;
			}
			if(id == resAId)
			{
				resADeserializing.Signal();
				allowContinue.Wait();
			}
		};
		UnitTestStreamingData::sOnDeserialize = [&](const UUID& id)
		{
			Lock lock(countMutex);
			streamingDeserializations[id]++;
		};

		HResource hNoDeps = GetResources().Load(resAPath, ResourceLoadOptions(true, false));
		B3D_TEST_ASSERT(resADeserializing.WaitFor(std::chrono::seconds(10)))

		HResource hWithDeps = GetResources().Load(resAPath, ResourceLoadOptions(true, true));
		allowContinue.Signal();

		// Synchronously wait for the in-progress dependency load to finish completely before checking and unloading
		HResource hSyncWait = GetResources().Load(resAPath, ResourceLoadOptions(false, true));
		B3D_TEST_ASSERT(hSyncWait != nullptr && hSyncWait.IsLoaded(false))

		{
			const TShared<UnitTestStreamableResource> loadedA = B3DRTTICast<UnitTestStreamableResource>(hWithDeps.GetShared());
			B3D_TEST_ASSERT(loadedA != nullptr && loadedA->Dependency != nullptr && loadedA->Dependency.IsLoaded(false))
		}

		B3D_TEST_ASSERT(resourceDeserializations[resAId] == 1)
		B3D_TEST_ASSERT(resourceDeserializations[depId] == 1)
		for(const UUID& sdId : resAStreamingIds)
			B3D_TEST_ASSERT(streamingDeserializations[sdId] == 0)

		hNoDeps = nullptr;
		hWithDeps = nullptr;
		hSyncWait = nullptr;
		ResourceListenerManager::Instance().Update();
		GetResources().UnloadAllUnused(); // Unloads resA (releasing resA->Dependency)
		GetResources().UnloadAllUnused(); // Unloads dep now that resA is gone
		B3D_TEST_ASSERT(!GetResources().IsLoaded(resAId))
		B3D_TEST_ASSERT(!GetResources().IsLoaded(depId))
	}

	// 3. Loading dependencies of an already-loaded resource does not re-deserialize self or its StreamingData
	{
		Mutex countMutex;
		UnorderedMap<UUID, u32> resourceDeserializations;
		UnorderedMap<UUID, u32> streamingDeserializations;

		UnitTestStreamableResource::sOnDeserialize = [&](const UUID& id)
		{
			Lock lock(countMutex);
			resourceDeserializations[id]++;
		};
		UnitTestStreamingData::sOnDeserialize = [&](const UUID& id)
		{
			Lock lock(countMutex);
			streamingDeserializations[id]++;
		};

		HResource hNoDeps = GetResources().Load(resAPath, ResourceLoadOptions(false, false));
		B3D_TEST_ASSERT(hNoDeps != nullptr && hNoDeps.IsLoaded(false))
		B3D_TEST_ASSERT(resourceDeserializations[resAId] == 1)
		B3D_TEST_ASSERT(resourceDeserializations[depId] == 0)

		HResource hWithDeps = GetResources().Load(resAPath, ResourceLoadOptions(false, true));
		B3D_TEST_ASSERT(hWithDeps != nullptr && hWithDeps.IsLoaded(false))
		B3D_TEST_ASSERT(hWithDeps == hNoDeps)
		B3D_TEST_ASSERT(resourceDeserializations[resAId] == 1)
		B3D_TEST_ASSERT(resourceDeserializations[depId] == 1)
		for(const UUID& sdId : resAStreamingIds)
			B3D_TEST_ASSERT(streamingDeserializations[sdId] == 0)

		hNoDeps = nullptr;
		hWithDeps = nullptr;
		ResourceListenerManager::Instance().Update();
		GetResources().UnloadAllUnused();
		GetResources().UnloadAllUnused();
		B3D_TEST_ASSERT(!GetResources().IsLoaded(resAId))
		B3D_TEST_ASSERT(!GetResources().IsLoaded(depId))
	}

	// 4. Shared dependency across two concurrently loading resources is deserialized only once
	{
		Mutex countMutex;
		UnorderedMap<UUID, u32> resourceDeserializations;
		UnorderedMap<UUID, u32> streamingDeserializations;
		SignalEvent depDeserializing;
		SignalEvent allowContinue;

		UnitTestStreamableResource::sOnDeserialize = [&](const UUID& id)
		{
			{
				Lock lock(countMutex);
				resourceDeserializations[id]++;
			}
			if(id == depId)
			{
				depDeserializing.Signal();
				allowContinue.Wait();
			}
		};
		UnitTestStreamingData::sOnDeserialize = [&](const UUID& id)
		{
			Lock lock(countMutex);
			streamingDeserializations[id]++;
		};

		HResource hA = GetResources().Load(resAPath, ResourceLoadOptions(true, true));
		B3D_TEST_ASSERT(depDeserializing.WaitFor(std::chrono::seconds(10)))

		HResource hB = GetResources().Load(resBPath, ResourceLoadOptions(true, true));
		allowContinue.Signal();

		hA.BlockUntilLoaded();
		hB.BlockUntilLoaded();

		B3D_TEST_ASSERT(hA.IsLoaded(false) && hB.IsLoaded(false))
		B3D_TEST_ASSERT(resourceDeserializations[resAId] == 1)
		B3D_TEST_ASSERT(resourceDeserializations[resBId] == 1)
		B3D_TEST_ASSERT(resourceDeserializations[depId] == 1)
		for(const UUID& sdId : depStreamingIds)
			B3D_TEST_ASSERT(streamingDeserializations[sdId] == 0)

		hA = nullptr;
		hB = nullptr;
		B3D_TEST_ASSERT(UnloadUnusedResources({ resAId, resBId, depId }))
	}
}

void ImporterTestSuite::TestResourceLoadAllLevels()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-resource-load-levels-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packageAPath = Path::Combine(folder, String("levelA") + Package::kPackageExtension);
	const Path packageBPath = Path::Combine(folder, String("levelB") + Package::kPackageExtension);
	const Path packageCPath = Path::Combine(folder, String("levelC") + Package::kPackageExtension);
	const Path resAPath(packageAPath.ToString() + "/levelA");
	const Path resBPath(packageBPath.ToString() + "/levelB");

	UUID resAId;
	UUID resBId;
	UUID resCId;
	ScopeGuard cleanup([&]()
	{
		UnitTestStreamableResource::sOnDeserialize = nullptr;
		ResourceListenerManager::Instance().Update();
		for(const UUID& id : { resAId, resBId, resCId })
		{
			if(!id.Empty())
				GetResources().GetOrCreateResourceHandle(id).Destroy();
		}

		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packageAPath);
		GetPackageManager().UnloadPackage(packageBPath);
		GetPackageManager().UnloadPackage(packageCPath);
	});

	// A references B, which references C, each in a package of its own
	{
		const HResource resC = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(8, 1) });
		const HResource resB = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(8, 1) });
		const HResource resA = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(8, 1) });
		resAId = resA.GetId();
		resBId = resB.GetId();
		resCId = resC.GetId();

		B3DRTTICast<UnitTestStreamableResource>(resB.GetShared())->Dependency = resC;
		B3DRTTICast<UnitTestStreamableResource>(resA.GetShared())->Dependency = resB;

		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(resC, folder, "levelC"))
		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(resB, folder, "levelB"))
		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(resA, folder, "levelA"))
	}

	// Returns the handle the loaded resource references
	const auto fnGetDependency = [](const HResource& handle)
	{
		if(!handle.IsLoaded(false))
			return HResource();

		const TShared<UnitTestStreamableResource> resource = B3DRTTICast<UnitTestStreamableResource>(handle.GetShared());
		return resource != nullptr ? resource->Dependency : HResource();
	};

	// BlockUntilLoaded() returns once the handles are marked loaded, which can be just before OnResourceLoaded is raised. The event gives
	// ResourceListenerManager a handle until its next Update(), so unloading first waits for the events of the resources that loaded.
	SignalEvent resALoadedEvent;
	SignalEvent resBLoadedEvent;
	SignalEvent resCLoadedEvent;
	HEvent loadedConnection = GetResources().OnResourceLoaded.Connect([&](const HResource& handle)
	{
		if(handle.GetId() == resAId)
			resALoadedEvent.Signal();
		else if(handle.GetId() == resBId)
			resBLoadedEvent.Signal();
		else if(handle.GetId() == resCId)
			resCLoadedEvent.Signal();
	});
	ScopeGuard disconnectLoaded([&loadedConnection]() { loadedConnection.Disconnect(); });

	const auto fnUnload = [&](std::initializer_list<SignalEvent*> loadedEvents)
	{
		for(SignalEvent* loadedEvent : loadedEvents)
			B3D_TEST_ASSERT(loadedEvent->WaitFor(std::chrono::seconds(10)))

		for(SignalEvent* loadedEvent : { &resALoadedEvent, &resBLoadedEvent, &resCLoadedEvent })
			loadedEvent->Reset();

		B3D_TEST_ASSERT(UnloadUnusedResources({ resAId, resBId, resCId }))
	};

	fnUnload({});

	// Synchronous: returns with every level loaded
	{
		const HResource handleA = GetResources().Load(resAPath, ResourceLoadOptions(false, true));
		const HResource handleB = fnGetDependency(handleA);
		const HResource handleC = fnGetDependency(handleB);
		B3D_TEST_ASSERT(handleA.IsLoaded(false) && handleB.IsLoaded(false) && handleC.IsLoaded(false))
		B3D_TEST_ASSERT(handleC.GetId() == resCId)
	}

	fnUnload({ &resALoadedEvent, &resBLoadedEvent, &resCLoadedEvent });

	// Dependencies get no internal references, so releasing A's unloads B and C as well, without UnloadAllUnused()
	{
		HResource handleA = GetResources().Load(resAPath, ResourceLoadOptions(false, true));
		B3D_TEST_ASSERT(handleA.IsLoaded(false))

		for(SignalEvent* loadedEvent : { &resALoadedEvent, &resBLoadedEvent, &resCLoadedEvent })
		{
			B3D_TEST_ASSERT(loadedEvent->WaitFor(std::chrono::seconds(10)))
			loadedEvent->Reset();
		}

		ResourceListenerManager::Instance().Update();

		GetResources().ReleaseInternalReference(handleA);
		handleA = nullptr;
		B3D_TEST_ASSERT(!GetResources().IsLoaded(resAId) && !GetResources().IsLoaded(resBId) && !GetResources().IsLoaded(resCId))
	}

	fnUnload({});

	// Asynchronous, with C's deserialization held back: neither A nor B is marked loaded until C is
	{
		SignalEvent resBDeserialized;
		SignalEvent resCDeserializing;
		SignalEvent allowResC;
		UnitTestStreamableResource::sOnDeserialize = [&](const UUID& id)
		{
			if(id == resBId)
				resBDeserialized.Signal();
			else if(id == resCId)
			{
				resCDeserializing.Signal();
				allowResC.Wait();
			}
		};

		const HResource handleA = GetResources().Load(resAPath, ResourceLoadOptions(true, true));
		B3D_TEST_ASSERT(resBDeserialized.WaitFor(std::chrono::seconds(10)))
		B3D_TEST_ASSERT(resCDeserializing.WaitFor(std::chrono::seconds(10)))

		const HResource handleB = GetResources().GetOrCreateResourceHandle(resBId);
		B3D_TEST_ASSERT(!handleA.IsLoaded(false) && !handleB.IsLoaded(false))

		allowResC.Signal();
		handleA.BlockUntilLoaded(false);
		UnitTestStreamableResource::sOnDeserialize = nullptr;

		B3D_TEST_ASSERT(handleB.IsLoaded(false) && fnGetDependency(handleA) == handleB && fnGetDependency(handleB).IsLoaded(false))
	}

	fnUnload({ &resALoadedEvent, &resBLoadedEvent, &resCLoadedEvent });

	// A load of B without dependencies, while A's dependencies load waits for C: returns B loaded, deserialized once
	{
		Mutex countMutex;
		u32 resBDeserializations = 0;
		SignalEvent resCDeserializing;
		SignalEvent allowResC;
		UnitTestStreamableResource::sOnDeserialize = [&](const UUID& id)
		{
			if(id == resBId)
			{
				Lock lock(countMutex);
				resBDeserializations++;
			}
			else if(id == resCId)
			{
				resCDeserializing.Signal();
				allowResC.Wait();
			}
		};

		const HResource handleA = GetResources().Load(resAPath, ResourceLoadOptions(true, true));
		B3D_TEST_ASSERT(resCDeserializing.WaitFor(std::chrono::seconds(10)))

		const HResource handleB = GetResources().Load(resBPath, ResourceLoadOptions(false, false));
		B3D_TEST_ASSERT(handleB.IsLoaded(false))
		B3D_TEST_ASSERT(!handleA.IsLoaded(false))

		allowResC.Signal();
		handleA.BlockUntilLoaded(false);
		UnitTestStreamableResource::sOnDeserialize = nullptr;

		B3D_TEST_ASSERT(fnGetDependency(handleA) == handleB)
		Lock lock(countMutex);
		B3D_TEST_ASSERT(resBDeserializations == 1)
	}

	fnUnload({ &resALoadedEvent, &resBLoadedEvent, &resCLoadedEvent });

	// Without dependencies, only A loads
	{
		const HResource handleA = GetResources().Load(resAPath, ResourceLoadOptions(false, false));
		B3D_TEST_ASSERT(handleA.IsLoaded(false))
		B3D_TEST_ASSERT(!GetResources().IsLoaded(resBId) && !GetResources().IsLoaded(resCId))
	}

	fnUnload({ &resALoadedEvent });
}

void ImporterTestSuite::TestResourceLoadCircularDependency()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-resource-load-cycle-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packageAPath = Path::Combine(folder, String("cycleA") + Package::kPackageExtension);
	const Path packageBPath = Path::Combine(folder, String("cycleB") + Package::kPackageExtension);
	const Path resAPath(packageAPath.ToString() + "/cycleA");
	const Path resBPath(packageBPath.ToString() + "/cycleB");

	UUID resAId;
	UUID resBId;
	ScopeGuard cleanup([&]()
	{
		UnitTestStreamableResource::sOnDeserialize = nullptr;
		ResourceListenerManager::Instance().Update();
		if(!resAId.Empty())
			GetResources().GetOrCreateResourceHandle(resAId).Destroy();
		if(!resBId.Empty())
			GetResources().GetOrCreateResourceHandle(resBId).Destroy();
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packageBPath);
		GetPackageManager().UnloadPackage(packageAPath);
	});

	{
		const HResource resA = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(8, 1) });
		const HResource resB = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(8, 1) });
		resAId = resA.GetId();
		resBId = resB.GetId();

		B3DRTTICast<UnitTestStreamableResource>(resA.GetShared())->Dependency = resB;
		B3DRTTICast<UnitTestStreamableResource>(resB.GetShared())->Dependency = resA;

		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(resA, folder, "cycleA"))
		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(resB, folder, "cycleB"))

		// Break the cycle before unloading so both can be unloaded cleanly
		B3DRTTICast<UnitTestStreamableResource>(resA.GetShared())->Dependency = nullptr;
		B3DRTTICast<UnitTestStreamableResource>(resB.GetShared())->Dependency = nullptr;
	}

	GetResources().UnloadAllUnused();

	Mutex countMutex;
	UnorderedMap<UUID, u32> resourceDeserializations;
	UnitTestStreamableResource::sOnDeserialize = [&](const UUID& id)
	{
		Lock lock(countMutex);
		resourceDeserializations[id]++;
	};

	// True if the resource is loaded, and so is the resource it references
	const auto fnIsDependencyLoaded = [](const HResource& handle)
	{
		if(!handle.IsLoaded(false))
			return false;

		const TShared<UnitTestStreamableResource> resource = B3DRTTICast<UnitTestStreamableResource>(handle.GetShared());
		return resource != nullptr && resource->Dependency.IsLoaded(false);
	};

	const auto fnCheckDeserializedOnce = [&]()
	{
		Lock lock(countMutex);
		B3D_TEST_ASSERT(resourceDeserializations[resAId] == 1)
		B3D_TEST_ASSERT(resourceDeserializations[resBId] == 1)
		resourceDeserializations.clear();
	};

	// BlockUntilLoaded() returns once the handle is marked loaded, which can be just before OnResourceLoaded is raised. The event gives
	// ResourceListenerManager a handle until its next Update(), so unloading first waits for both events.
	SignalEvent resALoadedEvent;
	SignalEvent resBLoadedEvent;
	HEvent loadedConnection = GetResources().OnResourceLoaded.Connect([&](const HResource& handle)
	{
		if(handle.GetId() == resAId)
			resALoadedEvent.Signal();
		else if(handle.GetId() == resBId)
			resBLoadedEvent.Signal();
	});
	ScopeGuard disconnectLoaded([&loadedConnection]() { loadedConnection.Disconnect(); });

	// Breaks the reference cycle, so both can be unloaded
	const auto fnUnload = [&](HResource& handleA, HResource& handleB)
	{
		B3D_TEST_ASSERT(resALoadedEvent.WaitFor(std::chrono::seconds(10)) && resBLoadedEvent.WaitFor(std::chrono::seconds(10)))
		resALoadedEvent.Reset();
		resBLoadedEvent.Reset();

		for(HResource* handle : { &handleA, &handleB })
		{
			if(handle->IsLoaded(false))
				B3DRTTICast<UnitTestStreamableResource>(handle->GetShared())->Dependency = nullptr;

			*handle = nullptr;
		}

		B3D_TEST_ASSERT(UnloadUnusedResources({ resAId, resBId }))
	};

	// Whether the loads overlap depends on timing, so each case runs a few times
	for(u32 iteration = 0; iteration < 4; ++iteration)
	{
		// Synchronous loads on two threads: each returns only once the other resource is loaded too
		HResource hA;
		HResource hB;
		bool isBLoadedWithA = false;
		bool isALoadedWithB = false;
		std::thread threadA([&]()
		{
			hA = GetResources().Load(resAPath, ResourceLoadOptions(false, true));
			isBLoadedWithA = fnIsDependencyLoaded(hA);
		});
		std::thread threadB([&]()
		{
			hB = GetResources().Load(resBPath, ResourceLoadOptions(false, true));
			isALoadedWithB = fnIsDependencyLoaded(hB);
		});
		threadA.join();
		threadB.join();

		B3D_TEST_ASSERT(isBLoadedWithA && isALoadedWithB)
		fnCheckDeserializedOnce();
		fnUnload(hA, hB);

		// An asynchronous load, then a synchronous load of the other resource
		hA = GetResources().Load(resAPath, ResourceLoadOptions(true, true));
		hB = GetResources().Load(resBPath, ResourceLoadOptions(false, true));
		B3D_TEST_ASSERT(fnIsDependencyLoaded(hB))

		hA.BlockUntilLoaded(false);
		B3D_TEST_ASSERT(fnIsDependencyLoaded(hA))
		fnCheckDeserializedOnce();
		fnUnload(hA, hB);
	}
}

void ImporterTestSuite::TestResourceLoadProgress()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-resource-load-progress-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path resourcePackagePath = Path::Combine(folder, String("resource") + Package::kPackageExtension);
	const Path dependencyPackagePath = Path::Combine(folder, String("dependency") + Package::kPackageExtension);
	const Path otherFormatPackagePath = Path::Combine(folder, String("other-format") + Package::kPackageExtension);
	const Vector<StreamingDataFormat> previousFormats = GetResources().GetSupportedStreamingDataFormats();
	ScopeGuard cleanup([&]()
	{
		UnitTestStreamableResource::sOnLoadStreamingData = nullptr;
		ResourceListenerManager::Instance().Update();
		GetResources().UnloadAllUnused();
		GetResources().UnloadAllUnused();
		GetResources().SetSupportedStreamingDataFormats(previousFormats);
		GetPackageManager().UnloadPackage(resourcePackagePath);
		GetPackageManager().UnloadPackage(dependencyPackagePath);
		GetPackageManager().UnloadPackage(otherFormatPackagePath);
	});

	UUID resourceId;
	UUID dependencyId;
	UUID otherFormatId;
	{
		const HResource dependency = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(100 * 1024, 1) });
		const HResource resource = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(200 * 1024, 2), CreateStreamingDataTestBytes(100 * 1024, 3) });
		B3DRTTICast<UnitTestStreamableResource>(resource.GetShared())->Dependency = dependency;
		resourceId = resource.GetId();
		dependencyId = dependency.GetId();

		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(dependency, folder, "dependency"))
		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(resource, folder, "resource"))

		// The only part of the dependency, in another format, which the load uses instead of the generic one
		const TShared<UnitTestStreamingMetaData> metaData = B3DMakeShared<UnitTestStreamingMetaData>(0);
		metaData->Format = StreamingDataFormat("OtherFormat");

		const TShared<StreamingData> streamingData = UnitTestStreamingData::CreateShared(metaData, CreateStreamingDataTestBytes(150 * 1024, 4));
		streamingData->SetId(UUIDGenerator::GenerateRandom());
		streamingData->SetName("Part0");
		otherFormatId = streamingData->GetId();

		const TShared<Package> otherFormatPackage = Package::Create("other-format");
		{
			TUnique<PackageReadLock> readLock;
			B3D_TEST_ASSERT(GetPackageManager().AcquireReadLock(dependencyPackagePath, AcquirePackageReadLockOptions(), readLock) == AcquirePackageLockResult::Acquired)
			if(readLock == nullptr || readLock->GetPackage() == nullptr)
				return;

			StreamingData::AddToPackages(*readLock->GetPackage(), dependencyId, { streamingData }, *otherFormatPackage, Path::kBlank);
		}

		B3D_TEST_ASSERT(GetPackageManager().SavePackage(otherFormatPackage, otherFormatPackagePath, PackageManagerSavePackageOptions()) != nullptr)
		GetResources().SetSupportedStreamingDataFormats({ metaData->Format });
	}

	// The resource keeps its dependency loaded
	GetResources().UnloadAllUnused();
	GetResources().UnloadAllUnused();

	// Returns the number of bytes a load of the package's resource reads. The package holds that resource and its StreamingData, and nothing else.
	const auto fnGetLoadByteCount = [this](const Path& packagePath)
	{
		u64 byteCount = 0;

		TUnique<PackageReadLock> readLock;
		B3D_TEST_ASSERT(GetPackageManager().AcquireReadLock(packagePath, AcquirePackageReadLockOptions(), readLock) == AcquirePackageLockResult::Acquired)
		if(readLock != nullptr)
		{
			for(const UUID& id : readLock->GetPackage()->CreateResourceIdList())
				byteCount += readLock->GetPackage()->GetResourceSizeInDataStream(id);
		}

		return byteCount;
	};

	const u64 resourceByteCount = fnGetLoadByteCount(resourcePackagePath);
	const u64 dependencyByteCount = GetPackageManager().GetResourceSizeInDataStream(dependencyId) + GetPackageManager().GetResourceSizeInDataStream(otherFormatId);
	B3D_TEST_ASSERT(resourceByteCount > 300 * 1024 && dependencyByteCount > 150 * 1024 && dependencyByteCount < 200 * 1024)

	TAsyncOp<Result> heldOperation;
	SignalEvent dependencyLoadStarted;
	UnitTestStreamableResource::sOnLoadStreamingData = [&](const UUID& id)
	{
		if(id == dependencyId)
		{
			dependencyLoadStarted.Signal();
			return heldOperation;
		}

		TAsyncOp<Result> completedOperation;
		completedOperation.CompleteOperation(Result::Success());
		return completedOperation;
	};

	// Keeps the load of the dependency from starting
	TUnique<PackageWriteLock> dependencyWriteLock;
	B3D_TEST_ASSERT(GetPackageManager().AcquireWriteLock(dependencyPackagePath, AcquirePackageWriteLockOptions(), dependencyWriteLock) == AcquirePackageLockResult::Acquired)

	const HResource resource = GetResources().Load(resourceId, ResourceLoadOptions(true, true));
	const HResource dependency = GetResources().GetOrCreateResourceHandle(dependencyId);

	// The dependency counts from when the load finds it, which can be after the resource itself is loaded
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while((!GetResources().IsLoaded(resourceId, false) || GetResources().GetLoadProgress(resource) == 1.0f) && std::chrono::steady_clock::now() < deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));

	// The resource itself is loaded, but the load of its dependency hasn't started
	const float expectedProgress = (float)((double)resourceByteCount / (double)(resourceByteCount + dependencyByteCount));
	B3D_TEST_ASSERT(GetResources().IsLoaded(resourceId, false) && !GetResources().IsLoaded(dependencyId, true) && !resource.IsLoaded(false))
	B3D_TEST_ASSERT(std::abs(GetResources().GetLoadProgress(resource) - expectedProgress) < 0.0001f)

	// The load of the dependency started, but isn't finished
	dependencyWriteLock = nullptr;
	B3D_TEST_ASSERT(dependencyLoadStarted.WaitFor(std::chrono::seconds(10)))
	B3D_TEST_ASSERT(GetResources().IsLoaded(dependencyId, true) && !resource.IsLoaded(false))
	B3D_TEST_ASSERT(std::abs(GetResources().GetLoadProgress(resource) - expectedProgress) < 0.0001f)
	B3D_TEST_ASSERT(GetResources().GetLoadProgress(dependency) == 0.0f)

	heldOperation.CompleteOperation(Result::Success());
	resource.BlockUntilLoaded(false);

	B3D_TEST_ASSERT(GetResources().GetLoadProgress(resource) == 1.0f && GetResources().GetLoadProgress(dependency) == 1.0f)

	// On another thread, so that the test fails instead of hanging if the progress waits for the lock
	TUnique<PackageWriteLock> writeLock;
	B3D_TEST_ASSERT(GetPackageManager().AcquireWriteLock(resourcePackagePath, AcquirePackageWriteLockOptions(), writeLock) == AcquirePackageLockResult::Acquired)

	float progressWhileLocked = 0.0f;
	SignalEvent progressReturned;
	std::thread progressThread([&]()
	{
		progressWhileLocked = GetResources().GetLoadProgress(resource);
		progressReturned.Signal();
	});

	B3D_TEST_ASSERT(progressReturned.WaitFor(std::chrono::seconds(10)))
	writeLock = nullptr;
	progressThread.join();
	B3D_TEST_ASSERT(progressWhileLocked == 1.0f)

	const HResource runtimeResource = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(8, 1) });
	B3D_TEST_ASSERT(GetResources().GetLoadProgress(runtimeResource) == 1.0f)
}

void ImporterTestSuite::TestPackageManagerResourceSize()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-package-manager-resource-size-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("resource") + Package::kPackageExtension);
	ScopeGuard unloadPackage([&packagePath]() { GetPackageManager().UnloadPackage(packagePath); });

	// Returns the size of all resources in the package, after checking that the package manager returns the same size for each
	const auto fnCheckSizes = [&]()
	{
		u64 byteCount = 0;

		TUnique<PackageReadLock> readLock;
		B3D_TEST_ASSERT(GetPackageManager().AcquireReadLock(packagePath, AcquirePackageReadLockOptions(), readLock) == AcquirePackageLockResult::Acquired)
		if(readLock != nullptr)
		{
			for(const UUID& id : readLock->GetPackage()->CreateResourceIdList())
			{
				const u64 resourceByteCount = readLock->GetPackage()->GetResourceSizeInDataStream(id);
				B3D_TEST_ASSERT(resourceByteCount > 0 && GetPackageManager().GetResourceSizeInDataStream(id) == resourceByteCount)

				byteCount += resourceByteCount;
			}
		}

		return byteCount;
	};

	const HResource resource = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(100 * 1024, 1) });
	B3D_TEST_ASSERT(GetPackageManager().GetResourceSizeInDataStream(resource.GetId()) == 0)

	// Registered by a save
	B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(resource, folder, "resource"))
	const u64 savedByteCount = fnCheckSizes();
	B3D_TEST_ASSERT(savedByteCount > 100 * 1024)

	// Registered by loading the package file
	GetPackageManager().UnloadPackage(packagePath);
	B3D_TEST_ASSERT(GetPackageManager().GetResourceSizeInDataStream(resource.GetId()) == 0)
	B3D_TEST_ASSERT(fnCheckSizes() == savedByteCount)

	// Saved over the registered package with more data
	B3DRTTICast<UnitTestStreamableResource>(resource.GetShared())->Parts.push_back(CreateStreamingDataTestBytes(200 * 1024, 2));
	B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(resource, folder, "resource"))
	B3D_TEST_ASSERT(fnCheckSizes() > savedByteCount + 200 * 1024)
}

void ImporterTestSuite::TestResourceHandleWeakRefAfterStrongUnload()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-weak-handle-reload-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("weakRes") + Package::kPackageExtension);
	const Path resPath(packagePath.ToString() + "/weakRes");

	UUID resId;
	ScopeGuard cleanup([&]()
	{
		ResourceListenerManager::Instance().Update();
		if(!resId.Empty())
			GetResources().GetOrCreateResourceHandle(resId).Destroy();
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packagePath);
	});

	{
		const HResource res = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(8, 1) });
		resId = res.GetId();
		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(res, folder, "weakRes"))
	}

	ResourceListenerManager::Instance().Update();
	GetResources().UnloadAllUnused();
	B3D_TEST_ASSERT(!GetResources().IsLoaded(resId))

	const ResourceLoadOptions syncNoInternalRef(false, false, false);

	// Case 1: Reload while expired weak handle is alive, then drop the new strong handle BEFORE dropping the expired weak handle.
	// Previously, GetOrCreateResourceHandle incremented StrongReferenceCount from 0->1 without incrementing WeakReferenceCount,
	// so dropping the reloaded strong handle freed ResourceHandleData while expiredWeak still referenced it.
	{
		TWeakResourceHandle<Resource> expiredWeak;
		{
			HResource loaded = GetResources().Load(resPath, syncNoInternalRef);
			B3D_TEST_ASSERT(loaded != nullptr && loaded.IsLoaded(false))
			expiredWeak = loaded.GetWeak();
			loaded = nullptr;
			ResourceListenerManager::Instance().Update();
		}

		B3D_TEST_ASSERT(!GetResources().IsLoaded(resId))
		B3D_TEST_ASSERT(expiredWeak.Lock() == nullptr)

		{
			HResource reloaded = GetResources().Load(resPath, syncNoInternalRef);
			B3D_TEST_ASSERT(reloaded != nullptr && reloaded.IsLoaded(false))
			B3D_TEST_ASSERT(reloaded.GetHandleData() != expiredWeak.GetHandleData())
			reloaded = nullptr;
			ResourceListenerManager::Instance().Update();
		}

		// expiredWeak must still be intact and safe to inspect/destroy
		B3D_TEST_ASSERT(!GetResources().IsLoaded(resId))
		B3D_TEST_ASSERT(expiredWeak.GetId() == resId)
		B3D_TEST_ASSERT(expiredWeak.Lock() == nullptr)
	}

	// Case 2: Reload while expired weak handle is alive, then destroy the expired weak handle WHILE the reloaded handle is alive.
	// DestroyHandleData must not erase the reloaded handle's entry from mHandles.
	{
		TWeakResourceHandle<Resource> expiredWeak;
		{
			HResource loaded = GetResources().Load(resPath, syncNoInternalRef);
			B3D_TEST_ASSERT(loaded != nullptr && loaded.IsLoaded(false))
			expiredWeak = loaded.GetWeak();
			loaded = nullptr;
			ResourceListenerManager::Instance().Update();
		}

		HResource reloaded = GetResources().Load(resPath, syncNoInternalRef);
		B3D_TEST_ASSERT(reloaded != nullptr && reloaded.IsLoaded(false))
		B3D_TEST_ASSERT(reloaded.GetHandleData() != expiredWeak.GetHandleData())

		// Destroy expiredWeak while reloaded is still live
		expiredWeak = nullptr;

		// mHandles must still map resId to reloaded's handle data
		HResource lookup = GetResources().GetOrCreateResourceHandle(resId);
		B3D_TEST_ASSERT(lookup.GetHandleData() == reloaded.GetHandleData())
		B3D_TEST_ASSERT(lookup.IsLoaded(false))

		lookup = nullptr;
		reloaded = nullptr;
		ResourceListenerManager::Instance().Update();
		B3D_TEST_ASSERT(!GetResources().IsLoaded(resId))
	}
}

void ImporterTestSuite::TestResourceConcurrentDestroyAndLoad()
{
	const Path folder = FileSystem::GetTemporaryFolderPath() + ("b3d-concurrent-destroy-load-" + UUIDGenerator::GenerateRandom().ToString() + "/");
	FileSystem::CreateFolder(folder);
	ScopeGuard removeFolder([&folder]() { FileSystem::Remove(folder, true); });

	const Path packagePath = Path::Combine(folder, String("concRes") + Package::kPackageExtension);
	const Path resPath(packagePath.ToString() + "/concRes");

	UUID resId;
	ScopeGuard cleanup([&]()
	{
		ResourceListenerManager::Instance().Update();
		if(!resId.Empty())
			GetResources().GetOrCreateResourceHandle(resId).Destroy();
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packagePath);
	});

	{
		const HResource res = UnitTestStreamableResource::Create({ CreateStreamingDataTestBytes(8, 1) });
		resId = res.GetId();
		B3D_TEST_ASSERT(GetResources().SaveAsSinglePackage(res, folder, "concRes"))
	}

	ResourceListenerManager::Instance().Update();
	GetResources().UnloadAllUnused();
	B3D_TEST_ASSERT(!GetResources().IsLoaded(resId))

	const ResourceLoadOptions syncNoInternalRef(false, false, false);

	// 1. Concurrent Load(path) arriving mid-Destroy (triggered by last strong ref dropping to 0)
	{
		HResource loaded = GetResources().Load(resPath, syncNoInternalRef);
		B3D_TEST_ASSERT(loaded != nullptr && loaded.IsLoaded(false))
		ResourceListenerManager::Instance().Update();

		SignalEvent destroyStarted;
		SignalEvent allowDestroyToFinish;
		std::atomic<bool> destroyCompleted{ false };
		std::atomic<bool> loadFinishedBeforeDestroy{ false };

		HEvent destroyedConn = GetResources().OnResourceDestroyed.Connect([&](const UUID& id)
		{
			if(id == resId)
			{
				destroyStarted.Signal();
				allowDestroyToFinish.Wait();
			}
		});
		ScopeGuard disconnectDestroyed([&]() { destroyedConn.Disconnect(); });

		std::thread destroyThread([&]()
		{
			loaded = nullptr;
			destroyCompleted.store(true, std::memory_order_release);
		});

		B3D_TEST_ASSERT(destroyStarted.WaitFor(std::chrono::seconds(10)))

		HResource reloaded;
		SignalEvent loadThreadStarted;
		std::thread loadThread([&]()
		{
			loadThreadStarted.Signal();
			reloaded = GetResources().Load(resPath, syncNoInternalRef);
			if(!destroyCompleted.load(std::memory_order_acquire))
				loadFinishedBeforeDestroy.store(true, std::memory_order_release);
		});

		B3D_TEST_ASSERT(loadThreadStarted.WaitFor(std::chrono::seconds(10)))
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
		B3D_TEST_ASSERT(!loadFinishedBeforeDestroy.load(std::memory_order_acquire))

		allowDestroyToFinish.Signal();
		destroyThread.join();
		loadThread.join();

		B3D_TEST_ASSERT(reloaded != nullptr && reloaded.IsLoaded(false))
		B3D_TEST_ASSERT(!reloaded.GetShared()->IsDestroyed())

		reloaded = nullptr;
		ResourceListenerManager::Instance().Update();
		B3D_TEST_ASSERT(!GetResources().IsLoaded(resId))
	}

	// 2. Concurrent Load(UUID) arriving mid-Destroy (triggered by explicit handle.Destroy() while StrongRef > 0)
	{
		HResource loaded = GetResources().Load(resPath, syncNoInternalRef);
		B3D_TEST_ASSERT(loaded != nullptr && loaded.IsLoaded(false))
		ResourceListenerManager::Instance().Update();

		HResource reloaded;
		SignalEvent destroyStarted;
		SignalEvent loadStarted;
		std::atomic<bool> loadReturned{ false };
		std::thread loadThread([&]()
		{
			destroyStarted.Wait();
			loadStarted.Signal();
			reloaded = GetResources().Load(resId, syncNoInternalRef);
			loadReturned.store(true, std::memory_order_release);
		});

		// Called by Destroy() below
		bool didLoadStartDuringDestroy = false;
		bool didLoadReturnDuringDestroy = false;
		HEvent destroyedConn = GetResources().OnResourceDestroyed.Connect([&](const UUID& id)
		{
			if(id == resId)
			{
				destroyStarted.Signal();
				didLoadStartDuringDestroy = loadStarted.WaitFor(std::chrono::seconds(10));
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
				didLoadReturnDuringDestroy = loadReturned.load(std::memory_order_acquire);
			}
		});
		ScopeGuard disconnectDestroyed([&]() { destroyedConn.Disconnect(); });

		loaded.Destroy();
		destroyStarted.Signal(); // Lets the thread exit if the event wasn't raised
		loadThread.join();

		B3D_TEST_ASSERT(didLoadStartDuringDestroy)
		B3D_TEST_ASSERT(!didLoadReturnDuringDestroy)

		B3D_TEST_ASSERT(reloaded != nullptr && reloaded.IsLoaded(false))
		B3D_TEST_ASSERT(!reloaded.GetShared()->IsDestroyed())

		reloaded = nullptr;
		loaded = nullptr;
		ResourceListenerManager::Instance().Update();
		B3D_TEST_ASSERT(!GetResources().IsLoaded(resId))
	}

	// 3. Stress loop: concurrent release/destroy vs reload across threads
	for(u32 iter = 0; iter < 50; ++iter)
	{
		HResource loaded = GetResources().Load(resPath, syncNoInternalRef);
		B3D_TEST_ASSERT(loaded != nullptr && loaded.IsLoaded(false))
		ResourceListenerManager::Instance().Update();

		HResource reloaded;
		std::thread destroyThread([&]() { loaded = nullptr; });
		std::thread loadThread([&]() { reloaded = GetResources().Load(resId, syncNoInternalRef); });
		destroyThread.join();
		loadThread.join();

		B3D_TEST_ASSERT(reloaded != nullptr && reloaded.IsLoaded(false))
		B3D_TEST_ASSERT(!reloaded.GetShared()->IsDestroyed())

		reloaded = nullptr;
		ResourceListenerManager::Instance().Update();
	}
}

void ImporterTestSuite::TestResourceHandleReplaceResource()
{
	Resources& resources = GetResources();

	HStringTable table = StringTable::Create();
	table->SetString("identifier", StringTable::kDefaultLanguage, "old");

	const UUID tableId = table.GetId();

	u32 modifiedEventCount = 0;
	HEvent modifiedConnection = resources.OnResourceModified.Connect([&](const HResource& resource)
	{
		if(resource.GetId() != tableId)
			return;

		modifiedEventCount++;
		B3D_TEST_ASSERT(B3DStaticResourceCast<StringTable>(resource)->GetString("identifier", StringTable::kDefaultLanguage) == "new")
	});
	ScopeGuard disconnectModified([&modifiedConnection]() { modifiedConnection.Disconnect(); });

	const TShared<StringTable> replacementTable = CreateReplacementStringTable(table, "new");
	{
		const HStringTable otherHandle = table;
		const WeakSPtr<StringTable> replacedObject = table.GetShared();

		table.ReplaceResource(replacementTable);
		B3D_TEST_ASSERT(table.GetShared() == replacementTable)
		B3D_TEST_ASSERT(otherHandle.GetShared() == replacementTable)
		B3D_TEST_ASSERT(table->GetHandle() == table)
		B3D_TEST_ASSERT(replacedObject.expired())
		B3D_TEST_ASSERT(modifiedEventCount == 1)
	}

	// Nothing to do
	table.ReplaceResource(replacementTable);
	B3D_TEST_ASSERT(table.GetShared() == replacementTable)
	B3D_TEST_ASSERT(modifiedEventCount == 1)

	// Not loaded
	const TShared<StringTable> unusedTable = CreateReplacementStringTable(table, "unused");
	table = nullptr;
	B3D_TEST_ASSERT(!resources.IsLoaded(tableId))

	const HResource unloadedTable = resources.GetOrCreateResourceHandle(tableId);
	unloadedTable.ReplaceResource(unusedTable);
	B3D_TEST_ASSERT(!unloadedTable.IsLoaded(false))
	B3D_TEST_ASSERT(unusedTable.use_count() == 1)
	B3D_TEST_ASSERT(modifiedEventCount == 1)
}

void ImporterTestSuite::TestReplacedResourceScriptObject()
{
	/** Records when and on which thread it's notified that its native object is destroyed. */
	struct RecordingScriptObjectWrapper : IScriptObjectWrapper
	{
		using IScriptObjectWrapper::IScriptObjectWrapper;

		void NotifyNativeObjectDestroyed() override
		{
			DestroyCount++;
			DestroyThreadId = B3D_CURRENT_THREAD_ID;

			IScriptObjectWrapper::NotifyNativeObjectDestroyed();
		}

		u32 DestroyCount = 0;
		ThreadId DestroyThreadId;
	};

	const HStringTable table = StringTable::Create();
	table->SetString("identifier", StringTable::kDefaultLanguage, "old");

	const WeakSPtr<StringTable> replacedObject = table.GetShared();
	RecordingScriptObjectWrapper scriptObjectWrapper(table.Get());

	// A worker uses the object while the main thread replaces it, and is the last to release it
	SignalEvent isPinned;
	SignalEvent allowRelease;
	String pinnedValue;
	std::thread pinThread([&]()
	{
		TShared<StringTable> pinnedTable = table.GetShared();
		isPinned.Signal();

		allowRelease.Wait();
		pinnedValue = pinnedTable->GetString("identifier", StringTable::kDefaultLanguage);
		pinnedTable = nullptr;
	});
	B3D_TEST_ASSERT(isPinned.WaitFor(std::chrono::seconds(10)))

	table.ReplaceResource(CreateReplacementStringTable(table, "new"));
	B3D_TEST_ASSERT(table->GetString("identifier", StringTable::kDefaultLanguage) == "new")
	B3D_TEST_ASSERT(table->GetScriptObjectWrapper() == &scriptObjectWrapper)
	B3D_TEST_ASSERT(scriptObjectWrapper.GetNativeObject() == table.Get())
	B3D_TEST_ASSERT(scriptObjectWrapper.DestroyCount == 0)
	B3D_TEST_ASSERT(!replacedObject.expired())

	allowRelease.Signal();
	pinThread.join();

	B3D_TEST_ASSERT(pinnedValue == "old")
	B3D_TEST_ASSERT(replacedObject.expired())
	B3D_TEST_ASSERT(scriptObjectWrapper.DestroyCount == 0)
	B3D_TEST_ASSERT(scriptObjectWrapper.GetNativeObject() == table.Get())

	// A script object can't access a resource of another type, even if something still uses the one it was created for
	const HResource resource = table;
	const TShared<StringTable> lastTable = table.GetShared();
	const TShared<PlainText> plainText = PlainText::CreateShared(L"text");
	plainText->SetId(resource.GetId());

	resource.ReplaceResource(plainText);
	B3D_TEST_ASSERT(resource.GetShared() == plainText)
	B3D_TEST_ASSERT(plainText->GetScriptObjectWrapper() == nullptr)
	B3D_TEST_ASSERT(lastTable->GetScriptObjectWrapper() == nullptr)
	B3D_TEST_ASSERT(scriptObjectWrapper.GetNativeObject() == nullptr)
	B3D_TEST_ASSERT(scriptObjectWrapper.DestroyCount == 1)
	B3D_TEST_ASSERT(scriptObjectWrapper.DestroyThreadId == GetApplication().GetMainThreadId())
}

void ImporterTestSuite::TestResourceHandleGetSharedDuringReplace()
{
	static constexpr u32 kReplaceCount = 5000;
	static constexpr u32 kThreadCount = 2;

	const HStringTable table = StringTable::Create();

	std::atomic<bool> stopThreads{ false };
	std::atomic<u32> invalidObjectCount{ 0 };
	Vector<std::thread> threads;
	for(u32 threadIndex = 0; threadIndex < kThreadCount; threadIndex++)
	{
		threads.push_back(std::thread([&]()
		{
			while(!stopThreads.load(std::memory_order_acquire))
			{
				const TShared<StringTable> pinnedTable = table.GetShared();
				if(pinnedTable == nullptr || pinnedTable->IsDestroyed() || pinnedTable->GetId() != table.GetId())
					invalidObjectCount++;
			}
		}));
	}

	Vector<WeakSPtr<StringTable>> replacedObjects;
	replacedObjects.reserve(kReplaceCount);
	for(u32 replaceIndex = 0; replaceIndex < kReplaceCount; replaceIndex++)
	{
		replacedObjects.push_back(table.GetShared());
		table.ReplaceResource(CreateReplacementStringTable(table, "value"));
	}

	stopThreads.store(true, std::memory_order_release);
	for(std::thread& thread : threads)
		thread.join();

	B3D_TEST_ASSERT(invalidObjectCount == 0)

	// A reference counted on the wrong object would keep it alive, or destroy it too early
	const u32 aliveObjectCount = (u32)std::count_if(replacedObjects.begin(), replacedObjects.end(), [](const WeakSPtr<StringTable>& object) { return !object.expired(); });
	B3D_TEST_ASSERT(aliveObjectCount == 0)
	B3D_TEST_ASSERT(table.GetShared().use_count() == 2)
}

bool ImporterTestSuite::CanOpenForWriting(const Path& path)
{
	LoggingScope logScope(*this);
	logScope.IgnoreError("Failed to");
	logScope.IgnoreWarning("Failed to open file");

	return FileSystem::OpenFile(path, FileAccessFlag::Read | FileAccessFlag::Write) != nullptr;
}
