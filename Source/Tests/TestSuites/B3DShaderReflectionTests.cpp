//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DCoreTestSuite.h"
#include "Material/B3DShader.h"
#include "Material/B3DMaterial.h"
#include "Material/B3DMaterialParameterAdapter.h"
#include "CoreObject/B3DRenderThread.h"
#include "Material/B3DShaderReflection.h"
#include "Material/B3DShaderCompiler.h"
#include "Material/B3DShaderRegistry.h"
#include "Resources/B3DPackage.h"
#include "Resources/B3DPackageManager.h"
#include "Resources/B3DResources.h"
#include "Managers/B3DResourceListenerManager.h"
#include "Material/B3DPass.h"
#include "GpuBackend/B3DGpuProgram.h"
#include "GpuBackend/B3DGpuProgramParameterDescription.h"
#include "Serialization/B3DBinarySerializer.h"
#include "FileSystem/B3DDataStream.h"
#include "FileSystem/B3DFileSystem.h"
#include "Utility/B3DScopeGuard.h"
#include "Utility/B3DUUID.h"
#include "Utility/B3DUtility.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "GpuBackend/B3DGpuDeviceCapabilities.h"
#include "GpuBackend/B3DGpuTransferQueue.h"
#include "B3DApplication.h"

using namespace b3d;

/** GpuProgramBytecode::ProgramGroupHash of programs compiled on their own. */
static const Array<u64, 2> kNoProgramGroupHash = { 0, 0 };

void CoreTestSuite::TestShaderRegistryCacheVersion()
{
	B3D_TEST_ASSERT(ShaderRegistry::GetShaderCacheName("Renderer/", "Test") == "Renderer/Test/")

	const TShared<Package> package = Package::Create("ShaderRegistryCacheVersionTest");
	B3D_TEST_ASSERT(!ShaderRegistry::DoesPrebuiltStoreVersionMatch(*package))
	package->SetPackageMetaData(B3DMakeShared<PackageMetaData>());
	B3D_TEST_ASSERT(!ShaderRegistry::DoesPrebuiltStoreVersionMatch(*package))

	const Path shaderPath = ShaderRegistry::GetShaderMetaDataPath("Renderer/Test/", "vksl");
	package->AddResource(shaderPath, PrebuiltShader::Create(nullptr));
	for(u32 version : { 0u, ShaderRegistry::kCacheVersion - 1, ShaderRegistry::kCacheVersion, ShaderRegistry::kCacheVersion + 1 })
	{
		const TShared<ShaderRegistryMetaData> metaData = B3DMakeShared<ShaderRegistryMetaData>();
		metaData->Version = version;
		metaData->IncludePackageNameInVirtualPath = true;
		package->SetPackageMetaData(metaData);

		// Check compatibility from package metadata alone, without deserializing shader resources.
		const TShared<MemoryDataStream> stream = B3DMakeShared<MemoryDataStream>();
		B3D_TEST_ASSERT(package->Save(stream, SavePackageOptions()).IsSuccessful())
		stream->Seek(0);
		const TShared<Package> restoredPackage = Package::Load(stream);
		B3D_TEST_ASSERT(restoredPackage != nullptr)
		if(restoredPackage == nullptr)
			return;

		B3D_TEST_ASSERT(ShaderRegistry::DoesPrebuiltStoreVersionMatch(*restoredPackage) == (version == ShaderRegistry::kCacheVersion))
		const TShared<ShaderRegistryMetaData> restoredMetaData = B3DRTTICast<ShaderRegistryMetaData>(restoredPackage->GetPackageMetaData());
		B3D_TEST_ASSERT(restoredMetaData != nullptr)
		if(restoredMetaData == nullptr)
			return;

		B3D_TEST_ASSERT(restoredMetaData->Version == version)
		B3D_TEST_ASSERT(restoredMetaData->IncludePackageNameInVirtualPath)
		B3D_TEST_ASSERT(restoredPackage->Contains(shaderPath))
	}
}

#if !B3D_PLATFORM_PS5
void CoreTestSuite::TestMaterialParameterAdapterCompilation()
{
	const TShared<IShaderCompiler> compiler = ShaderCompilers::Instance().GetCompiler("bsl");
	B3D_TEST_ASSERT(compiler != nullptr)
	if(compiler == nullptr)
		return;

	const String source = R"(
shader MaterialAdapterCompilationTest
{
	pass { };
	code
	{
		float4 vsmain(float3 position : POSITION) : SV_Position { return float4(position, 1); }
		float4 fsmain() : SV_Target0 { return float4(1, 1, 1, 1); }
	};
};
)";
	TShared<Shader> shader;
	const String language = ShaderCompilers::Instance().DetectActiveShadingLanguage();
	const ShaderCompilerResult result = compiler->Compile("MaterialAdapterCompilationTest", source, {}, { language }, true, shader);
	B3D_TEST_ASSERT_MSG(result.ErrorMessage.empty(), result.ErrorMessage)
	B3D_TEST_ASSERT(shader != nullptr)
	if(shader == nullptr)
		return;

	GetRenderThread().PostCommand([this, renderShader = B3DGetRenderProxy(shader)]()
	{
		const TShared<render::Material> material = render::Material::Create(renderShader);
		const TShared<render::Variation>& variation = material->GetVariation(0);
		B3D_TEST_ASSERT(!variation->IsCompiled())
		{
			LoggingScope logs(*this);
			logs.ExpectError("compile the variation first");
			B3D_TEST_ASSERT(material->CreateParameterAdapter() == nullptr)
		}
		B3D_TEST_ASSERT(!variation->IsCompiled())

		const TAsyncOp<bool> compilation = variation->Compile();
		compilation.BlockUntilComplete();
		B3D_TEST_ASSERT(compilation.GetReturnValue())
		B3D_TEST_ASSERT(material->CreateParameterAdapter() != nullptr)
	}, "Test explicit material variation compilation", true);
}

void CoreTestSuite::TestMaterialParameterAdapterQueuedUpload()
{
	const TShared<IShaderCompiler> compiler = ShaderCompilers::Instance().GetCompiler("bsl");
	B3D_TEST_ASSERT(compiler != nullptr)
	if(compiler == nullptr)
		return;

	const String source = R"(
shader MaterialAdapterQueuedUploadTest
{
	code
	{
		cbuffer Parameters { float Value; };
		RWStructuredBuffer<float> Output;
		[numthreads(1, 1, 1)]
		void csmain() { Output[0] = Value; }
	};
};
)";
	TShared<Shader> shader;
	const String language = ShaderCompilers::Instance().DetectActiveShadingLanguage();
	const ShaderCompilerResult result = compiler->Compile("MaterialAdapterQueuedUploadTest", source, {}, { language }, true, shader);
	B3D_TEST_ASSERT_MSG(result.ErrorMessage.empty(), result.ErrorMessage)
	B3D_TEST_ASSERT(shader != nullptr)
	if(shader == nullptr)
		return;

	GetRenderThread().PostCommand([this, renderShader = B3DGetRenderProxy(shader)]()
	{
		const TShared<render::Material> material = render::Material::Create(renderShader);
		material->GetVariation(0)->Compile().BlockUntilComplete();

		const TShared<render::MaterialParameterAdapter> adapter = material->CreateParameterAdapter();
		B3D_TEST_ASSERT(adapter != nullptr)
		if(adapter == nullptr)
			return;

		const TShared<GpuDevice>& device = GetApplication().GetPrimaryGpuDevice();
		const TShared<render::GpuBuffer> buffer = device->CreateGpuBuffer(GpuBufferCreateInformation::CreateUniform(16, GpuBufferMemory::Device));
		adapter->SetUniformBuffer("Parameters", buffer);

		// Queue an older update, as if the buffer was still in use at the time
		GpuTransferQueue& transferQueue = device->GetTransferQueue();
		GpuStagingBuffer staging = transferQueue.CreateStagingWriteBuffer(buffer->GetTotalSize());
		staging.GetBuffer()->ZeroOut(0, buffer->GetTotalSize());
		transferQueue.QueueUpload(std::move(staging), buffer, 0, buffer->GetTotalSize());

		const float expected = 0.75f;
		material->SetFloat("Value", expected);
		adapter->Update(material);

		float value = 0.0f;
		render::GpuBufferUtility::Read(buffer, 0, sizeof(value), &value);
		B3D_TEST_ASSERT(value == expected)
	}, "CoreTestSuite::TestMaterialParameterAdapterQueuedUpload", true);
}

