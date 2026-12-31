//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DApplication.h"
#include "GUI/B3DGUIManager.h"
#include "2D/B3DSpriteManager.h"
#include "Resources/B3DBuiltinResources.h"
#include "Script/B3DScriptManager.h"
#include "Debug/B3DTrace.h"
#include "Debug/B3DTraceWriter.h"
#include "GpuBackend/B3DGpuDevice.h"
#include <chrono>
#include "Input/B3DVirtualInput.h"
#include "Scene/B3DSceneManager.h"
#include "Scene/B3DSceneObject.h"
#include "Platform/B3DCursor.h"
#include "CoreObject/B3DRenderThread.h"
#include "FileSystem/B3DFileSystem.h"
#include "Resources/B3DPlainTextImporter.h"
#include "Importer/B3DImporter.h"
#include "GUI/B3DShortcutManager.h"
#include "CoreObject/B3DCoreObjectManager.h"
#include "Renderer/B3DRendererSyncManager.h"
#include "Renderer/B3DRendererManager.h"
#include "Renderer/B3DRendererMaterialManager.h"
#include "Debug/B3DDebugDraw.h"
#include "Platform/B3DPlatform.h"
#include "Resources/B3DEngineShaderIncludeHandler.h"
#include "Resources/B3DResources.h"
#include "B3DEngineConfig.h"
#include "Audio/B3DAudio.h"
#include "Components/B3DCamera.h"
#include "Scene/B3DSceneInstance.h"
#include "Text/B3DStockIcons.h"
#include "GpuBackend/B3DRenderWindow.h"
#include "Scene/B3DGameObjectManager.h"
#include "Utility/B3DDynamicLibraryManager.h"
#include "Utility/B3DTime.h"
#include "Input/B3DInput.h"
#include "Managers/B3DMeshManager.h"
#include "RayTracing/B3DRayTracingManager.h"
#include "Utility/B3DDeferredCallManager.h"
#include "Localization/B3DStringTableManager.h"
#include "Profiling/B3DProfilerCPU.h"
#include "Profiling/B3DProfilerGPU.h"
#include "Threading/B3DThreadPool.h"
#include "Profiling/B3DRenderStats.h"
#include "Utility/B3DMessageHandler.h"
#include "Managers/B3DResourceListenerManager.h"
#include "Material/B3DShaderManager.h"
#include "Physics/B3DPhysicsManager.h"
#include "Audio/B3DAudioManager.h"
#include "Managers/B3DGpuBackendManager.h"
#include "Managers/B3DRenderWindowManager.h"
#include "Material/B3DShaderCompiler.h"
#include "Material/B3DShaderRegistry.h"
#include "Particles/B3DParticleScene.h"
#include "Particles/B3DVectorField.h"
#include "Renderer/B3DGpuUniformBuffer.h"
#include "Platform/B3DFolderMonitor.h"
#include "GpuBackend/B3DGpuBackend.h"
#include "Renderer/B3DRenderer.h"
#include "Renderer/B3DRendererScene.h"
#include "Scene/B3DPrefab.h"
#include "Text/B3DFont.h"
#include "Text/B3DFontManager.h"
#include "Threading/B3DScheduler.h"
#include "Utility/B3DCommandLine.h"
#include "Utility/B3DConfigVariable.h"
#include "Utility/B3DDynamicLibrary.h"
#include "Utility/B3DPersistentCache.h"
#include "Utility/B3DPlatformUtility.h"

#define B3D_WAIT_FOR_DEBUGGER 0
#if B3D_WAIT_FOR_DEBUGGER 
#include <windows.h>
#define WIN32_LEAN_AND_MEAN
#endif

