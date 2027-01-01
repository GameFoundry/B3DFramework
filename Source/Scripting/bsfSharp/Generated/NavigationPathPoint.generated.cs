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

	/// <summary>Point on a navigation path.</summary>
	[StructLayout(LayoutKind.Sequential), SerializeObject]
	public partial struct NavigationPathPoint
	{
		/// <summary>Initializes the struct with default values.</summary>
		public static NavigationPathPoint Default()
		{
			NavigationPathPoint value = new NavigationPathPoint();
			value.Position = Vector3.Default();

			return value;
		}

		public NavigationPathPoint(Vector3 position)
		{
			this.Position = position;
		}

		/// <summary>World space position on the ground.</summary>
		public Vector3 Position;
	}

	/** @} */
}