void CoreTestSuite::TestMaterialLoadedBeforeShader()
{
	const TShared<IShaderCompiler> compiler = ShaderCompilers::Instance().GetCompiler("bsl");
	B3D_TEST_ASSERT(compiler != nullptr)
	if(compiler == nullptr)
		return;

	const String source = R"(
shader MaterialLoadedBeforeShaderTest
{
	code
	{
		cbuffer Parameters { float Value; };
		RWStructuredBuffer<float> Output;
		[numthreads(1, 1, 1)]
		void csmain() { Output[0] = Value; }
	};
};
)";
	TShared<Shader> compiledShader;
	const String language = ShaderCompilers::Instance().DetectActiveShadingLanguage();
	const ShaderCompilerResult result = compiler->Compile("MaterialLoadedBeforeShaderTest", source, {}, { language }, true, compiledShader);
	B3D_TEST_ASSERT_MSG(result.ErrorMessage.empty(), result.ErrorMessage)
	B3D_TEST_ASSERT(compiledShader != nullptr)
	if(compiledShader == nullptr)
		return;

	const Path packagePath = FileSystem::GetTemporaryFolderPath() + ("b3d-material-before-shader-" + UUIDGenerator::GenerateRandom().ToString() + Package::kPackageExtension);
	ScopeGuard removePackage([&packagePath]()
	{
		GetResources().UnloadAllUnused();
		GetPackageManager().UnloadPackage(packagePath);
		FileSystem::Remove(packagePath);
	});

	const float expected = 0.75f;
	{
		const HShader shader = B3DStaticResourceCast<Shader>(GetResources().CreateResourceHandle(compiledShader));
		compiledShader = nullptr;

		const HMaterial material = Material::Create(shader);
		material->SetFloat("Value", expected);

		const TShared<Package> package = Package::Create("package");
		package->AddResource(Path("shader"), shader);
		package->AddResource(Path("material"), material);
		B3D_TEST_ASSERT(GetPackageManager().SavePackage(package, packagePath, PackageManagerSavePackageOptions()) != nullptr)
	}

	GetResources().UnloadAllUnused();

	const HMaterial material = GetResources().Load<Material>(Path(packagePath.ToString() + "/material"), ResourceLoadOptions(false, false));
	B3D_TEST_ASSERT(material.IsLoaded(false))
	if(!material.IsLoaded(false))
		return;

	B3D_TEST_ASSERT(!material->GetShader().IsLoaded(false))

	// Registers the material as a listener of its shader, then notifies it that the shader has loaded
	ResourceListenerManager::Instance().Update();
	const HShader shader = GetResources().Load<Shader>(Path(packagePath.ToString() + "/shader"), ResourceLoadOptions(false));
	ResourceListenerManager::Instance().Update();

	B3D_TEST_ASSERT(shader.IsLoaded(false))
	B3D_TEST_ASSERT(material->GetVariationCount() > 0)
	if(material->GetVariationCount() > 0)
		B3D_TEST_ASSERT(material->GetFloat("Value") == expected)
}

void CoreTestSuite::TestShaderReflectionCompilation()
{
	const TShared<IShaderCompiler> compiler = ShaderCompilers::Instance().GetCompiler("bsl");
	B3D_TEST_ASSERT(compiler != nullptr)
	if(compiler == nullptr)
		return;

	const String source = R"(
shader ShaderReflectionTest
{
	pass { };
	pass { };
	code
	{
		[dynamicOffset] cbuffer Parameters : register(c3, space2) { float Value = 0.25; };
		cbuffer StaticParameters : register(c1, space2) { float Scale; uint Flag; uint2 Pair; uint3 Triple; uint4 Quad; };
		[internal] [dynamicOffset] cbuffer InternalParameters : register(c0, space1) { float Bias; };
		RWStructuredBuffer<float> Output;
		[numthreads(8, 4, 2)]
		void csmain(uint3 id : SV_DispatchThreadID) { Output[id.x] = Value * Scale + Bias + float(Flag + Pair.y + Triple.z + Quad.w); }
	};
};
)";
	Vector<String> languages = { "vksl" };
#if B3D_PLATFORM_WIN32
	languages.push_back("hlsl");
#elif B3D_PLATFORM_MACOS
	languages.push_back("msl");
#endif

	TShared<Shader> shader;
	const ShaderCompilerResult result = compiler->Compile("ShaderReflectionTest", source, {}, languages, true, shader);
	B3D_TEST_ASSERT_MSG(result.ErrorMessage.empty(), result.ErrorMessage)
	B3D_TEST_ASSERT(shader != nullptr)
	if(shader == nullptr)
		return;

	const ShaderDataParameterInformation* parameter = shader->GetDataParameterDescription("Value");
	B3D_TEST_ASSERT(parameter != nullptr && parameter->DefaultValueIndex != ~0u)
	if(parameter != nullptr && parameter->DefaultValueIndex != ~0u)
	{
		float value;
		memcpy(&value, shader->GetDefaultValue(parameter->DefaultValueIndex), sizeof(value));
		B3D_TEST_ASSERT(value == 0.25f)
	}
	B3D_TEST_ASSERT(shader->GetPrecompiledData()->Description->Parameters->GetDataDefaultValues().size() == sizeof(float))
	B3D_TEST_ASSERT(shader->GetVariations().size() == languages.size())
	for(const TShared<Variation>& variation : shader->GetVariations())
	{
		B3D_TEST_ASSERT(variation->GetPassCount() == 2)
		for(u32 passIndex = 0; passIndex < variation->GetPassCount(); passIndex++)
		{
			const GpuProgramCreateInformation& program = variation->GetPass(passIndex)->GetGpuProgramCreateInformation(GPT_COMPUTE_PROGRAM);
			B3D_TEST_ASSERT(program.ShaderReflection != nullptr)
			B3D_TEST_ASSERT(program.Bytecode != nullptr && program.Bytecode->Instructions.Data != nullptr)
			if(program.Bytecode == nullptr || program.Bytecode->ParameterDescription == nullptr)
				continue;

			const GpuProgramEntryPointReflection& entry = program.GetEntryPointReflection();
			const Array<u32, 3> expectedThreadGroupSize = { 8, 4, 2 };
			B3D_TEST_ASSERT(entry.Type == GPT_COMPUTE_PROGRAM)
			B3D_TEST_ASSERT(entry.ThreadGroupSize == expectedThreadGroupSize)
			// Vulkan uses the workgroup size encoded in SPIR-V without populating this bytecode metadata.
			if(program.Language != "vksl")
				B3D_TEST_ASSERT(program.Bytecode->ThreadGroupSize == expectedThreadGroupSize)
			const auto& parameters = *program.ShaderReflection->Parameters;
			B3D_TEST_ASSERT(parameters.GetUniformBuffers().size() == 3)
			if(program.Language == "hlsl")
			{
				const Map<String, GpuUniformBufferMemberInformation>& members = program.Bytecode->ParameterDescription->UniformBufferMembers;
				B3D_TEST_ASSERT(members.at("Flag").Type == GPDT_UINT1)
				B3D_TEST_ASSERT(members.at("Pair").Type == GPDT_UINT2)
				B3D_TEST_ASSERT(members.at("Triple").Type == GPDT_UINT3)
				B3D_TEST_ASSERT(members.at("Quad").Type == GPDT_UINT4)
			}

			for(const auto& uniformBuffer : parameters.GetUniformBuffers())
			{
				const ShaderUniformBufferInformation& binding = uniformBuffer.second;
				const auto found = program.Bytecode->ParameterDescription->UniformBuffers.find(binding.Name);
				B3D_TEST_ASSERT(found != program.Bytecode->ParameterDescription->UniformBuffers.end())
				if(found != program.Bytecode->ParameterDescription->UniformBuffers.end())
				{
					B3D_TEST_ASSERT(found->second.Set == binding.Set)
					// HLSL source bindings are register numbers; native reflection additionally encodes the register class.
					if(program.Language != "hlsl")
						B3D_TEST_ASSERT(found->second.Slot == binding.Slot)
					B3D_TEST_ASSERT(binding.UsesDynamicOffset == (binding.Name != "StaticParameters"))
					B3D_TEST_ASSERT(found->second.UsesDynamicOffset == binding.UsesDynamicOffset)
				}
			}

			BinarySerializer serializer;
			const TShared<MemoryDataStream> stream = B3DMakeShared<MemoryDataStream>();
			serializer.Encode(program.Bytecode.get(), stream);
			stream->Seek(0);
			const auto decoded = B3DRTTICast<GpuProgramBytecode>(serializer.Decode(stream, (u32)stream->Size()));
			B3D_TEST_ASSERT(decoded != nullptr && decoded->ParameterDescription != nullptr)
			if(decoded != nullptr && decoded->ParameterDescription != nullptr)
			{
				B3D_TEST_ASSERT(decoded->ParameterDescription->UniformBuffers.at("Parameters").UsesDynamicOffset)
				B3D_TEST_ASSERT(decoded->ParameterDescription->UniformBuffers.at("InternalParameters").UsesDynamicOffset)
				B3D_TEST_ASSERT(!decoded->ParameterDescription->UniformBuffers.at("StaticParameters").UsesDynamicOffset)
			}
		}
	}

	const String graphicsSource = R"(
