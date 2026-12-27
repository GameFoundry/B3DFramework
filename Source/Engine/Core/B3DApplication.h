//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Plugin/B3DPluginLoader.h"
#include "GpuBackend/B3DRenderWindow.h"
#include "Utility/B3DEvent.h"
#include "Utility/B3DModule.h"

#if B3D_BUILD_TESTS
#include "Testing/B3DSnapshotTestRunner.h"
#endif

namespace b3d
{
	class PersistentCache;

	/** @addtogroup Application
	 *  @{
	 */

	/**	Structure containing parameters for starting the application. */
	struct B3D_SCRIPT_EXPORT(DocumentationGroup(Application), ExportAsStruct(true), API(FrameworkOnly)) ApplicationCreateInformation
	{
		ApplicationCreateInformation() = default;
		ApplicationCreateInformation(const VideoMode& videoMode, const String& title, bool fullscreen)
		{
			PrimaryWindow.VideoMode = videoMode;
			PrimaryWindow.Title = title;
			PrimaryWindow.Fullscreen = fullscreen;
		}

		String GpuBackend; /**< Name of the GPU backend plugin to use. */
		String Renderer; /**< Name of the renderer plugin to use. */
		String Physics; /**< Name of physics plugin to use. */
		String Audio; /**< Name of the audio plugin to use. */
		String Input; /**< Name of the input plugin to use. */

		/**
		 * True if physics cooking library should be loaded. Cooking is useful for creating collision meshes during
		 * development type, but might be unnecessary in the final application. When turned off you can save on space by
		 * not shipping the cooking library.
		 */
		bool PhysicsCooking = true;

		/**
		 * True if animation should be evaluated at the same time while rendering is happening. This introduces a one
		 * frame delay to all animations but can result in better performance. If false the animation will be forced
		 * to finish evaluating before rendering starts, ensuring up-to-date frame but potentially blocking the rendering
		 * thread from moving forward until the animation finishes.
		 */
		bool AsyncAnimation = true;

		RenderWindowCreateInformation PrimaryWindow; /**< Describes the window to create during start-up. */

		Vector<String> Importers; /**< A list of importer plugins to load. */

		/**
		 *If specified Log will call this function whenever a new log message is added. If this returns true then
		 * the default action of the log will be skipped.
		 */
		B3D_SCRIPT_EXPORT(Exclude(true))
		std::function<bool(const String& message, LogVerbosity verbosity, const char* categoryName)> LogCallback;

		/** Crash handling customization */
		B3D_SCRIPT_EXPORT(Exclude(true))
		CrashHandlerSettings CrashHandling;
	};

	/**	Primary entry point for the framework. Handles startup and shutdown. */
	class B3D_SCRIPT_EXPORT() Application : public Module<Application>
	{
	public:
		B3D_EXPORT Application(const ApplicationCreateInformation& createInformation);
		B3D_EXPORT Application(VideoMode videoMode, const String& title, bool fullscreen);
		B3D_EXPORT ~Application() override;

		/**
		 * Executes the main loop. This will update your components and modules, queue objects for rendering and run
		 * the simulation. Usually called immediately after startUp().
		 *
		 * This will run infinitely until stopMainLoop is called (usually from another thread or internally).
		 */
		B3D_EXPORT void RunMainLoop();

		/**	Stops the (infinite) main loop from running. The loop will complete its current cycle before stopping. */
		B3D_EXPORT void StopMainLoop();

		bool IsMainLoopRunning() const { return mRunMainLoop; }

		/** Changes the maximum FPS the application is allowed to run in. Zero means unlimited. */
		B3D_EXPORT void SetFpsLimit(u32 limit);

		/**
		 * Issues a request for the application to close. Application may choose to ignore the request depending on the
		 * circumstances and the implementation.
		 */
		B3D_EXPORT virtual void NotifyQuitRequested();

		/** Call before the first time runMainLoopFrame is called */
		B3D_EXPORT virtual void BeginMainLoop();

		/** Call after the last time runMainLoopFrame is called */
		B3D_EXPORT virtual void EndMainLoop();

		/** Alternative to runMainLoop, processes one step at a time */
		B3D_EXPORT void RunMainLoopFrame();

		/** Waits until previous frame is complete */
		B3D_EXPORT void WaitUntilFrameFinished();

		/**	Returns the main window that was created on application start-up. */
		TShared<RenderWindow> GetPrimaryWindow() const { return mPrimaryWindow; }

