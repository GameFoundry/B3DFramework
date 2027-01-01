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

	/// <summary>Result of a search for a path.</summary>
	public enum NavigationPathStatus
	{
		/// <summary>There is no place to walk close to the start or the end. The path is empty.</summary>
		NotFound = 0,
		/// <summary>
		/// The search reached NavigationPathOptions::MaximumNodeCount, so it isn&apos;t known if the end can be reached. The 
		/// path leads to the closest place that was found.
		/// </summary>
		SearchLimitReached = 3,
		/// <summary>The end can&apos;t be reached. The path leads to the closest place that can be.</summary>
		Partial = 2,
		/// <summary>The path leads to the end.</summary>
		Complete = 1
	}

	/** @} */
}