shader SharedStageReflectionTest
{
	variations { MODE = { 0, 1 }; };
	code
	{
		cbuffer VertexParameters { float4 Position; };
		cbuffer FragmentParameters { float4 Color; };
		[internal] cbuffer InternalParameters { float4 InternalValue; };
		[internal] Texture2D InternalTexture;
		float4 vsmain() : SV_Position { return Position; }
		float4 fsmain() : SV_Target0
		{
			#if MODE
			return Color * 0.5;
			#else
			return Color;
			#endif
		}
	};
};
)";
	TShared<Shader> graphicsShader;
	const ShaderCompilerResult graphicsResult = compiler->Compile("SharedStageReflectionTest", graphicsSource, {}, languages, true, graphicsShader);
	B3D_TEST_ASSERT_MSG(graphicsResult.ErrorMessage.empty(), graphicsResult.ErrorMessage)
	if(graphicsShader == nullptr)
		return;

	B3D_TEST_ASSERT(graphicsShader->GetUniformBuffers().count("InternalParameters") == 0)
	B3D_TEST_ASSERT(graphicsShader->GetTextureParameters().count("InternalTexture") == 0)
	for(const auto& variation : graphicsShader->GetVariations())
	{
		const auto& vertex = variation->GetPass(0)->GetGpuProgramCreateInformation(GPT_VERTEX_PROGRAM);
		const auto& fragment = variation->GetPass(0)->GetGpuProgramCreateInformation(GPT_FRAGMENT_PROGRAM);
		B3D_TEST_ASSERT(vertex.ShaderReflection->Parameters == fragment.ShaderReflection->Parameters)
		B3D_TEST_ASSERT(vertex.ShaderReflection->ParameterLayoutHash == fragment.ShaderReflection->ParameterLayoutHash)
		B3D_TEST_ASSERT(vertex.ShaderReflection->Parameters->GetUniformBuffers().size() == 3)
		B3D_TEST_ASSERT(vertex.ShaderReflection->Parameters->GetDataParameters().count("InternalValue") == 1)
		B3D_TEST_ASSERT(vertex.ShaderReflection->Parameters->GetTextureParameters().count("InternalTexture") == 1)
		B3D_TEST_ASSERT(vertex.ShaderReflection->Parameters->GetUniformBuffers().at("InternalParameters").IsInternal)
		B3D_TEST_ASSERT(vertex.ShaderReflection->Parameters->GetDataParameters().at("InternalValue").IsInternal)
		B3D_TEST_ASSERT(vertex.ShaderReflection->Parameters->GetTextureParameters().at("InternalTexture").IsInternal)
		B3D_TEST_ASSERT(vertex.Bytecode != nullptr && vertex.Bytecode->Instructions.Data != nullptr)
		B3D_TEST_ASSERT(fragment.Bytecode != nullptr && fragment.Bytecode->Instructions.Data != nullptr)

		// Only ray tracing pipeline programs compile in groups
		B3D_TEST_ASSERT(vertex.Bytecode == nullptr || vertex.Bytecode->ProgramGroupHash == kNoProgramGroupHash)
		B3D_TEST_ASSERT(fragment.Bytecode == nullptr || fragment.Bytecode->ProgramGroupHash == kNoProgramGroupHash)
	}

	// Renderer and low-level variations may differ; only public Material interfaces must remain compatible.
	u32 declarationIndex = 0;
	for(const String& changedDeclaration : {
		String("#if MODE\n[internal] cbuffer Conditional { float4 Value; };\n[internal] Buffer<float4> InternalBuffer;\n[internal] SamplerState InternalSampler;\n#endif\n"),
		String("#if MODE\ncbuffer Conditional { float4 Value; };\n#else\ncbuffer Conditional { float2 Value; };\n#endif\n"),
		String("#if MODE\ncbuffer Conditional { float Value[2]; };\n#else\ncbuffer Conditional { float Value[3]; };\n#endif\n"),
		String("#if MODE\ncbuffer Conditional { float Value; };\n#endif\n"),
		String("#if MODE\nstruct Data { float4 First; };\n#else\nstruct Data { float2 First; };\n#endif\ncbuffer Conditional { Data Value; };\n"),
		String("#if MODE\nTexture2D Resource;\n#else\nStructuredBuffer<float4> Resource;\n#endif\n") })
	{
		String variationSource = graphicsSource;
		variationSource.insert(variationSource.find("cbuffer VertexParameters"), changedDeclaration);
		TShared<Shader> variationShader;
		const ShaderCompilerResult variationCompileResult = compiler->Compile("VariationInterfaces", variationSource, {}, languages, true, variationShader);
		B3D_TEST_ASSERT_MSG(variationCompileResult.ErrorMessage.empty(), variationCompileResult.ErrorMessage)
		if(variationShader == nullptr)
			return;

		u32 incompatibleVariations = 0;
		for(const auto& variation : variationShader->GetVariations())
		{
			const auto& program = variation->GetPass(0)->GetGpuProgramCreateInformation(GPT_VERTEX_PROGRAM);

			// Cached source declarations retain visibility and validation, independent of optimized bytecode.
			BinarySerializer serializer;
			const TShared<MemoryDataStream> stream = B3DMakeShared<MemoryDataStream>();
			serializer.Encode(program.ShaderReflection.get(), stream);
			stream->Seek(0);
			const auto decoded = B3DRTTICast<ShaderReflection>(serializer.Decode(stream, (u32)stream->Size()));
			const Result compatibility = variationShader->GetParameterDescription()->ValidateMaterialInterface({ decoded->Parameters.get() });
			if(!compatibility.IsSuccessful())
				incompatibleVariations++;
		}
		B3D_TEST_ASSERT(incompatibleVariations == (declarationIndex == 0 ? 0 : languages.size()))

		// Exercise the actual Material boundary, not just the declaration comparison.
		GetRenderThread().PostCommand([this, renderShader = B3DGetRenderProxy(variationShader)]()
		{
			const TShared<render::Material> material = render::Material::Create(renderShader);
			const auto compatibleVariations = renderShader->GetCompatibleVariations();
			for(u32 variationIndex = 0; variationIndex < compatibleVariations.size(); variationIndex++)
			{
				const TAsyncOp<bool> compilation = compatibleVariations[variationIndex]->Compile();
				compilation.BlockUntilComplete();
				B3D_TEST_ASSERT(compilation.GetReturnValue())

				const auto& program = compatibleVariations[variationIndex]->GetPass(0)->GetGpuProgramCreateInformation(GPT_VERTEX_PROGRAM);
				const bool matches = renderShader->GetParameterDescription()->ValidateMaterialInterface({ program.ShaderReflection->Parameters.get() }).IsSuccessful();
				LoggingScope logs(*this);
				if(!matches)
					logs.ExpectError("Cannot create material parameter adapter");

				B3D_TEST_ASSERT((material->CreateParameterAdapter(variationIndex) != nullptr) == matches)
			}
		}, "Test material variation interfaces", true);

		TShared<Shader> lazyShader;
		const ShaderCompilerResult lazyResult = compiler->Compile("LazyVariationInterfaces", variationSource, {}, languages, false, lazyShader);
		B3D_TEST_ASSERT_MSG(lazyResult.ErrorMessage.empty(), lazyResult.ErrorMessage)
		if(lazyShader == nullptr)
			return;

		u32 variationIndex = 0;
		for(const auto& variation : lazyShader->GetVariations())
		{
			const ShaderCompilerResult variationResult = compiler->CompileVariation(*lazyShader, variation->GetVariationParameters(), languages[variationIndex++ % languages.size()], *variation);
			B3D_TEST_ASSERT_MSG(variationResult.ErrorMessage.empty(), variationResult.ErrorMessage)
		}
		declarationIndex++;
	}

	// A variation's defines can leave an entry point out. Its pass then keeps the other programs.
	const String optionalEntrySource = R"(
