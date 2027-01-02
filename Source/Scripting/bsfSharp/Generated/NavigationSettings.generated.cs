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

	/// <summary>
	/// Settings that navigation is built with. All navigation that is used together must be built with the same settings.
	/// </summary>
	[StructLayout(LayoutKind.Sequential), SerializeObject]
	public partial struct NavigationSettings
	{
		/// <summary>Initializes the struct with default values.</summary>
		public static NavigationSettings Default()
		{
			NavigationSettings value = new NavigationSettings();
			value.Grid = NavigationGridSettings.Default();
			value.Agents = null;

			return value;
		}

		/// <summary>Grid shared by all agents.</summary>
		public NavigationGridSettings Grid;
		/// <summary>Kinds of agents to build navigation for. There must be at least one.</summary>
		public NavigationAgentSettings[] Agents;
	}

	/** @} */
}
