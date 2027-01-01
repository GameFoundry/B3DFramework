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

	/// <summary>Options for finding a path.</summary>
	[StructLayout(LayoutKind.Sequential), SerializeObject]
	public partial struct NavigationPathOptions
	{
		/// <summary>Initializes the struct with default values.</summary>
		public static NavigationPathOptions Default()
		{
			NavigationPathOptions value = new NavigationPathOptions();
			value.MaximumNodeCount = 2048;
			value.AgentIndex = 0;
			value.SearchRadius = 1f;
			value.SearchHeight = 2f;

			return value;
		}

		///<summary>
		/// Returns a subset of this struct. This subset usually contains common fields shared with another struct.
		///</summary>
		public NavigationQueryOptions GetBase()
		{
			NavigationQueryOptions value;
			value.AgentIndex = AgentIndex;
			value.SearchRadius = SearchRadius;
			value.SearchHeight = SearchHeight;
			return value;
		}

		///<summary>
		/// Assigns values to a subset of fields of this struct. This subset usually contains common field shared with 
		/// another struct.
		///</summary>
		public void SetBase(NavigationQueryOptions value)
		{
			AgentIndex = value.AgentIndex;
			SearchRadius = value.SearchRadius;
			SearchHeight = value.SearchHeight;
		}

		/// <summary>
		/// Limits how much of the world is searched. Raise it for long paths, or lower it to spend less time and memory when 
		/// there is no path. Clamped to a range of 64 to 65535.
		/// </summary>
		public int MaximumNodeCount;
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
