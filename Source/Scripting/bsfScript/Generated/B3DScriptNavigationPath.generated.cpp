//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DScriptNavigationPath.generated.h"
#include "B3DMonoMethod.h"
#include "B3DMonoClass.h"
#include "B3DMonoUtil.h"
#include "../../../Engine/Core/Navigation/B3DNavigationQuery.h"
#include "B3DScriptNavigationPathPoint.generated.h"

namespace b3d
{
	ScriptNavigationPath::ScriptNavigationPath()
	{ }

	MonoObject* ScriptNavigationPath::Box(const __NavigationPathInterop& value)
	{
		return MonoUtil::Box(sInteropMetaData.ScriptClass->GetInternalClass(), (void*)&value);
	}

	__NavigationPathInterop ScriptNavigationPath::Unbox(MonoObject* value)
	{
		return *(__NavigationPathInterop*)MonoUtil::Unbox(value);
	}

	NavigationPath ScriptNavigationPath::FromInterop(const __NavigationPathInterop& value)
	{
		NavigationPath output;
		output.Status = value.Status;
		Vector<NavigationPathPoint> vecPoints;
		if(value.Points != nullptr)
		{
			ScriptArray scriptArrayPoints(value.Points);
			vecPoints.resize(scriptArrayPoints.Size());
			for(int elementIndex = 0; elementIndex < (int)scriptArrayPoints.Size(); elementIndex++)
			{
				vecPoints[elementIndex] = ScriptNavigationPathPoint::FromInterop(scriptArrayPoints.Get<__NavigationPathPointInterop>(elementIndex));
			}
		}
		output.Points = vecPoints;
		Vector<uint64_t> vecPolygons;
		if(value.Polygons != nullptr)
		{
			ScriptArray scriptArrayPolygons(value.Polygons);
			vecPolygons.resize(scriptArrayPolygons.Size());
			for(int elementIndex = 0; elementIndex < (int)scriptArrayPolygons.Size(); elementIndex++)
			{
				vecPolygons[elementIndex] = scriptArrayPolygons.Get<uint64_t>(elementIndex);
			}
		}
		output.Polygons = vecPolygons;
		output.GroundId = value.GroundId;

		return output;
	}

	__NavigationPathInterop ScriptNavigationPath::ToInterop(const NavigationPath& value)
	{
		__NavigationPathInterop output;
		output.Status = value.Status;
		int elementCountPoints = (int)value.Points.size();
		MonoArray* vecPoints;
		ScriptArray scriptArrayPoints = ScriptArray::Create<ScriptNavigationPathPoint>(elementCountPoints);
		for(int elementIndex = 0; elementIndex < elementCountPoints; elementIndex++)
		{
			scriptArrayPoints.Set(elementIndex, ScriptNavigationPathPoint::ToInterop(value.Points[elementIndex]));
		}
		vecPoints = scriptArrayPoints.GetInternal();
		output.Points = vecPoints;
		int elementCountPolygons = (int)value.Polygons.size();
		MonoArray* vecPolygons;
		ScriptArray scriptArrayPolygons = ScriptArray::Create<uint64_t>(elementCountPolygons);
		for(int elementIndex = 0; elementIndex < elementCountPolygons; elementIndex++)
		{
			scriptArrayPolygons.Set(elementIndex, value.Polygons[elementIndex]);
		}
		vecPolygons = scriptArrayPolygons.GetInternal();
		output.Polygons = vecPolygons;
		output.GroundId = value.GroundId;

		return output;
	}

}
