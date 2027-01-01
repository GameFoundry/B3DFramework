//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace b3d
{
	/** @addtogroup Navigation
	 *  @{
	 */

	/// <summary>Hit information from a navigation ray cast.</summary>
	[StructLayout(LayoutKind.Sequential), SerializeObject]
	public partial struct NavigationRayHit
	{
		/// <summary>Initializes the struct with default values.</summary>
		public static NavigationRayHit Default()
		{
			NavigationRayHit value = new NavigationRayHit();
			value.Point = Vector3.Default();
			value.Normal = Vector3.Default();
			value.Distance = 0f;

			return value;
		}

		/// <summary>Last position on the ground before the hit, in world space.</summary>
		public Vector3 Point;
		/// <summary>
		/// Horizontal direction that points away from the edge that was hit. Zero if there is no place to walk close to the 
		/// start.
		/// </summary>
		public Vector3 Normal;
		/// <summary>
		/// Distance to the hit, from the place on the ground that is closest to the start. Zero if there is none.
		/// </summary>
		public float Distance;
	}

	/** @} */
}
