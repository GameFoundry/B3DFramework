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

	/// <summary>Path between two positions, on which an agent can walk.</summary>
	[StructLayout(LayoutKind.Sequential), SerializeObject]
	public partial struct NavigationPath
	{
		/// <summary>Initializes the struct with default values.</summary>
		public static NavigationPath Default()
		{
			NavigationPath value = new NavigationPath();
			value.Status = NavigationPathStatus.NotFound;
			value.Points = null;
			value.Polygons = null;
			value.GroundId = 0;

			return value;
		}

		/// <summary>Determines if the path leads to the end.</summary>
		public NavigationPathStatus Status;
		/// <summary>
		/// Points to walk through, including the first and the last one. The agent can walk in a straight line from one to the 
		/// next. The ground between them can be higher or lower than the line, such as when walking over a hill.
		/// </summary>
		public NavigationPathPoint[] Points;
		/// <summary>Identifies the parts of the ground the path goes over. Used by NavigationScene::IsPathValid().</summary>
		public ulong[] Polygons;
		/// <summary>Identifies the scene and the agent the path was found for. Used by NavigationScene::IsPathValid().</summary>
		public ulong GroundId;
	}

	/** @} */
}
