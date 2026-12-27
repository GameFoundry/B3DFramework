//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Renderer/B3DGpuUniformBuffer.h"

namespace b3d
{
	/** @addtogroup 2D-Internal
	 *  @{
	 */

	namespace render
	{
		B3D_UNIFORM_BUFFER_BEGIN(GUISpriteUniformBufferDefinition)
			B3D_UNIFORM_BUFFER_MEMBER(Matrix4, gWorldTransform)
			B3D_UNIFORM_BUFFER_MEMBER(float, gInvViewportWidth)
			B3D_UNIFORM_BUFFER_MEMBER(float, gInvViewportHeight)
			B3D_UNIFORM_BUFFER_MEMBER(Vector2I, gViewportOffset)
			B3D_UNIFORM_BUFFER_MEMBER(Color, gTint)
			B3D_UNIFORM_BUFFER_MEMBER(Vector4, gUVSizeOffset)
			B3D_UNIFORM_BUFFER_MEMBER(float, gViewportYFlip)
			B3D_UNIFORM_BUFFER_MEMBER(u32, gClipRegionCount)
			B3D_UNIFORM_BUFFER_MEMBER(u32, gUseQuadClipping)
			B3D_UNIFORM_BUFFER_MEMBER(Vector4, gTextCoverageParams)
			B3D_UNIFORM_BUFFER_MEMBER(Vector2, gTextCoverageBlend)
		B3D_UNIFORM_BUFFER_END

		extern GUISpriteUniformBufferDefinition gGUISpriteUniformBufferDefinition;
	} // namespace render

	/** @} */
} // namespace b3d