		/** Returns the primary GPU on which to perform rendering. */
		TShared<GpuDevice> GetPrimaryGpuDevice() const { return mPrimaryGpu; }

		/** Returns true if the primary window renders off-screen, with no native window on the desktop. */
		bool IsHeadless() const { return mInformation.PrimaryWindow.Headless; }

		/**
		 * Returns a unique identifier of the main thread.
		 *
		 * @note	Thread safe.
		 */
		ThreadId GetMainThreadId() const { return mSimThreadId; }

		/**	Returns true if the application is running in an editor, false if standalone. */
		virtual bool IsEditor() const { return false; }

		/** Returns cache for storing application-wide data that persists application reset. */
		PersistentCache& GetApplicationCache() { return *mApplicationCache; }

		/** Returns the scheduler on which you can queue tasks on for execution on worker threads. */
		Scheduler& GetTaskScheduler() const { return *mTaskScheduler; }

		/** Returns the scheduler responsible for running tasks on the main thread. */
		Scheduler& GetMainThreadScheduler() { return mMainThreadScheduler; }

		/**
		 * Loads a plugin.
		 *
		 * @param[in]	pluginName	Name of the plugin to load, without extension.
		 * @param[in]	passThrough	Optional parameter that will be passed to the loadPlugin function.
		 * @return					Value returned from the plugin start-up method.
		 */
		B3D_EXPORT void* LoadPlugin(const String& pluginName, void* passThrough = nullptr);

		/**	Unloads a previously loaded plugin. */
		B3D_EXPORT void UnloadPlugin(const String& pluginName);

		/** Unloads all loaded plugins. */
		B3D_EXPORT void UnloadAllPlugins();

		/**
		 * Builds the start-up descriptor structure, filling out the provided parameters and using the default values
		 * for the rest.
		 */
		B3D_EXPORT static ApplicationCreateInformation BuildCreateInformation(VideoMode videoMode, const String& title, bool fullscreen);

	protected:
		B3D_EXPORT void OnStartUp() override;
		B3D_EXPORT void OnShutDown() override;

		/**	Called for each iteration of the main loop. Called before any game objects or plugins are updated. */
		B3D_EXPORT virtual void PreUpdate();

		/**	Called for each iteration of the main loop. Called after all game objects and plugins are updated. */
		B3D_EXPORT virtual void PostUpdate();

		/**	Initializes the renderer specified during construction. Called during initialization. */
		B3D_EXPORT virtual void StartUpRenderer();

		/**	Returns a handler that is used for resolving shader include file paths. */
		B3D_EXPORT virtual TShared<IShaderIncludeHandler> GetShaderIncludeHandler() const;

		/** Initializes the script manager. */
		B3D_EXPORT virtual void StartUpScriptManager();

		/** Calls per-frame update on the script manager. */
		B3D_EXPORT virtual void UpdateScriptManager();

		/**	Called when the frame finishes rendering. */
		B3D_EXPORT void FrameRenderingFinishedCallback();

#if B3D_PROFILING_ENABLED
		/**	Called by the render thread to end profiling. */
		B3D_EXPORT void EndRenderThreadProfiling();

		u64 mNextMemorySample = 0; /**< Next process and GPU memory sample, in monotonic nanoseconds. */
#endif

		TShared<RenderWindow> mPrimaryWindow;
		TShared<GpuDevice> mPrimaryGpu;
		Scheduler mMainThreadScheduler;
		TShared<Scheduler> mTaskScheduler;
		ApplicationCreateInformation mInformation;

		// Frame limiting
		u64 mFrameStep = 16666; // 60 times a second in microseconds
		u64 mLastFrameTime = 0; // Microseconds

		u32 mExitAfterNFrames = 0; /**< 0 = unlimited. */

		TShared<PersistentCache> mApplicationCache;
		UnorderedMap<String, LoadedPlugin> mLoadedPlugins;

		SignalEvent mFrameRenderingFinishedSignal;
		ThreadId mSimThreadId;

		volatile bool mRunMainLoop;

#if B3D_BUILD_TESTS
		TUnique<SnapshotTestRunner> mSnapshotTestRunner;
#endif
	};

	/** Easy way to access Application. */
	B3D_EXPORT Application& GetApplication();

	/** Returns false if currently not at the main thread, and triggers an ensure. */
	B3D_EXPORT inline bool EnsureMainThread()
	{
		return B3D_ENSURE(B3D_CURRENT_THREAD_ID == Application::Instance().GetMainThreadId());
	}
	/** @} */
} // namespace b3d
