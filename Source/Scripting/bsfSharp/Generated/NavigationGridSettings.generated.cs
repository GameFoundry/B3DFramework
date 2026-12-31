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
	/// Determines how navigation divides the world. The world is split into square chunks, each of which is saved and loaded 
	/// as one. A chunk is split into square tiles, and a tile is the smallest part that can be rebuilt. Within a tile all 
	/// geometry is approximated by square cells.
	/// </summary>
	[StructLayout(LayoutKind.Sequential), SerializeObject]
	public partial struct NavigationGridSettings
	{
		/// <summary>Initializes the struct with default values.</summary>
		public static NavigationGridSettings Default()
		{
			NavigationGridSettings value = new NavigationGridSettings();
			value.CellSize = 0.200000003f;
			value.CellHeight = 0.100000001f;
			value.TileCellCount = 80;
			value.ChunkTileCount = 8;

			return value;
		}

		/// <summary>
		/// Length of a side of a cell, in meters. Smaller cells follow walls and ledges more closely and allow agents through 
		/// narrower gaps, but take longer to build. Must be larger than zero.
		/// </summary>
		public float CellSize;
		/// <summary>
		/// Precision of heights, in meters. The step height and the height of agents are rounded to a multiple of this value. 
		/// Must be larger than zero.
		/// </summary>
		public float CellHeight;
		/// <summary>
		/// Number of cells along each side of a tile. Larger tiles are faster to build per area, but take longer to rebuild 
		/// after a small change. Must be between 8 and 1024.
		/// </summary>
		public int TileCellCount;
		/// <summary>Number of tiles along each side of a chunk. Must be between 1 and 128.</summary>
		public int ChunkTileCount;
	}

	/** @} */
}
