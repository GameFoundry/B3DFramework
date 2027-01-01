//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DScriptNavigationScene.generated.h"
#include "B3DMonoMethod.h"
#include "B3DMonoClass.h"
#include "B3DMonoUtil.h"
#include "../../../Engine/Core/Navigation/B3DNavigationScene.h"
#include "B3DScriptResourceManager.h"
#include "Wrappers/B3DScriptRRefBase.h"
#include "Wrappers/B3DScriptAsyncOp.h"
#include "../../../Engine/Core/Navigation/B3DNavigationMesh.h"
#include "B3DScriptTVector3.generated.h"
#include "B3DScriptNavigationPath.generated.h"
#include "B3DScriptNavigationRayHit.generated.h"
#include "B3DScriptNavigationPathOptions.generated.h"
#include "B3DScriptNavigationQueryOptions.generated.h"

namespace b3d
{
	ScriptNavigationScene::ScriptNavigationScene(const TShared<NavigationScene>& nativeObject)
		:TScriptNonReflectableWrapper(nativeObject)
	{
		RegisterEvents();
	}

	ScriptNavigationScene::~ScriptNavigationScene()
	{
		UnregisterEvents();
	}

	void ScriptNavigationScene::SetupScriptBindings()
	{
		sInteropMetaData.ScriptClass->AddInternalCall("Internal_SetNavigationMesh", (void*)&ScriptNavigationScene::InternalSetNavigationMesh);
		sInteropMetaData.ScriptClass->AddInternalCall("Internal_GetNavigationMesh", (void*)&ScriptNavigationScene::InternalGetNavigationMesh);
		sInteropMetaData.ScriptClass->AddInternalCall("Internal_FindPath", (void*)&ScriptNavigationScene::InternalFindPath);
		sInteropMetaData.ScriptClass->AddInternalCall("Internal_FindPathAsync", (void*)&ScriptNavigationScene::InternalFindPathAsync);
		sInteropMetaData.ScriptClass->AddInternalCall("Internal_IsPathValid", (void*)&ScriptNavigationScene::InternalIsPathValid);
		sInteropMetaData.ScriptClass->AddInternalCall("Internal_FindNearestPoint", (void*)&ScriptNavigationScene::InternalFindNearestPoint);
		sInteropMetaData.ScriptClass->AddInternalCall("Internal_RayCast", (void*)&ScriptNavigationScene::InternalRayCast);

	}

	MonoObject* ScriptNavigationScene::CreateScriptObject(bool construct)
	{
		bool dummy = false;
		void* ctorParams[1] = { &dummy };

		if(construct)
			return sInteropMetaData.ScriptClass->CreateInstance("bool", ctorParams);

		return sInteropMetaData.ScriptClass->CreateInstance(false);
	}
	void ScriptNavigationScene::InternalSetNavigationMesh(ScriptNavigationScene* self, MonoObject* mesh)
	{
		if(!self->IsNativeObjectValid())
			return;

		TResourceHandle<NavigationMesh> tmpmesh;
		ScriptRRefBase* scriptObjectWrappermesh;
		scriptObjectWrappermesh = ScriptRRefBase::GetScriptObjectWrapper(mesh);
		if(scriptObjectWrappermesh != nullptr)
			tmpmesh = B3DStaticResourceCast<NavigationMesh>(scriptObjectWrappermesh->GetNativeObject());
		static_cast<NavigationScene*>(self->GetNativeObject())->SetNavigationMesh(tmpmesh);
	}

	MonoObject* ScriptNavigationScene::InternalGetNavigationMesh(ScriptNavigationScene* self)
	{
		TResourceHandle<NavigationMesh> tmp__output;
		if(!self->IsNativeObjectValid())
			return {};

		tmp__output = static_cast<NavigationScene*>(self->GetNativeObject())->GetNavigationMesh();

		MonoObject* __output;
		ScriptRRefBase* script__output;
		script__output = ScriptResourceManager::Instance().GetScriptRRef(tmp__output);
		if(script__output != nullptr)
			__output = script__output->GetScriptObject();
		else
			__output = nullptr;

		return __output;
	}

