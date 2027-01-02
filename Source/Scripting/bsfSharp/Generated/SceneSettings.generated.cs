//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace b3d
{
	/** @addtogroup Scene
	 *  @{
	 */

	/// <summary>
	/// Base class for settings that apply to a whole scene, and are saved together with it. Derive from it to add settings of 
	/// your own. The derived type must implement RTTI, be copyable, and have a default constructor that sets the default 
	/// values.
	/// </summary>
	[ShowInInspector]
	public partial class SceneSettings : ScriptObject
	{
		private SceneSettings(bool __dummy0) { }
		protected SceneSettings() { }

	}

	/** @} */
}