namespace b3d
{
	B3D_LOG_CATEGORY(LogRenderThread)
	B3D_LOG_CATEGORY(LogRenderer)
	B3D_LOG_CATEGORY(LogScene)
	B3D_LOG_CATEGORY(LogPhysics)
	B3D_LOG_CATEGORY(LogNavigation)
	B3D_LOG_CATEGORY(LogAudio)
	B3D_LOG_CATEGORY(LogNetwork)
	B3D_LOG_CATEGORY(LogRenderBackend)
	B3D_LOG_CATEGORY(LogBSLCompiler)
	B3D_LOG_CATEGORY(LogParticles)
	B3D_LOG_CATEGORY(LogResources)
	B3D_LOG_CATEGORY(LogFBXImporter)
	B3D_LOG_CATEGORY(LogPixelUtility)
	B3D_LOG_CATEGORY(LogTexture)
	B3D_LOG_CATEGORY(LogMesh)
	B3D_LOG_CATEGORY(LogGUI)
	B3D_LOG_CATEGORY(LogTrace)
	B3D_LOG_CATEGORY(LogMaterial)
	B3D_LOG_CATEGORY(LogFreeImageImporter)
	B3D_LOG_CATEGORY(LogScript)
	B3D_LOG_CATEGORY(LogImporter)
	B3D_LOG_CATEGORY(LogInput)

	TConfigVariable<bool> gDebugDisableErrorDialogs("debug.DisableErrorDialogs",
		"Disables interactive error dialogs (assert message boxes, abort prompts) so unattended runs fail fast "
		"instead of blocking until the dialog is dismissed. Error reports go to stderr instead. Set by --unattended.",
		false,
		ConfigVariableFlag::ReadOnly);

	TConfigVariable<bool> gDebugDisableEnsureBreaks("debug.DisableEnsureBreaks",
		"Failed ensures log an error but don't break into an attached debugger. Useful when running under a tool that attaches a "
		"debugger only to catch crashes, where a break would stop the run. Asserts and crashes still stop the process. "
		"Set by --unattended.",
		false,
		ConfigVariableFlag::ReadOnly);
} // namespace b3d

using namespace b3d;

Application::Application(const ApplicationCreateInformation& createInformation)
	: mPrimaryWindow(nullptr), mInformation(createInformation), mFrameRenderingFinishedSignal(SignalEvent::Mode::AutomaticallyReset, true), mSimThreadId(B3D_CURRENT_THREAD_ID), mRunMainLoop(false), mMainThreadScheduler(SchedulerCreateInformation())
{
#if B3D_WAIT_FOR_DEBUGGER
	while (!::IsDebuggerPresent())
		::Sleep(100);

	::DebugBreak();
#endif

	// Ensure all errors are reported properly
	CrashHandler::StartUp(createInformation.CrashHandling);
	if(createInformation.LogCallback)
		GetDebug().SetLogCallback(createInformation.LogCallback);

	const bool isHeadless = CommandLine::HasParameter("headless");
	if(isHeadless)
		mInformation.PrimaryWindow.Headless = true;
}

Application::Application(VideoMode videoMode, const String& title, bool fullscreen)
	: Application(BuildCreateInformation(videoMode, title, fullscreen))
{ }