shader OptionalEntryPointTest
{
	variations { MODE = { 0, 1, 2 }; };
	code
	{
		cbuffer VertexParameters { float4 Position; };
		float4 vsmain() : SV_Position { return Position; }
		#if MODE != 1
		float4 fsmain() : SV_Target0 { return Position; }
		#endif
	};
};
)";
	TShared<Shader> optionalEntryShader;
	const ShaderCompilerResult optionalEntryResult = compiler->Compile("OptionalEntryPointTest", optionalEntrySource, {}, languages, true, optionalEntryShader);
	B3D_TEST_ASSERT_MSG(optionalEntryResult.ErrorMessage.empty(), optionalEntryResult.ErrorMessage)
	if(optionalEntryShader != nullptr)
	{
		u32 vertexOnlyPassCount = 0;
		for(const auto& variation : optionalEntryShader->GetVariations())
		{
			const TShared<Pass>& pass = variation->GetPass(0);
			B3D_TEST_ASSERT(pass->GetGpuProgramCreateInformation(GPT_VERTEX_PROGRAM).Bytecode != nullptr)

			if(pass->GetInformation().Programs.size() == 1)
				vertexOnlyPassCount++;
			else
				B3D_TEST_ASSERT(pass->GetInformation().Programs.size() == 2 && pass->GetGpuProgramCreateInformation(GPT_FRAGMENT_PROGRAM).Bytecode != nullptr)
		}

		B3D_TEST_ASSERT(optionalEntryShader->GetVariations().size() == 3 * languages.size())
		B3D_TEST_ASSERT(vertexOnlyPassCount == languages.size())
	}

	// An error in any variation fails the compile, not just one in the first variation
	const String brokenVariationSource = R"(
shader BrokenVariationTest
{
	variations { MODE = { 0, 1, 2 }; };
	code
	{
		cbuffer VertexParameters { float4 Position; };
		float4 vsmain() : SV_Position { return Position; }
		float4 fsmain() : SV_Target0
		{
			#if MODE == 1
			return undefinedSymbol;
			#else
			return Position;
			#endif
		}
	};
};
)";
	TShared<Shader> brokenVariationShader;
	const ShaderCompilerResult brokenVariationResult = compiler->Compile("BrokenVariationTest", brokenVariationSource, {}, languages, true, brokenVariationShader);
	B3D_TEST_ASSERT(brokenVariationShader == nullptr)
	B3D_TEST_ASSERT_MSG(brokenVariationResult.ErrorMessage.find("undefinedSymbol") != String::npos, brokenVariationResult.ErrorMessage)

	// Programs of a pass compiled on the main thread reach its render proxy
	TShared<Shader> activeShader;
	const ShaderCompilerResult activeResult = compiler->Compile("SharedStageReflectionTest", graphicsSource, {}, { ShaderCompilers::Instance().DetectActiveShadingLanguage() }, true, activeShader);
	B3D_TEST_ASSERT_MSG(activeResult.ErrorMessage.empty(), activeResult.ErrorMessage)
	if(activeShader != nullptr)
	{
		const TShared<Pass>& pass = activeShader->GetVariations()[0]->GetPass(0);
		pass->Compile();
		B3D_TEST_ASSERT(pass->GetProgram("vsmain") != nullptr && pass->GetProgram("fsmain") != nullptr)

		GetRenderThread().PostCommand([this, renderPass = B3DGetRenderProxy(pass)]()
		{
			renderPass->Compile();
			B3D_TEST_ASSERT(renderPass->GetGraphicsPipelineState() != nullptr)
			B3D_TEST_ASSERT(renderPass->GetProgram("vsmain") != nullptr && renderPass->GetProgram("fsmain") != nullptr)
		}, "Test synced pass programs", true);
	}
}

void CoreTestSuite::TestShaderLanguageDefines()
{
	const TShared<IShaderCompiler> compiler = ShaderCompilers::Instance().GetCompiler("bsl");
	B3D_TEST_ASSERT(compiler != nullptr)
	if(compiler == nullptr)
		return;

	// The mixin, and the buffer and function it adds, depend on the language
	const String source = R"(
#ifdef VULKAN
mixin LanguageCode { code { RWStructuredBuffer<float> VulkanOutput; float VulkanLanguageValue() { return 1.0f; } }; };
#else
mixin LanguageCode { code { RWStructuredBuffer<float> OtherOutput; float OtherLanguageValue() { return 2.0f; } }; };
#endif

shader LanguageDefines
{
	mixin LanguageCode;

	code
	{
		[numthreads(1, 1, 1)]
		void csmain()
		{
#ifdef VULKAN
			VulkanOutput[0] = VulkanLanguageValue();
#else
			OtherOutput[0] = OtherLanguageValue();
#endif
		}
	};
};
)";

	Vector<String> languages = { "vksl" };
#if B3D_PLATFORM_WIN32
	languages.push_back("hlsl");
#elif B3D_PLATFORM_MACOS
	languages.push_back("msl");
#endif

	// Checks that each variation's program uses the buffer of its language. Function names don't survive every backend (DXC inlines
	// them before SPIR-V is cross-compiled to MSL), but resource names do.
	const auto fnCheckPrograms = [this](const Shader& shader)
	{
		for(const TShared<Variation>& variation : shader.GetVariations())
		{
			const u32 passCount = variation->GetPassCount();
			B3D_TEST_ASSERT(passCount == 1)
			if(passCount != 1)
				continue;

			const GpuProgramCreateInformation& program = variation->GetPass(0)->GetGpuProgramCreateInformation(GPT_COMPUTE_PROGRAM);
			B3D_TEST_ASSERT(program.Bytecode != nullptr && program.Bytecode->ParameterDescription != nullptr)
			if(program.Bytecode == nullptr || program.Bytecode->ParameterDescription == nullptr)
				continue;

			const Map<String, GpuObjectParameterInformation>& buffers = program.Bytecode->ParameterDescription->Buffers;
			const bool isVulkan = program.Language == "vksl";
			const bool usesVulkanBuffer = buffers.find("VulkanOutput") != buffers.end();
			const bool usesOtherBuffer = buffers.find("OtherOutput") != buffers.end();
			B3D_TEST_ASSERT_MSG(usesVulkanBuffer == isVulkan && usesOtherBuffer != isVulkan,
				StringUtility::Format("The {0} program uses the code of another language.", program.Language))
		}
	};

	{
		TShared<Shader> shader;
		const ShaderCompilerResult result = compiler->Compile("LanguageDefines", source, {}, languages, true, shader);
		B3D_TEST_ASSERT_MSG(result.ErrorMessage.empty(), result.ErrorMessage)
		B3D_TEST_ASSERT(shader != nullptr && shader->GetVariations().size() == languages.size())
		if(shader != nullptr)
			fnCheckPrograms(*shader);
	}

	// Variations compiled after the shader
	{
		TShared<Shader> shader;
		const ShaderCompilerResult result = compiler->Compile("LanguageDefines", source, {}, languages, false, shader);
		B3D_TEST_ASSERT_MSG(result.ErrorMessage.empty(), result.ErrorMessage)
		B3D_TEST_ASSERT(shader != nullptr)
		if(shader == nullptr)
			return;

		// Compiles through the BSL compiler rather than Variation::Compile(), which would also create GPU programs for languages the active
		// GPU backend can't consume. Variations are created for each language in turn.
		u32 variationIndex = 0;
		for(const TShared<Variation>& variation : shader->GetVariations())
		{
			const ShaderCompilerResult variationResult = compiler->CompileVariation(*shader, variation->GetVariationParameters(),
				languages[variationIndex++ % languages.size()], *variation);
			B3D_TEST_ASSERT_MSG(variationResult.ErrorMessage.empty(), variationResult.ErrorMessage)
		}

		fnCheckPrograms(*shader);
	}
}

