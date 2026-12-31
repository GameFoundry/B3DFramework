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
	/// Describes the navigation of a world. The places where agents can walk are stored in chunks, separate from the 
	/// navigation mesh, so that they can be built, saved and loaded one by one.
	/// </summary>
	[ShowInInspector]
	public partial class NavigationMesh : Resource
	{
		private NavigationMesh(bool __dummy0) { }
		protected NavigationMesh() { }

		/// <summary>
		/// Creates a navigation mesh without any chunks. The settings aren&apos;t checked, see NavigationSettings::Validate().
		/// </summary>
		public NavigationMesh(NavigationSettings settings)
		{
			Internal_Create(this, ref settings);
		}

		/// <summary>Returns a reference wrapper for this resource.</summary>
		public RRef<NavigationMesh> Ref
		{
			get { return Internal_GetRef(mCachedPtr); }
		}

		/// <summary>Returns the settings that all chunks are built with.</summary>
		[NativeWrapper]
		public NavigationSettings Settings
		{
			get
			{
				NavigationSettings temp;
				Internal_GetSettings(mCachedPtr, out temp);
				return temp;
			}
		}

		/// <summary>Returns a reference wrapper for this resource.</summary>
		public static implicit operator RRef<NavigationMesh>(NavigationMesh x)
		{
			if(x != null)
				return Internal_GetRef(x.mCachedPtr);
			else
				return null;
		}

		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern RRef<NavigationMesh> Internal_GetRef(IntPtr thisPtr);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern void Internal_GetSettings(IntPtr thisPtr, out NavigationSettings __output);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern void Internal_Create(NavigationMesh managedInstance, ref NavigationSettings settings);
	}

	/** @} */
}