Application::~Application()
{
	AutoreleasePoolScope autoreleasePool;

#if B3D_BUILD_TESTS
	// Must destroy before renderer library is unloaded
	mSnapshotTestRunner.reset();
#endif

	// Cleanup any new objects queued for destruction by unloaded scripts
	CoreObjectManager::Instance().SyncToRenderThread(true);
	GetRenderThread().PostCommand([]{}, "SyncToRenderThread() before shutdown", true);

	Cursor::ShutDown();

	GUIManager::ShutDown();
	SpriteManager::ShutDown();
	StockIcons::ShutDown();
	BuiltinResources::ShutDown();
	FontManager::ShutDown();
	RendererMaterialManager::ShutDown();
	VirtualInput::ShutDown();

	mPrimaryWindow->Destroy();
	mPrimaryWindow = nullptr;

	FolderMonitorManager::ShutDown();

	Importer::ShutDown();
	MeshManager::ShutDown();
	render::RayTracingManager::ShutDown(); // Before the render thread and the GPU devices go away
	PrefabManager::ShutDown();

	Input::ShutDown();

	FontAtlasRenderer::ShutDown();
	StringTableManager::ShutDown();
	ResourceListenerManager::ShutDown(); // Release before Resources is shut-down, as it may be holding resource handles internally
	Resources::ShutDown();
	PackageManager::ShutDown();
	GameObjectManager::ShutDown();

	// Audio manager must be released before the ResourceListenerManager, as any one-shot audio sources need to be
	// destroyed since they implement the IResourceListener interface
	AudioManager::ShutDown();

	// This must be done after all resources are released since it will unload the physics plugin, and some resources
	// might be instances of types from that plugin.
	PhysicsManager::ShutDown();

	RendererManager::ShutDown();

	// All CoreObject related modules should be shut down now. They have likely queued CoreObjects for destruction, so
	// we need to wait for those objects to get destroyed before continuing.
	CoreObjectManager::Instance().SyncToRenderThread(true);

	GetRenderThread().PostCommand([] {}, "SyncToRenderThread before shutdown", true);

#if B3D_PROFILING_ENABLED
	// The render thread has finished releasing profiler resources.
	GpuProfiler::ShutDown();
#endif

	mPrimaryGpu = nullptr;
	GpuBackendManager::ShutDown();

	CoreObjectManager::ShutDown(); // Must shut down before DynLibManager to ensure all objects are destroyed before unloading their libraries

	UnloadAllPlugins();
	DynamicLibraryManager::ShutDown();

	Time::ShutDown();
	DeferredCallManager::ShutDown();
	RenderThread::ShutDown();
#if B3D_PROFILING_ENABLED
	RenderStats::ShutDown();
	Trace::ShutDown();
	ProfilerCPU::ShutDown();
#endif
	MessageHandler::ShutDown();
	ShaderManager::ShutDown();
	ShaderRegistry::ShutDown();
	ShaderCompilers::ShutDown();

	mTaskScheduler = nullptr;
	Scheduler::UnbindFromCurrentThread();

	ConfigVariableManager::ShutDown();

	ThreadPool::ShutDown();
	Platform::ShutDown();
	FileSystem::ShutDown();

	CrashHandler::ShutDown();
}