void CoreTestSuite::TestRayTracingShaderCompilation()
{
	const TShared<IShaderCompiler> compiler = ShaderCompilers::Instance().GetCompiler("bsl");
	B3D_TEST_ASSERT(compiler != nullptr)
	if(compiler == nullptr)
		return;

	Vector<String> languages = { "vksl" };
#if B3D_PLATFORM_WIN32
	languages.push_back("hlsl");
#elif B3D_PLATFORM_MACOS
	languages.push_back("msl");
#endif

	// Every ray tracing stage in one pass: two misses, triangle hits, and an intersection program reporting its own attributes
	const String pipelineSource = R"(
shader RayTracingPipelineTest
{
	pass { };
	code
	{
		RaytracingAccelerationStructure gScene;
		RWTexture2D<float4> gOutput;

		struct Payload { float4 Color; };
		struct SphereAttributes { float3 Normal; };
		struct ShadeParameters { float3 Color; };

		float3 Darken(float3 color) { return color * 0.5f; }

		[shader("raygeneration")]
		void RayGen()
		{
			RayDesc ray;
			ray.Origin = float3(DispatchRaysIndex().xy, 0.0f);
			ray.TMin = 0.001f;
			ray.Direction = float3(0.0f, 0.0f, 1.0f);
			ray.TMax = 1000.0f;

			Payload payload;
			payload.Color = 0;
			TraceRay(gScene, RAY_FLAG_NONE, 0xFF, 0, 1, 0, ray, payload);

			ShadeParameters parameters;
			parameters.Color = payload.Color.rgb;
			CallShader(0, parameters);

			gOutput[DispatchRaysIndex().xy] = float4(parameters.Color, 1.0f);
		}

		[shader("miss")]
		void SkyMiss(inout Payload payload) { payload.Color = float4(0.3f, 0.5f, 0.9f, 1.0f); }

		[shader("miss")]
		void ShadowMiss(inout Payload payload) { payload.Color.a = 0.0f; }

		[shader("closesthit")]
		void ClosestHit(inout Payload payload, in BuiltInTriangleIntersectionAttributes attributes)
		{
			payload.Color = float4(Darken(float3(attributes.barycentrics, 1.0f)), 1.0f);
		}

		[shader("anyhit")]
		void AnyHit(inout Payload payload, in BuiltInTriangleIntersectionAttributes attributes)
		{
			if(attributes.barycentrics.x < 0.1f)
				IgnoreHit();
		}

		[shader("intersection")]
		void IntersectSphere()
		{
			SphereAttributes attributes;
			attributes.Normal = ObjectRayOrigin();
			ReportHit(1.0f, 0, attributes);
		}

		[shader("callable")]
		void Shade(inout ShadeParameters parameters) { parameters.Color = Darken(parameters.Color); }
	};
};
)";

	struct ExpectedEntryPoint
	{
		const char* Name;
		GpuProgramType Type;
		u32 RayPayloadSize;
		u32 HitAttributeSize;
		GpuRayTracingSystemValueFlags SystemValues;
	};

	const ExpectedEntryPoint expectedEntryPoints[] =
	{
		{ "RayGen", GPT_RAY_GENERATION_PROGRAM, 0, 0, GpuRayTracingSystemValueFlag::DispatchRaysIndex },
		{ "SkyMiss", GPT_MISS_PROGRAM, 16, 0, GpuRayTracingSystemValueFlag::None },
		{ "ShadowMiss", GPT_MISS_PROGRAM, 16, 0, GpuRayTracingSystemValueFlag::None },
		{ "ClosestHit", GPT_CLOSEST_HIT_PROGRAM, 16, 8, GpuRayTracingSystemValueFlag::HitAttributes },
		{ "AnyHit", GPT_ANY_HIT_PROGRAM, 16, 8, GpuRayTracingSystemValueFlag::HitAttributes },
		{ "IntersectSphere", GPT_INTERSECTION_PROGRAM, 0, 12, GpuRayTracingSystemValueFlag::ObjectRayOrigin },
		{ "Shade", GPT_CALLABLE_PROGRAM, 0, 0, GpuRayTracingSystemValueFlag::None },
	};

	const auto compilesPipelinePrograms = [](const String& language)
	{
		const TShared<IGpuBytecodeCompiler> bytecodeCompiler = ShaderCompilers::Instance().GetBytecodeCompiler(language);
		return bytecodeCompiler == nullptr || bytecodeCompiler->IsProgramTypeSupported(GPT_RAY_GENERATION_PROGRAM);
	};

	// A language that can't compile pipeline programs (Metal) rejects a shader that doesn't leave their entry points out
	Vector<String> pipelineLanguages;
	for(const String& language : languages)
	{
		if(compilesPipelinePrograms(language))
		{
			pipelineLanguages.push_back(language);
			continue;
		}

		TShared<Shader> rejectedShader;
		const ShaderCompilerResult rejectedResult = compiler->Compile("RayTracingPipelineTest", pipelineSource, {}, { language }, true, rejectedShader);
		B3D_TEST_ASSERT_MSG(!rejectedResult.ErrorMessage.empty() && rejectedShader == nullptr, language)
	}

	TShared<Shader> shader;
	const ShaderCompilerResult result = compiler->Compile("RayTracingPipelineTest", pipelineSource, {}, pipelineLanguages, true, shader);
	B3D_TEST_ASSERT_MSG(result.ErrorMessage.empty(), result.ErrorMessage)
	if(shader == nullptr)
		return;

	const auto foundSceneParameter = shader->GetBufferParameters().find("gScene");
	B3D_TEST_ASSERT(foundSceneParameter != shader->GetBufferParameters().end() && foundSceneParameter->second.Type == GPOT_ACCELERATION_STRUCTURE)
	B3D_TEST_ASSERT(shader->GetVariations().size() == pipelineLanguages.size())
	for(const TShared<Variation>& variation : shader->GetVariations())
	{
		B3D_TEST_ASSERT(variation->GetPassCount() == 1)
		if(variation->GetPassCount() != 1)
			continue;

		const TShared<Pass>& pass = variation->GetPass(0);
		B3D_TEST_ASSERT(pass->IsRayTracing() && !pass->IsCompute())

		const Vector<GpuProgramCreateInformation>& programs = pass->GetInformation().Programs;
		B3D_TEST_ASSERT(programs.size() == std::size(expectedEntryPoints))

		const ShaderParameterDescription* sharedParameters = nullptr;
		for(const ExpectedEntryPoint& expected : expectedEntryPoints)
		{
			const auto found = std::find_if(programs.begin(), programs.end(), [&expected](const GpuProgramCreateInformation& program) { return program.EntryPoint == expected.Name; });
			B3D_TEST_ASSERT_MSG(found != programs.end(), expected.Name)
			if(found == programs.end())
				continue;

			B3D_TEST_ASSERT(found->Type == expected.Type)
			B3D_TEST_ASSERT_MSG(!found->Source.empty(), found->Name)
			B3D_TEST_ASSERT_MSG(found->Bytecode != nullptr && found->Bytecode->Instructions.Data != nullptr, found->Name)
			B3D_TEST_ASSERT(found->ShaderReflection != nullptr && found->ShaderReflection->Parameters != nullptr)
			if(found->ShaderReflection == nullptr)
				continue;

			// Every entry point of a pass shares one parameter description
			if(sharedParameters == nullptr)
				sharedParameters = found->ShaderReflection->Parameters.get();

			B3D_TEST_ASSERT(found->ShaderReflection->Parameters.get() == sharedParameters)

			const GpuProgramEntryPointReflection& entryPoint = found->GetEntryPointReflection();
			B3D_TEST_ASSERT(entryPoint.Type == expected.Type)
			B3D_TEST_ASSERT_MSG(entryPoint.RayPayloadSize == expected.RayPayloadSize, found->Name)
			B3D_TEST_ASSERT_MSG(entryPoint.HitAttributeSize == expected.HitAttributeSize, found->Name)
			B3D_TEST_ASSERT_MSG(entryPoint.RayTracingSystemValues == expected.SystemValues, found->Name)
			B3D_TEST_ASSERT(!entryPoint.Features.IsSet(GpuProgramFeatureFlag::RayQuery))

			// The programs of a pass compile as one group
			if(found->Bytecode != nullptr && programs.front().Bytecode != nullptr)
			{
				B3D_TEST_ASSERT_MSG(found->Bytecode->ProgramGroupHash != kNoProgramGroupHash, found->Name)
				B3D_TEST_ASSERT_MSG(found->Bytecode->ProgramGroupHash == programs.front().Bytecode->ProgramGroupHash, found->Name)
			}

			if(expected.Type == GPT_RAY_GENERATION_PROGRAM && found->Bytecode != nullptr && found->Bytecode->ParameterDescription != nullptr)
			{
				const auto& accelerationStructures = found->Bytecode->ParameterDescription->AccelerationStructures;
				B3D_TEST_ASSERT(accelerationStructures.size() == 1)
				B3D_TEST_ASSERT(accelerationStructures.empty() || accelerationStructures.begin()->second.Type == GPOT_ACCELERATION_STRUCTURE)
			}
		}
	}

	// Pass data survives serialization
	{
		PassInformation information = shader->GetVariations()[0]->GetPass(0)->GetInformation();

		BinarySerializer serializer;
		const TShared<MemoryDataStream> stream = B3DMakeShared<MemoryDataStream>();
		serializer.Encode(&information, stream);
		stream->Seek(0);
		const TShared<PassInformation> decoded = B3DRTTICast<PassInformation>(serializer.Decode(stream, (u32)stream->Size()));
		B3D_TEST_ASSERT(decoded != nullptr && decoded->Programs.size() == information.Programs.size())
		if(decoded != nullptr && decoded->Programs.size() == information.Programs.size())
		{
			for(u32 programIndex = 0; programIndex < (u32)information.Programs.size(); programIndex++)
			{
				const GpuProgramCreateInformation& original = information.Programs[programIndex];
				const GpuProgramCreateInformation& restored = decoded->Programs[programIndex];
				B3D_TEST_ASSERT(restored.EntryPoint == original.EntryPoint && restored.Type == original.Type)
				B3D_TEST_ASSERT(restored.GetEntryPointReflection().RayPayloadSize == original.GetEntryPointReflection().RayPayloadSize)
				B3D_TEST_ASSERT(restored.GetEntryPointReflection().HitAttributeSize == original.GetEntryPointReflection().HitAttributeSize)
				B3D_TEST_ASSERT(restored.GetEntryPointReflection().RayTracingSystemValues == original.GetEntryPointReflection().RayTracingSystemValues)
				B3D_TEST_ASSERT(restored.Bytecode == nullptr || original.Bytecode == nullptr ||
					restored.Bytecode->ProgramGroupHash == original.Bytecode->ProgramGroupHash)
			}
		}
	}

	// Pipeline programs pass per-dispatch data through ordinary uniform buffers, so push constants and dynamic offsets fail to cook
	const String invalidSource = R"(
