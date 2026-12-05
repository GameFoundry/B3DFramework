//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace b3d
{
	/** @addtogroup GUI
	 *  @{
	 */

	/// <summary>
	/// Represents a GUI element that can be rendered (i.e. has a visual representation). Renderable element can have a 
	/// particular style, and provides one or multiple render elements to be drawn.
	/// </summary>
	[ShowInInspector]
	public partial class GUIRenderable : GUIElement
	{
		private GUIRenderable(bool __dummy0) { }
		protected GUIRenderable() { }

		/// <summary>
		/// Replaces all style classes of the element with a single new one. An empty string clears all classes.
		/// </summary>
		[ShowInInspector]
		[NativeWrapper]
		public string StyleSheetClass
		{
			get { return Internal_GetStyleSheetClass(mCachedPtr); }
			set { Internal_SetStyleSheetClass(mCachedPtr, value); }
		}

		/// <summary>Returns the set of states the GUI element is currently in.</summary>
		[NativeWrapper]
		public GUIElementState StateFlags
		{
			get { return Internal_GetStateFlags(mCachedPtr); }
		}

		/// <summary>Sets the tint of the GUI element.</summary>
		[ShowInInspector]
		[NativeWrapper]
		public Color Tint
		{
			get
			{
				Color temp;
				Internal_GetTint(mCachedPtr, out temp);
				return temp;
			}
			set { Internal_SetTint(mCachedPtr, ref value); }
		}

		/// <summary>Checks if the element carries the provided style class.</summary>
		public bool HasStyleClass(string styleClass)
		{
			return Internal_HasStyleClass(mCachedPtr, styleClass);
		}

		/// <summary>Adds a style class to the element, restyling it. Does nothing if the class is already present.</summary>
		public void AddStyleClass(string styleClass)
		{
			Internal_AddStyleClass(mCachedPtr, styleClass);
		}

		/// <summary>Removes a style class from the element, restyling it. Does nothing if the class is not present.</summary>
		public void RemoveStyleClass(string styleClass)
		{
			Internal_RemoveStyleClass(mCachedPtr, styleClass);
		}

		/// <summary>Adds or removes a style class depending on <paramref name="enabled"/>.</summary>
		public void ToggleStyleClass(string styleClass, bool enabled)
		{
			Internal_ToggleStyleClass(mCachedPtr, styleClass, enabled);
		}

		/// <summary>Removes all style classes from the element.</summary>
		public void ClearStyleClasses()
		{
			Internal_ClearStyleClasses(mCachedPtr);
		}

		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern string Internal_GetStyleSheetClass(IntPtr thisPtr);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern void Internal_SetStyleSheetClass(IntPtr thisPtr, string styleClass);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern bool Internal_HasStyleClass(IntPtr thisPtr, string styleClass);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern void Internal_AddStyleClass(IntPtr thisPtr, string styleClass);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern void Internal_RemoveStyleClass(IntPtr thisPtr, string styleClass);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern void Internal_ToggleStyleClass(IntPtr thisPtr, string styleClass, bool enabled);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern void Internal_ClearStyleClasses(IntPtr thisPtr);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern GUIElementState Internal_GetStateFlags(IntPtr thisPtr);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern void Internal_SetTint(IntPtr thisPtr, ref Color color);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern void Internal_GetTint(IntPtr thisPtr, out Color __output);
	}

	/** @} */
}