void Application::OnStartUp()
{
	AutoreleasePoolScope autoreleasePool;

	FileSystem::StartUp();
	Platform::StartUp();
	ThreadPool::StartUp<TThreadPool<>>((Thread::GetLogicalCoreCount()));

	mMainThreadScheduler.BindToCurrentThread();

	SchedulerCreateInformation schedulerCreateInformation;
	schedulerCreateInformation.InternalWorkerThreadCount = (u32)Math::Max(1, (i32)Thread::GetLogicalCoreCount() - 2); // Reserve two threads for main + render thread
	schedulerCreateInformation.AffinityPolicy = B3DMakeShared<AnyOfThreadAffinityPolicy>(ThreadCoreMask::CreateAnyThreadMask()); // TODO - Mask out main + render threads

	mTaskScheduler = B3DMakeShared<Scheduler>(schedulerCreateInformation);

	// --unattended is used by tests and CI, where nobody is around to dismiss dialogs or resume from a debugger break. It's applied before the config
	// file and the command line, so both can still override it.
	if (CommandLine::HasParameter("unattended"))
	{
		gDebugDisableErrorDialogs.Set(true);
		gDebugDisableEnsureBreaks.Set(true);
	}

	// Initialize configuration variable system
	ConfigVariableManager::StartUp();

	// Apply as early as possible so any subsequent assert/abort fails fast instead of blocking on a dialog
	if (gDebugDisableErrorDialogs)
		PlatformUtility::DisableInteractiveErrorDialogs();

	if (gDebugDisableEnsureBreaks)
		PlatformUtility::DisableEnsureBreaks();

	mApplicationCache = PersistentCache::Create();
	mApplicationCache->Initialize(FileSystem::GetApplicationDataFolder());

	ShaderCompilers::StartUp();
	ShaderRegistry::StartUp();
	ShaderManager::StartUp(GetShaderIncludeHandler());
	MessageHandler::StartUp();
#if B3D_PROFILING_ENABLED
	ProfilerCPU::StartUp();
	Trace::StartUp();

	const String tracePath = CommandLine::GetParameterValue("trace-file");
	const i32 tracePort = CommandLine::GetParameterValueAsInt("trace-port", 0);
	const bool validPort = tracePort > 0 && tracePort <= 65535;
	if(CommandLine::HasParameter("trace-port") && !validPort)
		B3D_LOG(Error, LogTrace, "Expected --trace-port to be between 1 and 65535.");

	TShared<DataStream> traceStream;
	if(!tracePath.empty())
	{
		traceStream = FileSystem::CreateAndOpenFile(Path(tracePath), FileAccessFlag::Write | FileAccessFlag::Shared);
		if(!traceStream)
			B3D_LOG(Error, LogTrace, "Cannot open trace file {0}.", tracePath);
	}

	if(traceStream || validPort)
		GetTrace().AddConsumer(B3DMakeShared<TraceWriter>(std::move(traceStream), validPort ? (u16)tracePort : 0, CommandLine::GetParameterValue("trace-host", "127.0.0.1")));

	RenderStats::StartUp();
#endif
	RenderThread::StartUp();
	StringTableManager::StartUp();
	DeferredCallManager::StartUp();
	Time::StartUp();

	// Handle --help-config
	if (CommandLine::HasParameter("list-config-variables"))
	{
		ConfigVariableManager::Instance().PrintHelp();
		StopMainLoop();
	}

	mExitAfterNFrames = (u32)CommandLine::GetParameterValueAsInt("exit-after-n-frames", 0);

	i32 defaultFixedTimestep = 0;
#if B3D_BUILD_TESTS
	const SnapshotTestConfiguration snapshotTestConfiguration = SnapshotTestConfiguration::ParseFromCommandLine();

	if(snapshotTestConfiguration.Enabled)
	{
		defaultFixedTimestep = 60;
		mSnapshotTestRunner = B3DMakeUnique<SnapshotTestRunner>(snapshotTestConfiguration);
	}
#endif

	const i32 fixedTimestepFPS = CommandLine::GetParameterValueAsInt("fixed-timestep", defaultFixedTimestep);
	if(fixedTimestepFPS > 0)
		GetTime().SetFixedDeltaTime(1.0f / (float)fixedTimestepFPS);

	DynamicLibraryManager::StartUp();
	CoreObjectManager::StartUp();
	GameObjectManager::StartUp();
	PackageManager::StartUp();
	Resources::StartUp();
	ResourceListenerManager::StartUp();

	GpuBackendManager::StartUp();
	GpuBackendManager::Instance().Initialize(mInformation.GpuBackend);

	mPrimaryGpu = GpuBackend::Instance().GetDevice(0);
	mPrimaryGpu->Initialize();
	GetResources().SetSupportedStreamingDataFormats(mPrimaryGpu->GetCapabilities().StreamingDataFormats);

	mPrimaryWindow = RenderWindow::Create(mInformation.PrimaryWindow, nullptr);

	FontAtlasRenderer::StartUp();
	Input::StartUp();
	RendererManager::StartUp();

	// Must be initialized before the scene manager, as game scene creation triggers physics scene creation
	PhysicsManager::StartUp(mInformation.Physics, mInformation.PhysicsCooking);
	PrefabManager::StartUp();
	RendererManager::Instance().SetActive(mInformation.Renderer, GetPrimaryGpuDevice());
	StartUpRenderer();

#if B3D_PROFILING_ENABLED
	GpuProfiler::StartUp();
#endif
	MeshManager::StartUp();
	render::RayTracingManager::StartUp();
	Importer::StartUp();
	AudioManager::StartUp(mInformation.Audio);
	FolderMonitorManager::StartUp();

	for(auto& importerName : mInformation.Importers)
		LoadPlugin(importerName);

	// Built-in importers
	FGAImporter* fgaImporter = B3DNew<FGAImporter>();
	Importer::Instance().RegisterAssetImporter(fgaImporter);

	PlainTextImporter* importer = B3DNew<PlainTextImporter>();
	Importer::Instance().RegisterAssetImporter(importer);

	VirtualInput::StartUp();
	StockIcons::StartUp();
	FontManager::StartUp(); // Must be started before BuiltinResources, which indexes the built-in font folder
	BuiltinResources::StartUp();
	RendererMaterialManager::StartUp();
	RendererManager::Instance().Initialize();
	SceneManager::StartUp(); // Must be initialized after the renderer
	SpriteManager::StartUp();
	GUIManager::StartUp();
	ShortcutManager::StartUp();

	Cursor::StartUp();
	Cursor::Instance().SetCursor(CursorType::Arrow);
	Platform::SetIcon(BuiltinResources::Instance().GetFrameworkIcon());

	SceneManager::Instance().SetMainCameraRenderTarget(GetPrimaryWindow());
	DebugDraw::StartUp();

	StartUpScriptManager();
}