shader RayTracingPipelineInvalidTest
{
	pass { };
	code
	{
		RWTexture2D<float4> gOutput;

		#if INVALID_CASE == 1
		[pushConstant] cbuffer PushData { float4 gExtra; };
		#else
		[internal] [dynamicOffset] cbuffer PerDispatch { float4 gExtra; };
		#endif

		[shader("raygeneration")]
		void RayGen() { gOutput[DispatchRaysIndex().xy] = gExtra; }
	};
};
)";

	const char* invalidCaseErrors[] =
	{
		"declares push constants",
		"binds uniform buffer \"PerDispatch\" with a dynamic offset"
	};

	for(u32 caseIndex = 0; caseIndex < 2 && !pipelineLanguages.empty(); caseIndex++)
	{
		TShared<Shader> invalidShader;
		const ShaderCompilerResult invalidResult = compiler->Compile("RayTracingPipelineInvalidTest", invalidSource, { { "INVALID_CASE", ToString(caseIndex + 1) } },
			pipelineLanguages, true, invalidShader);
		B3D_TEST_ASSERT_MSG(invalidShader == nullptr, invalidCaseErrors[caseIndex])
		B3D_TEST_ASSERT_MSG(invalidResult.ErrorMessage.find(invalidCaseErrors[caseIndex]) != String::npos, invalidResult.ErrorMessage)
	}

	// Programs exist on the render thread, for devices with ray tracing pipelines. Materials ignore ray tracing passes.
	const String activeLanguage = ShaderCompilers::Instance().DetectActiveShadingLanguage();
	TShared<Shader> activeShader;
	if(compilesPipelinePrograms(activeLanguage))
	{
		const ShaderCompilerResult activeResult = compiler->Compile("RayTracingPipelineTest", pipelineSource, {}, { activeLanguage }, true, activeShader);
		B3D_TEST_ASSERT_MSG(activeResult.ErrorMessage.empty(), activeResult.ErrorMessage)
	}

	if(activeShader != nullptr)
	{
		GetRenderThread().PostCommand([this, renderShader = B3DGetRenderProxy(activeShader)]()
		{
			const TShared<render::Material> material = render::Material::Create(renderShader);
			const TShared<render::Variation>& variation = material->GetVariation(0);
			const TAsyncOp<bool> compilation = variation->Compile();
			compilation.BlockUntilComplete();
			B3D_TEST_ASSERT(compilation.GetReturnValue())
			B3D_TEST_ASSERT(material->CreateParameterAdapter() != nullptr)

			const TShared<render::Pass>& pass = variation->GetPass(0);
			B3D_TEST_ASSERT(pass->GetGraphicsPipelineState() == nullptr && pass->GetComputePipelineState() == nullptr)

			const GpuDeviceCapabilities& capabilities = GetApplication().GetPrimaryGpuDevice()->GetCapabilities();
			for(const GpuProgramCreateInformation& program : pass->GetInformation().Programs)
			{
				const bool expected = capabilities.HasCapability(RSC_RAY_TRACING_PIPELINE) &&
					(program.Type != GPT_CALLABLE_PROGRAM || capabilities.RayTracing.SupportsCallablePrograms);

				const TShared<GpuProgram> created = pass->GetProgram(program.EntryPoint);
				B3D_TEST_ASSERT_MSG((created != nullptr) == expected, program.EntryPoint)
				if(created != nullptr)
					B3D_TEST_ASSERT_MSG(created->IsCompiled(), created->GetCompileErrorMessage())
			}

			B3D_TEST_ASSERT(pass->GetProgram("Unknown") == nullptr)
		}, "Test ray tracing pass programs", true);
	}

	// Inline tracing from a compute program, with the acceleration structure bound as a parameter and taken from the heap
	const String inlineSource = R"(
shader InlineRayTracingTest
{
	pass { };
	code
	{
		RWStructuredBuffer<float> gDistances;
		#if BINDLESS
		cbuffer Parameters { uint gSceneIndex; };
		#else
		RaytracingAccelerationStructure gScene;
		#endif

		float Trace(RaytracingAccelerationStructure scene, uint index)
		{
			RayDesc ray;
			ray.Origin = float3(index, 0.0f, 0.0f);
			ray.TMin = 0.0f;
			ray.Direction = float3(0.0f, 0.0f, 1.0f);
			ray.TMax = 100.0f;

			RayHit hit = RayTraceClosest(scene, RAY_FLAG_NONE, 0xFF, ray);
			return hit.IsHit ? hit.T : -1.0f;
		}

		[numthreads(64, 1, 1)]
		void csmain(uint3 id : SV_DispatchThreadID)
		{
			#if BINDLESS
			RaytracingAccelerationStructure scene = ResourceDescriptorHeap[gSceneIndex];
			gDistances[id.x] = Trace(scene, id.x);
			#else
			gDistances[id.x] = Trace(gScene, id.x);
			#endif
		}
	};
};
)";

	for(const bool bindless : { false, true })
	{
		TShared<Shader> inlineShader;
		const ShaderCompilerResult inlineResult = compiler->Compile("InlineRayTracingTest", inlineSource, { { "BINDLESS", bindless ? "1" : "0" } }, languages, true, inlineShader);
		B3D_TEST_ASSERT_MSG(inlineResult.ErrorMessage.empty(), inlineResult.ErrorMessage)
		if(inlineShader == nullptr)
			continue;

		const auto foundParameter = inlineShader->GetBufferParameters().find("gScene");
		if(bindless)
			B3D_TEST_ASSERT(foundParameter == inlineShader->GetBufferParameters().end())
		else
			B3D_TEST_ASSERT(foundParameter != inlineShader->GetBufferParameters().end() && foundParameter->second.Type == GPOT_ACCELERATION_STRUCTURE)

		for(const TShared<Variation>& variation : inlineShader->GetVariations())
		{
			const TShared<Pass>& pass = variation->GetPass(0);
			B3D_TEST_ASSERT(pass->IsCompute() && !pass->IsRayTracing())

			const GpuProgramCreateInformation& program = pass->GetGpuProgramCreateInformation(GPT_COMPUTE_PROGRAM);
			B3D_TEST_ASSERT(pass->GetInformation().Programs.size() == 1 && program.EntryPoint == "csmain")

			const GpuProgramFeatureFlags features = program.GetEntryPointReflection().Features;
			B3D_TEST_ASSERT(features.IsSet(GpuProgramFeatureFlag::RayQuery))
			B3D_TEST_ASSERT(features.IsSet(GpuProgramFeatureFlag::ResourceDescriptorHeap) == bindless)
			B3D_TEST_ASSERT(program.Bytecode != nullptr && program.Bytecode->ParameterDescription != nullptr)
			if(program.Bytecode == nullptr || program.Bytecode->ParameterDescription == nullptr)
				continue;

			// A bound acceleration structure is its own parameter type, never a buffer. One taken from the heap is no parameter at all.
			const GpuProgramParameterDescription& parameters = *program.Bytecode->ParameterDescription;
			B3D_TEST_ASSERT(parameters.AccelerationStructures.size() == (bindless ? 0u : 1u))
			for(const auto& entry : parameters.AccelerationStructures)
				B3D_TEST_ASSERT(entry.second.Type == GPOT_ACCELERATION_STRUCTURE)

			for(const auto& entry : parameters.Buffers)
				B3D_TEST_ASSERT(entry.second.Type != GPOT_ACCELERATION_STRUCTURE)
		}
	}

	// A pass can't mix ray tracing entry points with graphics or compute ones
	const String mixedSource = R"(
