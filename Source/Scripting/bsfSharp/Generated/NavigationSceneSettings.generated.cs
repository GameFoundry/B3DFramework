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

	/// <summary>Navigation settings that apply to a whole scene.</summary>
	[ShowInInspector]
	public partial class NavigationSceneSettings : SceneSettings
	{
		private NavigationSceneSettings(bool __dummy0) { }

		/// <summary>Creates settings with a single agent that has default values.</summary>
		public NavigationSceneSettings()
		{
			Internal_NavigationSceneSettings(this);
		}

		/// <summary>
		/// Settings that all navigation of the scene must be built with. Changing them removes the navigation that is in the 
		/// scene, and it must be built again.
		/// </summary>
		[ShowInInspector]
		[NativeWrapper]
		public NavigationSettings BuildSettings
		{
			get
			{
				NavigationSettings temp;
				Internal_GetBuildSettings(mCachedPtr, out temp);
				return temp;
			}
			set { Internal_SetBuildSettings(mCachedPtr, ref value); }
		}

		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern void Internal_NavigationSceneSettings(NavigationSceneSettings managedInstance);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern void Internal_GetBuildSettings(IntPtr thisPtr, out NavigationSettings __output);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern void Internal_SetBuildSettings(IntPtr thisPtr, ref NavigationSettings value);
	}

	/** @} */
}