	bool ScriptNavigationScene::InternalFindPath(ScriptNavigationScene* self, TVector3<float>* start, TVector3<float>* end, __NavigationPathInterop* outPath, __NavigationPathOptionsInterop* options)
	{
		bool tmp__output;
		if(!self->IsNativeObjectValid())
			return {};

		NavigationPath tmpoutPath;
		NavigationPathOptions tmpoptions;
		tmpoptions = ScriptNavigationPathOptions::FromInterop(*options);
		tmp__output = static_cast<NavigationScene*>(self->GetNativeObject())->FindPath(*start, *end, tmpoutPath, tmpoptions);

		bool __output;
		__output = tmp__output;
		__NavigationPathInterop interopoutPath;
		interopoutPath = ScriptNavigationPath::ToInterop(tmpoutPath);
		MonoUtil::ValueCopy(outPath, &interopoutPath, ScriptNavigationPath::GetMetaData()->ScriptClass->GetInternalClass());

		return __output;
	}

	MonoObject* ScriptNavigationScene::InternalFindPathAsync(ScriptNavigationScene* self, TVector3<float>* start, TVector3<float>* end, __NavigationPathOptionsInterop* options)
	{
		TAsyncOp<NavigationPath> tmp__output;
		if(!self->IsNativeObjectValid())
			return {};

		NavigationPathOptions tmpoptions;
		tmpoptions = ScriptNavigationPathOptions::FromInterop(*options);
		tmp__output = static_cast<NavigationScene*>(self->GetNativeObject())->FindPathAsync(*start, *end, tmpoptions);

		MonoObject* __output;
		auto fnConvertCallback = [](const Any& returnValue)
		{
			NavigationPath nativeObject = AnyCast<NavigationPath>(returnValue);
			MonoObject* scriptObject;
			scriptObject = ScriptNavigationPath::Box(ScriptNavigationPath::ToInterop(nativeObject));
			return scriptObject;
		};

;		__output = ScriptAsyncOpBase::Create(tmp__output, fnConvertCallback, ScriptNavigationPath::GetMetaData()->ScriptClass);

		return __output;
	}

	bool ScriptNavigationScene::InternalIsPathValid(ScriptNavigationScene* self, __NavigationPathInterop* path)
	{
		bool tmp__output;
		if(!self->IsNativeObjectValid())
			return {};

		NavigationPath tmppath;
		tmppath = ScriptNavigationPath::FromInterop(*path);
		tmp__output = static_cast<NavigationScene*>(self->GetNativeObject())->IsPathValid(tmppath);

		bool __output;
		__output = tmp__output;

		return __output;
	}

	bool ScriptNavigationScene::InternalFindNearestPoint(ScriptNavigationScene* self, TVector3<float>* position, TVector3<float>* outPoint, NavigationQueryOptions* options)
	{
		bool tmp__output;
		if(!self->IsNativeObjectValid())
			return {};

		tmp__output = static_cast<NavigationScene*>(self->GetNativeObject())->FindNearestPoint(*position, *outPoint, *options);

		bool __output;
		__output = tmp__output;

		return __output;
	}

	bool ScriptNavigationScene::InternalRayCast(ScriptNavigationScene* self, TVector3<float>* start, TVector3<float>* end, __NavigationRayHitInterop* outHit, NavigationQueryOptions* options)
	{
		bool tmp__output;
		if(!self->IsNativeObjectValid())
			return {};

		NavigationRayHit tmpoutHit;
		tmp__output = static_cast<NavigationScene*>(self->GetNativeObject())->RayCast(*start, *end, tmpoutHit, *options);

		bool __output;
		__output = tmp__output;
		__NavigationRayHitInterop interopoutHit;
		interopoutHit = ScriptNavigationRayHit::ToInterop(tmpoutHit);
		MonoUtil::ValueCopy(outHit, &interopoutHit, ScriptNavigationRayHit::GetMetaData()->ScriptClass->GetInternalClass());

		return __output;
	}

}
