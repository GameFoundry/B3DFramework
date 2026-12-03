//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "$ENGINE$\BindlessSamplers.bslinc"

shader VirtualTexture3DSample
{
	mixin BindlessSamplers;

	code
	{
		[pushConstant] cbuffer Parameters
		{
			uint TextureIndex;
			float ExplicitLod;
		};

		Texture3D<float4> InputTexture;
		RWStructuredBuffer<uint> Output;

		[numthreads(1, 1, 1)]
		void csmain()
		{
			SamplerState pointSampler = GetGlobalSampler(GLOBAL_SAMPLER_FILTER_POINT, GLOBAL_SAMPLER_ADDRESS_CLAMP);
			Texture3D<float4> bindlessTexture = ResourceDescriptorHeap[TextureIndex];

			Output[0] = (uint)(InputTexture.SampleLevel(pointSampler, float3(0.5f, 0.5f, 0.5f), 0).r * 255.0f + 0.5f);
			Output[1] = (uint)(InputTexture.SampleLevel(pointSampler, float3(0.5f, 0.5f, 0.5f), ExplicitLod).r * 255.0f + 0.5f);
			Output[2] = (uint)(bindlessTexture.SampleLevel(pointSampler, float3(0.5f, 0.5f, 0.5f), 0).r * 255.0f + 0.5f);
		}
	};
};