void Application::OnShutDown()
{
	AutoreleasePoolScope autoreleasePool;

	// Need to clear all objects before I unload any plugins, as they
	// could have allocated parts or all of those objects.
	const UnorderedMap<SceneInstance*, WeakSPtr<SceneInstance>> allScenes = GetSceneManager().GetAllScenes();
	for(const auto& entry : allScenes)
	{
		const TShared<SceneInstance>& scene = entry.second.lock();
		if(scene == nullptr)
			continue;

		scene->Clear(true);
	}

	// Flush to render thread, before we shut down the scene manager (otherwise the sync operation won't run for those scenes,
	// and deallocation requests will never reach the render thread)
	CoreObjectManager::Instance().SyncToRenderThread(true);
	GetRenderThread().PostCommand([]{}, "SyncToRenderThread() before SceneManager shutdown", true);

	// Resources too (Prefabs especially, since they hold the same data as a scene)
	Resources::Instance().UnloadAll();

	// Shut down before script manager as scripts could have registered shortcut callbacks
	ShortcutManager::ShutDown();

	ScriptManager::ShutDown();
	DebugDraw::ShutDown();

	SceneManager::ShutDown(); // Needs to trigger after ScriptManager, as script objects may still be referencing scene objects
}

void Application::RunMainLoop()
{
	BeginMainLoop();

	while(IsMainLoopRunning())
	{
		// Limit FPS if needed
		if(mFrameStep > 0)
		{
			u64 currentTime = GetTime().GetTimePrecise();
			u64 nextFrameTime = mLastFrameTime + mFrameStep;
			while(nextFrameTime > currentTime)
			{
				u32 waitTime = (u32)(nextFrameTime - currentTime);

				// If waiting for longer, sleep
				if(waitTime >= 2000)
				{
					Platform::Sleep(waitTime / 1000);
					currentTime = GetTime().GetTimePrecise();
				}
				else
				{
					// Otherwise we just spin, sleep timer granularity is too low and we might end up wasting a
					// millisecond otherwise.
					// Note: For mobiles where power might be more important than input latency, consider using sleep.
					while(nextFrameTime > currentTime)
						currentTime = GetTime().GetTimePrecise();
				}
			}

			mLastFrameTime = currentTime;
		}

		AutoreleasePoolScope autoreleasePool;
		RunMainLoopFrame();
	}

	EndMainLoop();
}

void Application::StopMainLoop()
{
	mRunMainLoop = false; // No sync primitives needed, in that rare case of
	// a race condition we might run the loop one extra iteration which is acceptable
}

void Application::BeginMainLoop()
{
	GetDebug().SetLogRequiresExplicitFlush(true);
	mRunMainLoop = true;
}

void Application::EndMainLoop()
{
	GetDebug().SetLogRequiresExplicitFlush(false);
#if B3D_BUILD_TESTS
	// Finalize test runner before waiting for frame completion
	if(mSnapshotTestRunner != nullptr)
		mSnapshotTestRunner->Finalize();
#endif

	WaitUntilFrameFinished();
}

void Application::RunMainLoopFrame()
{
#if B3D_PROFILING_ENABLED
	const u64 frame = GetTime().GetCurrentFrameIndex() + 1;
	Trace& trace = GetTrace();
	trace.SetFrame(frame);
	if(trace.IsRecording())
	{
		const u64 timestamp = GetTraceTimestamp();
		if(timestamp >= mNextMemorySample)
		{
			constexpr u64 kMemorySampleIntervalNs = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::seconds(1)).count();
			mNextMemorySample = timestamp + kMemorySampleIntervalNs;

			MemoryTraceSample sample = MemoryTraceSample::Capture();
			if(mPrimaryGpu)
				sample.GpuMemoryBytes = mPrimaryGpu->GetMemoryManager().GetDeviceMemoryUsage();

			trace.Record(TraceEvent(timestamp, GetTraceThreadId(), frame, std::move(sample)));
		}
	}

	GetProfilerCPU().BeginThread("Main", frame);

	// PreUpdate may already submit commands, and the main thread can begin the next frame before they run.
	GetRenderThread().PostCommand([frame] { GetProfilerCPU().BeginThread("Render", frame); }, "BeginRenderThreadProfiling");
