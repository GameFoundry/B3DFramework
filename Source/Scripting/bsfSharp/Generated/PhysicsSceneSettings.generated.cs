//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace b3d
{
	/** @addtogroup Physics
	 *  @{
	 */

	/// <summary>Physics settings that apply to a whole scene.</summary>
	[ShowInInspector]
	public partial class PhysicsSceneSettings : SceneSettings
	{
		private PhysicsSceneSettings(bool __dummy0) { }

		public PhysicsSceneSettings()
		{
			Internal_PhysicsSceneSettings(this);
		}

		/// <summary>Acceleration that gravity applies to all objects in the scene, in meters per second squared.</summary>
		[ShowInInspector]
		[NativeWrapper]
		public Vector3 Gravity
		{
			get
			{
				Vector3 temp;
				Internal_GetGravity(mCachedPtr, out temp);
				return temp;
			}
			set { Internal_SetGravity(mCachedPtr, ref value); }
		}

		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern void Internal_PhysicsSceneSettings(PhysicsSceneSettings managedInstance);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern void Internal_GetGravity(IntPtr thisPtr, out Vector3 __output);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern void Internal_SetGravity(IntPtr thisPtr, ref Vector3 value);
	}

	/** @} */
}
