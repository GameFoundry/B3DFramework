//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Managers/B3DGpuBackendManager.h"
#include "CoreObject/B3DRenderThread.h"
#include "GpuBackend/B3DGpuAsyncUploader.h"
#include "GpuBackend/B3DGpuBackend.h"
#include "GpuBackend/B3DGpuDevice.h"
#include "Plugin/B3DPluginLoader.h"

using namespace b3d;

GpuBackendManager::~GpuBackendManager()
{
	if(mGpuBackendInitialized)
	{
		GetRenderThread().PostCommand([]
		{
			// Pending reads can submit more GPU work. Finish their callbacks on the render thread before the backend releases its devices.
			GpuBackend& backend = GpuBackend::Instance();

			for(u32 deviceIndex = 0; deviceIndex < backend.GetDeviceCount(); ++deviceIndex)
			{
				const TShared<GpuDevice> device = backend.GetDevice(deviceIndex);
				if(device && device->IsInitialized() && device->HasSubmitThread())
				{
					device->GetAsyncUploader().WaitForAllBatches();

					// The batch may hold the last reference to a proxy that must be destroyed on this thread.
					device->GetMemoryDefragmenter().ShutDown();
				}
			}
		}, "Drain GPU uploads and defragmentation before shutdown", true);

		GpuBackend::ShutDown();
	}

	// Flush any pending render thread work before unloading the plugin DLL,
	// since GPU backend code referenced by the render thread lives in it.
	if(mPlugin.Library != nullptr || mPlugin.ReturnValue != nullptr)
		GetRenderThread().PostCommand([] {}, "GpuBackendManager plugin unload flush", true);

	PluginLoader::Unload(mPlugin);
	mFactory = nullptr;
}

void GpuBackendManager::Initialize(const String& pluginFilename)
{
	if(!B3D_ENSURE(!mGpuBackendInitialized))
		return;

	mPlugin = PluginLoader::Load(pluginFilename);
	mFactory = static_cast<GpuBackendFactory*>(mPlugin.ReturnValue);

	if(mFactory != nullptr)
	{
		mFactory->Create();
		mGpuBackendInitialized = true;
	}
}