#endif

	Platform::Update();
	DeferredCallManager::Instance().UpdateInternal();
	GetTime().Update();

#if B3D_BUILD_TESTS
	// Applications can queue their own window presentation as early as PreUpdate().
	if(mSnapshotTestRunner != nullptr)
	{
		mSnapshotTestRunner->PrepareForScreenCapture();
		mSnapshotTestRunner->RequestScreenCapture();
	}
#endif

	{
		const UnorderedMap<SceneInstance*, WeakSPtr<SceneInstance>>& allScenes = GetSceneManager().GetAllScenes();

		// Note: Can we do this as part of SceneInstance::Update? Would clean up this bit of code
		for(const auto& entry : allScenes)
		{
			const TShared<SceneInstance>& scene = entry.second.lock();
			scene->GetTime().Update();
		}
	}
	GetInput().Update();
	// RenderWindowManager::update needs to happen after Input::update and before Input::_triggerCallbacks,
	// so that all input is properly captured in case there is a focus change, and so that
	// focus change is registered before input events are sent out (mouse press can result in code
	// checking if a window is in focus, so it has to be up to date)
	RenderWindowManager::Instance().Update();
	GetInput().TriggerCallbacks();
	GetDebug().TriggerCallbacksInternal();
	FolderMonitorManager::Instance().Update();

	PreUpdate();

	{
		// Purposefully make a copy, assume components Updates can modify the active scene list
		const UnorderedMap<SceneInstance*, WeakSPtr<SceneInstance>> allScenes = GetSceneManager().GetAllScenes();
		for(const auto& entry : allScenes)
		{
			const TShared<SceneInstance>& scene = entry.second.lock();
			if(scene == nullptr)
				continue;

			scene->FixedUpdate();
			PROFILE_CALL(scene->Update(), "Scene update");
		}
	}

	GetAudio().Update();

	// Update plugins
	for(const auto& pair : mLoadedPlugins)
	{
		if(pair.second.UpdateFn != nullptr)
			pair.second.UpdateFn();
	}

	PostUpdate();

	mApplicationCache->Update();

	PerFrameData perFrameData;

	// Update particles and animation
	{
		const UnorderedMap<SceneInstance*, WeakSPtr<SceneInstance>>& allScenes = GetSceneManager().GetAllScenes();

		// Note: Can we do this as part of SceneInstance::Update? Would clean up this bit of code
		for(const auto& entry : allScenes)
		{
			const TShared<SceneInstance>& scene = entry.second.lock();
			render::RendererScene* const rendererSceneProxy = B3DGetRenderProxy(scene->GetRendererScene()).get();

			// Evaluate animation after scene and plugin updates because the renderer will just now be displaying the
			// animation we sent on the previous frame, and we want the scene information to match to what is displayed.

			PerSceneFrameData perSceneFrameData;
			perSceneFrameData.Animation = scene->GetAnimationScene()->Update(mInformation.AsyncAnimation);
			perSceneFrameData.Particles = scene->GetParticleScene()->Update(*perSceneFrameData.Animation);

			perFrameData.PerSceneData[rendererSceneProxy] = std::move(perSceneFrameData);
		}
	}

	// Send out resource events in case any were loaded/destroyed/modified
	ResourceListenerManager::Instance().Update();

	// Trigger any renderer task callbacks (should be done before scene object update, or core sync, so objects have
	// a chance to respond to the callback).
	RendererManager::Instance().GetActive()->Update();

	// Render and main thread run in lockstep. This will result in a larger input latency than if I was
	// running just a single thread. Latency becomes worse if the render thread takes longer than main
	// thread, in which case main thread needs to wait. Optimal solution would be to get an average
	// difference between main/render thread and start the main thread a bit later so they finish at nearly the same time.
	WaitUntilFrameFinished();

	// Apply deferred config variable updates at frame boundary (render thread is idle)
	ConfigVariableManager::Instance().ApplyPendingUpdates();

	PROFILE_CALL(RendererManager::Instance().GetActive()->RenderAll(perFrameData), "Render");

	GetRenderThread().PostCommand([this] { FrameRenderingFinishedCallback(); }, "FrameRenderingFinishedCallback");
