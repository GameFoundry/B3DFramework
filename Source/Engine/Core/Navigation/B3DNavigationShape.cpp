//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "Navigation/B3DNavigationShape.h"
#include "ThirdParty/CityHash/city.h"

using namespace b3d;

u64 NavigationShape::GenerateHash() const
{
	// Positions are rounded to a millimeter. The axes also scale the vertices of a mesh, so they need to be more precise.
	constexpr double kPositionPrecision = 1000.0;
	constexpr double kAxisPrecision = 100000.0;

	const auto fnRound = [](float value, double precision) { return (i64)std::llround((double)value * precision); };

	constexpr u32 kValueCount = 1 + 3 + 3 * 3; // Shape, position, axes
	i64 values[kValueCount];
	u32 valueCount = 0;
	values[valueCount++] = (i64)Shape.GenerateHash();

	const Vector3& position = WorldTransform.GetPosition();
	for(u32 axis = 0; axis < 3; axis++)
		values[valueCount++] = fnRound(position[axis], kPositionPrecision);

	const Matrix4 matrix = WorldTransform.GetMatrix();
	for(u32 row = 0; row < 3; row++)
	{
		for(u32 column = 0; column < 3; column++)
			values[valueCount++] = fnRound(matrix[row][column], kAxisPrecision);
	}

	return CityHash64((const char*)values, sizeof(values));
}
