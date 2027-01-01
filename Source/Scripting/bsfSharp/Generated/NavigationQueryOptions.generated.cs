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

	/// <summary>Options shared by all navigation queries.</summary>
	[StructLayout(LayoutKind.Sequential), SerializeObject]
	public partial struct NavigationQueryOptions
	{
		/// <summary>Initializes the struct with default values.</summary>
		public static NavigationQueryOptions Default()
		{
			NavigationQueryOptions value = new NavigationQueryOptions();
			value.AgentIndex = 0;
			value.SearchRadius = 1f;
			value.SearchHeight = 2f;

			return value;
		}

		/// <summary>Index of the agent to search for, in NavigationSettings::Agents.</summary>
		public int AgentIndex;
		/// <summary>
		/// Positions provided to a query don&apos;t have to be exactly on the ground. This is the largest horizontal distance to 
		/// the closest place where the agent can walk, in meters.
		/// </summary>
		public float SearchRadius;
		/// <summary>
		/// Same as SearchRadius, but for the vertical distance, both up and down. Use less than the height of a floor to never 
		/// find the floor above or below.
		/// </summary>
		public float SearchHeight;
	}

	/** @} */
}
