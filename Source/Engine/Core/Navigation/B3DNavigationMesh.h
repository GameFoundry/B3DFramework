//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Navigation/B3DNavigationSettings.h"
#include "Navigation/B3DNavigationShape.h"
#include "Resources/B3DResource.h"

namespace b3d
{
	/** @addtogroup Navigation
	 *  @{
	 */

	/**
	 * Describes the navigation of a world. The places where agents can walk are stored in chunks, separate from the navigation
	 * mesh, so that they can be built, saved and loaded one by one.
	 *
	 * @see		NavigationChunk
	 */
	class B3D_SCRIPT_EXPORT(DocumentationGroup(Navigation)) NavigationMesh : public Resource
	{
	public:
		/** Returns the settings that all chunks are built with. */
		B3D_SCRIPT_EXPORT(ExportName(Settings), Property(Getter))
		const NavigationSettings& GetSettings() const { return mSettings; }

		/**
		 * Builds chunks of the navigation mesh. A chunk depends only on the shapes in it and right next to it, and not on other
		 * chunks. This means chunks built by separate calls fit together, and that after a change only the chunks close to it need
		 * to be built again.
		 *
		 * Blocks until the chunks are built. Can be called on any thread, including from a scheduler task if the current thread must
		 * not wait.
		 *
		 * @param	shapes	Shapes to build from. Must include all shapes in the chunks, and those around them that are closer than
		 *					NavigationSettings::GetBorderSize(). Shapes further away are ignored, as are mesh shapes whose mesh
		 *					isn't loaded.
		 * @param	chunks	Positions of the chunks to build, each listed once. See NavigationGridSettings::GetChunkAtPosition().
		 * @return			Built chunks in the same order as @p chunks, including those without a place to walk. Empty if the
		 *					settings aren't valid. Tiles that can't be built are left without a place to walk, and an error is logged for
		 *					each.
		 */
		B3D_EXPORT Vector<HNavigationChunk> BuildChunks(TArrayView<const NavigationShape> shapes, TArrayView<const NavigationGridCoordinates> chunks) const;

		/** Creates a navigation mesh without any chunks. The settings aren't checked, see NavigationSettings::Validate(). */
		B3D_SCRIPT_EXPORT(ExtensionConstructorForType(NavigationMesh))
		B3D_EXPORT static HNavigationMesh Create(const NavigationSettings& settings);

		/** @name Internal
		 *  @{
		 */

		NavigationMesh(const NavigationSettings& settings);

		/** Same as Create(), but returns a pointer instead of a resource handle. */
		B3D_EXPORT static TShared<NavigationMesh> CreateShared(const NavigationSettings& settings);

		/** Creates a navigation mesh without initializing it. */
		B3D_EXPORT static TShared<NavigationMesh> CreateEmpty();

		/** @} */

	private:
		NavigationSettings mSettings;

		/************************************************************************/
		/* 								RTTI		                     		*/
		/************************************************************************/
	public:
		friend class NavigationMeshRTTI;
		B3D_EXPORT static RTTIType* GetRttiStatic();
		B3D_EXPORT RTTIType* GetRtti() const override;
	};

	/** @} */
} // namespace b3d