#if B3D_PROFILING_ENABLED
	GetRenderThread().PostCommand([this] { EndRenderThreadProfiling(); }, "EndRenderThreadProfiling");

	GetProfilerCPU().EndThread();
#endif

	// Check if we should exit after N frames
	if(mExitAfterNFrames > 0 && GetTime().GetCurrentFrameIndex() >= mExitAfterNFrames)
		StopMainLoop();
}

void Application::WaitUntilFrameFinished()
{
	mFrameRenderingFinishedSignal.Wait();
}

void Application::SetFpsLimit(u32 limit)
{
	if(limit > 0)
		mFrameStep = (u64)1000000 / limit;
	else
		mFrameStep = 0;
}

void Application::PreUpdate()
{
	VirtualInput::Instance().Update();
}

void Application::PostUpdate()
{
	UpdateScriptManager();

	PROFILE_CALL(GUIManager::Instance().Update(), "GUI");
	DebugDraw::Instance().Update();
}

void Application::StartUpRenderer()
{
	// Do nothing, we activate the renderer at a later stage
}

void Application::StartUpScriptManager()
{
	ScriptManager::StartUp();
}

void Application::UpdateScriptManager()
{
	ScriptManager::Instance().Update();
}

void Application::NotifyQuitRequested()
{
	StopMainLoop();
}

void Application::FrameRenderingFinishedCallback()
{
	mFrameRenderingFinishedSignal.Signal();
}

#if B3D_PROFILING_ENABLED
void Application::EndRenderThreadProfiling()
{
	GpuProfiler::Instance().Update();

	GetProfilerCPU().EndThread();
}
#endif

void* Application::LoadPlugin(const String& pluginName, void* passThrough)
{
	B3D_ASSERT(mLoadedPlugins.find(pluginName) == mLoadedPlugins.end());

	LoadedPlugin plugin = PluginLoader::Load(pluginName, passThrough);
	mLoadedPlugins[pluginName] = plugin;

	return plugin.ReturnValue;
}

void Application::UnloadPlugin(const String& pluginName)
{
	auto found = mLoadedPlugins.find(pluginName);
	if(found == mLoadedPlugins.end())
		return;

	PluginLoader::Unload(found->second);
	mLoadedPlugins.erase(found);
}

void Application::UnloadAllPlugins()
{
	for(auto& entryPair : mLoadedPlugins)
		PluginLoader::Unload(entryPair.second);

	mLoadedPlugins.clear();
}

ApplicationCreateInformation Application::BuildCreateInformation(VideoMode videoMode, const String& title, bool fullscreen)
{
	ApplicationCreateInformation createInformation;

	createInformation.GpuBackend = CommandLine::GetParameterValue("gpu.backend", B3D_GPU_BACKEND);
	createInformation.Renderer = B3D_RENDERER;
	createInformation.Audio = B3D_AUDIO_BACKEND;
	createInformation.Physics = B3D_PHYSICS_BACKEND;

#if B3D_BUILD_IMPORTERS
	createInformation.Importers.push_back("bsfFreeImgImporter");
	createInformation.Importers.push_back("bsfFBXImporter");
	createInformation.Importers.push_back("bsfFontImporter");
	createInformation.Importers.push_back("bsfSL");
#endif

	createInformation.PrimaryWindow.VideoMode = videoMode;
	createInformation.PrimaryWindow.Fullscreen = fullscreen;
	createInformation.PrimaryWindow.Title = title;

	return createInformation;
}

TShared<IShaderIncludeHandler> Application::GetShaderIncludeHandler() const
{
	return B3DMakeShared<EngineShaderIncludeHandler>();
}

namespace b3d
{
Application& GetApplication()
{
	return static_cast<Application&>(Application::Instance());
}
} // namespace b3d
