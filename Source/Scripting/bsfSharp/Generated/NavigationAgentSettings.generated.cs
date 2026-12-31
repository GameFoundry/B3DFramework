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

	/// <summary>Size and abilities of one kind of agent that uses the navigation.</summary>
	[StructLayout(LayoutKind.Sequential), SerializeObject]
	public partial struct NavigationAgentSettings
	{
		/// <summary>Initializes the struct with default values.</summary>
		public static NavigationAgentSettings Default()
		{
			NavigationAgentSettings value = new NavigationAgentSettings();
			value.Radius = 0.349999994f;
			value.Height = 1.79999995f;
			value.StepHeight = 0.300000012f;
			value.SlopeLimit = new Radian(0.785398185f);

			return value;
		}

		/// <summary>
		/// Distance that the center of the agent keeps from walls and ledges, in meters. Rounded up to a multiple of the cell 
		/// size. Must be at most 127 cells.
		/// </summary>
		public float Radius;
		/// <summary>
		/// Free space the agent needs above the ground, in meters. Rounded up to a multiple of the cell height. Must be at least 
		/// 3 times the cell height, and together with the step height at most 255 times.
		/// </summary>
		public float Height;
		/// <summary>
		/// Height of the largest step the agent can walk up or down, in meters. Rounded down to a multiple of the cell height. 
		/// Must be less than the height of the agent.
		/// </summary>
		public float StepHeight;
		/// <summary>
		/// Steepest slope the agent can walk on. A slope that rises more than the step height over the length of a cell 
		/// can&apos;t be walked on either, even if it&apos;s below the limit. Must be less than 90 degrees.
		/// </summary>
		public Radian SlopeLimit;
	}

	/** @} */
}