shader MixedEntryPointsTest
{
	pass { };
	code
	{
		struct Payload { float4 Color; };

		RWStructuredBuffer<float> gOutput;

		[numthreads(1, 1, 1)]
		void csmain(uint3 id : SV_DispatchThreadID) { gOutput[id.x] = 1.0f; }

		[shader("miss")]
		void Miss(inout Payload payload) { payload.Color = 1.0f; }
	};
};
)";

	TShared<Shader> mixedShader;
	const ShaderCompilerResult mixedResult = compiler->Compile("MixedEntryPointsTest", mixedSource, {}, languages, true, mixedShader);
	B3D_TEST_ASSERT(mixedShader == nullptr)
	B3D_TEST_ASSERT_MSG(mixedResult.ErrorMessage.find("Pass 0 mixes ray tracing entry points (Miss) with vsmain/fsmain/gsmain/hsmain/dsmain/csmain") != String::npos, mixedResult.ErrorMessage)

	// An entry point that breaks the rules of its stage fails the compile
	const String stageRuleSource = R"(
shader RayTracingStageRuleTest
{
	pass { };
	code
	{
		struct Payload { float4 Color; };

		RaytracingAccelerationStructure gScene;
		RWTexture2D<float4> gOutput;

		[shader("raygeneration")]
		void RayGen()
		{
			RayDesc ray;
			ray.Origin = float3(DispatchRaysIndex().xy, 0.0f);
			ray.TMin = 0.001f;
			ray.Direction = float3(0.0f, 0.0f, 1.0f);
			ray.TMax = 1000.0f;

			Payload payload;
			payload.Color = 0;
			TraceRay(gScene, RAY_FLAG_NONE, 0xFF, 0, 1, 0, ray, payload);

			gOutput[DispatchRaysIndex().xy] = payload.Color;
		}

		[shader("miss")]
		void Miss(inout Payload payload)
		{
			payload.Color = 1.0f;
			IgnoreHit();
		}
	};
};
)";

	TShared<Shader> stageRuleShader;
	const ShaderCompilerResult stageRuleResult = compiler->Compile("RayTracingStageRuleTest", stageRuleSource, {}, languages, true, stageRuleShader);
	B3D_TEST_ASSERT(stageRuleShader == nullptr)
	B3D_TEST_ASSERT_MSG(stageRuleResult.ErrorMessage.find("IgnoreHit") != String::npos, stageRuleResult.ErrorMessage)
}
#endif

void CoreTestSuite::TestShaderParameterDescription()
{
	ShaderParameterDescription parameters;
	const float initialValue = 0.5f;
	parameters.AddParameter(ShaderDataParameterInformation("Initial", "Initial", GPDT_FLOAT1), TArrayView<const u8>((const u8*)&initialValue, sizeof(initialValue)));
	parameters.AddParameter(ShaderObjectParameterInformation("Texture", "FirstTexture", GPOT_TEXTURE2D), ShaderDefaultTextureType::White);

	ShaderParameterDescription incoming;
	const float values[] = { 1.0f, 2.0f, 3.0f };
	incoming.AddParameter(ShaderDataParameterInformation("Values", "Values", GPDT_FLOAT1, StringID::kNone, 3), TArrayView<const u8>((const u8*)values, sizeof(values)));
	incoming.AddParameter(ShaderObjectParameterInformation("Texture", "SecondTexture", GPOT_TEXTURE2D), ShaderDefaultTextureType::White);

	ShaderParameterAttribute name;
	name.Type = ShaderParamAttributeType::Name;
	name.Value = "Original name";
	incoming.SetParameterAttribute("Values", name);
	ShaderParameterAttribute hidden;
	hidden.Type = ShaderParamAttributeType::HideInInspector;
	incoming.SetParameterAttribute("Values", hidden);

	// Replacing an attribute must preserve the rest of its chain.
	hidden.Value = "true";
	incoming.SetParameterAttribute("Values", hidden);
	name.Value = "New name";
	incoming.SetParameterAttribute("Values", name);
	B3D_TEST_ASSERT(parameters.TryCombine(incoming).IsSuccessful())
	const ShaderDataParameterInformation& valueParameter = parameters.GetDataParameters().at("Values");
	B3D_TEST_ASSERT(valueParameter.DefaultValueIndex == sizeof(initialValue))
	B3D_TEST_ASSERT(parameters.GetDataDefaultValues().size() == sizeof(initialValue) + sizeof(values))
	B3D_TEST_ASSERT(memcmp(parameters.GetDataDefaultValues().data() + valueParameter.DefaultValueIndex, values, sizeof(values)) == 0)
	B3D_TEST_ASSERT(parameters.GetTextureParameters().at("Texture").GpuVariableNames.size() == 2)
	B3D_TEST_ASSERT(parameters.GetTextureDefaultValues().size() == 1)

	u32 attributeCount = 0;
	for(u32 index = valueParameter.AttributeIndex; index != ~0u; index = parameters.GetParameterAttributes()[index].NextParameterIndex)
	{
		B3D_TEST_ASSERT(index < parameters.GetParameterAttributes().size())
		if(index >= parameters.GetParameterAttributes().size() || ++attributeCount > 2)
			break;
	}
	B3D_TEST_ASSERT(attributeCount == 2)
	B3D_TEST_ASSERT(parameters.TryCombine(incoming).IsSuccessful())
	B3D_TEST_ASSERT(parameters.GetDataDefaultValues().size() == sizeof(initialValue) + sizeof(values))
	B3D_TEST_ASSERT(parameters.GetParameterAttributes().size() == 2)

	// A conflict discovered after a new declaration must not partially append that declaration.
	ShaderParameterDescription conflicting;
	conflicting.AddParameter(ShaderDataParameterInformation("Added", "Added", GPDT_FLOAT1));
	conflicting.AddParameter(ShaderDataParameterInformation("Values", "Values", GPDT_FLOAT2));
	B3D_TEST_ASSERT(!parameters.TryCombine(conflicting).IsSuccessful())
	B3D_TEST_ASSERT(parameters.GetDataParameters().count("Added") == 0)
	B3D_TEST_ASSERT(parameters.GetDataParameters().at("Values").Type == GPDT_FLOAT1)

	ShaderParameterDescription differentDefault;
	differentDefault.AddParameter(ShaderObjectParameterInformation("Texture", "ThirdTexture", GPOT_TEXTURE2D), ShaderDefaultTextureType::Black);
	B3D_TEST_ASSERT(!parameters.TryCombine(differentDefault).IsSuccessful())
	B3D_TEST_ASSERT(parameters.GetTextureParameters().at("Texture").GpuVariableNames.size() == 2)

	// A material interface spans passes and ignores bindings, internal resources and native optimization.
	ShaderParameterDescription materialInterface;
	materialInterface.AddParameter(ShaderDataParameterInformation("Value", "SourceValue", GPDT_FLOAT1));
	materialInterface.AddParameter(ShaderObjectParameterInformation("Texture", "SourceTexture", GPOT_TEXTURE2D));
	ShaderParameterDescription firstPass;
	firstPass.AddParameter(ShaderDataParameterInformation("SourceValue", "SourceValue", GPDT_FLOAT1));
	firstPass.SetParameterBinding("SourceValue", 3, 9);
	firstPass.AddParameter(ShaderDataParameterInformation("InternalValue", "InternalValue", GPDT_FLOAT4));
	firstPass.SetParameterInternal("InternalValue", true);
	ShaderParameterDescription secondPass;
	secondPass.AddParameter(ShaderObjectParameterInformation("SourceTexture", "SourceTexture", GPOT_TEXTURE2D));
	secondPass.SetParameterBinding("SourceTexture", 4, 12);
	B3D_TEST_ASSERT(materialInterface.ValidateMaterialInterface({ &firstPass, &secondPass }).IsSuccessful())
	B3D_TEST_ASSERT(!materialInterface.ValidateMaterialInterface({ &firstPass }).IsSuccessful())
	secondPass.SetParameterInternal("SourceTexture", true);
	B3D_TEST_ASSERT(!materialInterface.ValidateMaterialInterface({ &firstPass, &secondPass }).IsSuccessful())
	secondPass.SetParameterInternal("SourceTexture", false);
	secondPass.AddParameter(ShaderObjectParameterInformation("AddedTexture", "AddedTexture", GPOT_TEXTURE2D));
	B3D_TEST_ASSERT(!materialInterface.ValidateMaterialInterface({ &firstPass, &secondPass }).IsSuccessful())
}

