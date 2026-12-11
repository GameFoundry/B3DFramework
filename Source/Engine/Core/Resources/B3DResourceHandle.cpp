//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DPrerequisites.h"
#include "Resources/B3DResourceHandle.h"
#include "Resources/B3DResource.h"
#include "RTTI/B3DResourceHandleRTTI.h"
#include "Resources/B3DResources.h"
#include "Managers/B3DResourceListenerManager.h"
#include "Script/B3DIScriptObjectWrapper.h"
#include "B3DApplication.h"
#include "Threading/B3DSignal.h"

using namespace b3d;

void ResourceHandleData::DestroyManagedResource()
{
	if(!IsCreated)
		return; // Already destroyed or never created

	GetResources().Destroy(*this);
}

void ResourceHandleData::DestroySelf()
{
	// If Resources module is destroyed we're shutting down and no need to clear handle data
	if(!Resources::IsDestroyed())
		GetResources().DestroyHandleData(*this);

	B3DDelete(this);
}

Signal ResourceHandle::mResourceCreatedCondition;
Mutex ResourceHandle::mResourceCreatedMutex;

bool ResourceHandle::IsLoaded(bool checkDependencies) const
{
	bool isLoaded = (mData != nullptr && mData->IsCreated && mData->Object != nullptr);

	if(checkDependencies && isLoaded)
	{
		const TShared<Resource> resource = mData->GetResource();
		isLoaded = resource != nullptr && resource->AreDependenciesLoaded();
	}

	return isLoaded;
}

void ResourceHandle::BlockUntilLoaded(bool waitForDependencies) const
{
	if(mData == nullptr)
		return;

	if(!mData->IsCreated)
	{
		Lock lock(mResourceCreatedMutex);
		mResourceCreatedCondition.Wait(lock, [this] { return mData->IsCreated.load(); });

		// Send out ResourceListener events right away, as whatever called this method probably also expects the
		// listener events to trigger immediately as well
		if(B3D_CURRENT_THREAD_ID == GetApplication().GetMainThreadId())
			ResourceListenerManager::Instance().NotifyListeners(mData->Id);
	}

	// Null if the load failed
	const TShared<Resource> resource = mData->GetResource();
	if(waitForDependencies && resource != nullptr)
	{
		B3DMarkAllocatorFrame();

		{
			FrameVector<HResource> dependencies;
			resource->GetResourceDependencies(dependencies);

			for(auto& dependency : dependencies)
				dependency.BlockUntilLoaded(waitForDependencies);
		}

		B3DClearAllocatorFrame();
	}
}

void ResourceHandle::Destroy() const
{
	// Explicit destroy is only safe from the main thread because:
	// - Script objects can only safely be destroyed from the main thread
	// - We don't require TResourceHandle pinning on the main thread, so we can't know if something is currently using it
	//
	// Neither of those is an issue if the resource is destroyed due to handle going out of scope, because we know then nothing is using it.
	// (Script objects in particular are guaranteed to hold a handle on the main thread, so they will be destroyed before the resource is destroyed.)
	if(!EnsureMainThread())
		return;

	if(mData == nullptr || !mData->IsCreated)
		return;

	mData->DestroyManagedResource();
}

void ResourceHandle::ReleaseInternalReference()
{
	GetResources().ReleaseInternalReference(*this);
}

void ResourceHandle::AssociateResourceWithHandle(const TShared<Resource>& resource, const UUID& resourceId)
{
	mData->SetResource(resource);

	if(resource != nullptr)
		mData->Id = resourceId;
}

void ResourceHandle::NotifyLoadComplete()
{
	if(!mData->IsCreated)
	{
		Lock lock(mResourceCreatedMutex);
		{
			mData->IsCreated = true;
		}

		mResourceCreatedCondition.NotifyAll();
	}
}

void ResourceHandle::ReportIfNotLoaded() const
{
	B3D_ENSURE_LOG(IsLoaded(false), "Trying to access a resource that hasn't been loaded yet.");
}

RTTIType* WeakResourceHandle::GetRttiStatic()
{
	return WeakResourceHandleRTTI::Instance();
}

RTTIType* WeakResourceHandle::GetRtti() const
{
	return GetRttiStatic();
}

void StrongResourceHandle::ReplaceResource(const TShared<Resource>& resource) const
{
	if(!EnsureMainThread() || !B3D_ENSURE(resource != nullptr && resource->GetId() == GetId()))
		return;

	const TShared<Resource> replacedResource = mData->GetResource();
	if(replacedResource == nullptr || replacedResource == resource)
		return;

	const HResource handle(mData);
	resource->SetHandle(handle.GetWeak());
	mData->SetResource(resource);

	// The script object stays with the handle, unless the new resource has another type or a script object of its own. In either case separate it from
	// the replaced resource while we know we're on the main thread, otherwise some random thread may do it when the replaced resource goes out of
	// scope, and script objects don't support that.
	IScriptObjectWrapper* const scriptObjectWrapper = replacedResource->GetScriptObjectWrapper();
	const bool canKeepScriptObject = resource->GetTypeId() == replacedResource->GetTypeId() && resource->GetScriptObjectWrapper() == nullptr;
	if(scriptObjectWrapper != nullptr && canKeepScriptObject)
		scriptObjectWrapper->ReplaceNativeObject(*resource);
	else
		replacedResource->DetachScriptObject();

	// A resource whose dependencies are still loading is reported once they are loaded
	if(!IsLoaded(false))
		return;

	GetResources().OnResourceModified(handle);
	ResourceListenerManager::Instance().NotifyListeners(GetId());
}

RTTIType* StrongResourceHandle::GetRttiStatic()
{
	return StrongResourceHandleRTTI::Instance();
}

RTTIType* StrongResourceHandle::GetRtti() const
{
	return GetRttiStatic();
}