void CoreTestSuite::TestShaderReflection()
{
	ShaderCreateInformation shaderInformation;
	shaderInformation.Description->QueuePriority = 42;
	const float defaultValue = 0.25f;
	shaderInformation.Description->Parameters->AddParameter(ShaderDataParameterInformation("Value", "Value", GPDT_FLOAT1), TArrayView<const u8>((const u8*)&defaultValue, sizeof(defaultValue)));

	const render::ShaderCreateInformation renderInformation = ShaderCreateInformation::ConvertToRenderProxy(shaderInformation);
	B3D_TEST_ASSERT(renderInformation.Description == shaderInformation.Description)
	B3D_TEST_ASSERT(renderInformation.Description->Parameters == shaderInformation.Description->Parameters)
	B3D_TEST_ASSERT(renderInformation.Description->Parameters->GetDataDefaultValues().data() == shaderInformation.Description->Parameters->GetDataDefaultValues().data())

	const TShared<Shader> shader = Shader::CreateShared("SharedDescriptionTest", shaderInformation);
	const TShared<PrecompiledShaderData> cached = shader->GetPrecompiledData();
	B3D_TEST_ASSERT(cached->Description == shaderInformation.Description)

	GpuProgramCreateInformation program;
	program.EntryPoint = "csmain";
	program.Type = GPT_COMPUTE_PROGRAM;
	program.ShaderReflection = B3DMakeShared<ShaderReflection>();
	program.ShaderReflection->Parameters = shaderInformation.Description->Parameters;
	GpuProgramEntryPointReflection& entry = program.ShaderReflection->EntryPoints[program.EntryPoint];
	entry.Type = program.Type;
	entry.ThreadGroupSize = { 8, 4, 2 };
	entry.PushConstantBufferSize = 12;
	ShaderUniformBufferInformation binding;
	binding.Name = "PerDraw";
	binding.Set = 2;
	binding.Slot = 3;
	binding.UsesDynamicOffset = true;
	binding.IsInternal = true;
	program.ShaderReflection->Parameters->AddUniformBuffer(binding);
	program.ShaderReflection->Parameters->SetParameterBinding("Value", 2, 3);
	program.ShaderReflection->ParameterLayoutHash = { 123, 456 };

	// Native resource names may differ; source attributes are matched by binding coordinates only.
	GpuProgramParameterDescription nativeParameters;
	GpuUniformBufferInformation nativeBuffer;
	nativeBuffer.Name = "RenamedPerDraw";
	nativeBuffer.Set = 2;
	nativeBuffer.Slot = 3;
	nativeBuffer.Size = 16;
	nativeParameters.UniformBuffers[nativeBuffer.Name] = nativeBuffer;
	nativeParameters.UniformBuffers["Alias"] = nativeBuffer;
	nativeBuffer.Name = "PerDraw";
	nativeBuffer.Set = 1;
	nativeParameters.UniformBuffers[nativeBuffer.Name] = nativeBuffer;
	nativeBuffer.Set = 2;
	nativeBuffer.Slot = 4;
	nativeBuffer.UsesDynamicOffset = true;
	nativeParameters.UniformBuffers["Unmatched"] = nativeBuffer;

	u32 matchCount = 0;
	auto fnCopyDynamicOffset = [&matchCount](const auto& source, auto& outTarget)
	{
		outTarget.UsesDynamicOffset = source.UsesDynamicOffset;
		matchCount++;
	};
	ShaderParameterDescription::IterateMatching(program.ShaderReflection->Parameters->GetUniformBuffers(), nativeParameters.UniformBuffers, fnCopyDynamicOffset);
	B3D_TEST_ASSERT(matchCount == 2)
	B3D_TEST_ASSERT(nativeParameters.UniformBuffers.at("RenamedPerDraw").UsesDynamicOffset)
	B3D_TEST_ASSERT(nativeParameters.UniformBuffers.at("RenamedPerDraw").Size == 16)
	B3D_TEST_ASSERT(nativeParameters.UniformBuffers.at("Alias").UsesDynamicOffset)
	B3D_TEST_ASSERT(!nativeParameters.UniformBuffers.at("PerDraw").UsesDynamicOffset)
	B3D_TEST_ASSERT(nativeParameters.UniformBuffers.at("Unmatched").UsesDynamicOffset)

	// Slot conversion only affects matching, not the source bindings or unmatched target values.
	nativeParameters.UniformBuffers.at("RenamedPerDraw").Slot = 12;
	nativeParameters.UniformBuffers.at("RenamedPerDraw").UsesDynamicOffset = false;
	nativeParameters.UniformBuffers.at("Alias").UsesDynamicOffset = false;
	matchCount = 0;
	ShaderParameterDescription::IterateMatching(program.ShaderReflection->Parameters->GetUniformBuffers(), nativeParameters.UniformBuffers, fnCopyDynamicOffset, [](u32 slot) { return slot * 4; });
	B3D_TEST_ASSERT(matchCount == 1)
	B3D_TEST_ASSERT(nativeParameters.UniformBuffers.at("RenamedPerDraw").UsesDynamicOffset)
	B3D_TEST_ASSERT(!nativeParameters.UniformBuffers.at("Alias").UsesDynamicOffset)
	B3D_TEST_ASSERT(nativeParameters.UniformBuffers.at("Unmatched").UsesDynamicOffset)
	B3D_TEST_ASSERT(program.ShaderReflection->Parameters->GetUniformBuffers().at("PerDraw").Slot == 3)

	BinarySerializer serializer;
	const TShared<MemoryDataStream> stream = B3DMakeShared<MemoryDataStream>();
	serializer.Encode(&program, stream);
	stream->Seek(0);
	const TShared<GpuProgramCreateInformation> decoded = B3DRTTICast<GpuProgramCreateInformation>(serializer.Decode(stream, (u32)stream->Size()));
	B3D_TEST_ASSERT(decoded != nullptr && decoded->ShaderReflection != nullptr)
	if(decoded == nullptr || decoded->ShaderReflection == nullptr)
		return;

	const GpuProgramEntryPointReflection& decodedEntry = decoded->GetEntryPointReflection();
	B3D_TEST_ASSERT(decodedEntry.Type == GPT_COMPUTE_PROGRAM)
	B3D_TEST_ASSERT(decodedEntry.ThreadGroupSize == entry.ThreadGroupSize)
	B3D_TEST_ASSERT(decodedEntry.PushConstantBufferSize == 12)
	B3D_TEST_ASSERT(decoded->ShaderReflection->Parameters != nullptr)
	if(decoded->ShaderReflection->Parameters == nullptr)
		return;

	const auto& uniformBuffers = decoded->ShaderReflection->Parameters->GetUniformBuffers();
	B3D_TEST_ASSERT(uniformBuffers.size() == 1)
	if(uniformBuffers.size() != 1)
		return;

	B3D_TEST_ASSERT(uniformBuffers.at("PerDraw").Set == 2 && uniformBuffers.at("PerDraw").Slot == 3)
	B3D_TEST_ASSERT(uniformBuffers.at("PerDraw").UsesDynamicOffset)
	B3D_TEST_ASSERT(uniformBuffers.at("PerDraw").IsInternal)
	B3D_TEST_ASSERT(decoded->ShaderReflection->ParameterLayoutHash == program.ShaderReflection->ParameterLayoutHash)
	B3D_TEST_ASSERT(decoded->ShaderReflection->Parameters->GetDataParameters().at("Value").Set == 2)
	B3D_TEST_ASSERT(decoded->ShaderReflection->Parameters->GetDataParameters().at("Value").Slot == 3)
	if(decoded->ShaderReflection->Parameters != nullptr)
	{
		const auto& values = decoded->ShaderReflection->Parameters->GetDataDefaultValues();
		B3D_TEST_ASSERT(values.size() == sizeof(defaultValue) && memcmp(values.data(), &defaultValue, sizeof(defaultValue)) == 0)
	}
}
