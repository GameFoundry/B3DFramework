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
	/// Navigation of a scene, used for finding out where agents can walk. Agents can only walk in the chunks that were added 
	/// to it.
	///
	/// Queries can be called from any thread, also while chunks are being added or removed. The exception is the call to 
	/// SetNavigationMesh(), during which no other method can be called. Each query sees a tile either before or after it 
	/// changed, but a query that runs during a change can see only some of the changed tiles.
	/// </summary>
	[ShowInInspector]
	public partial class NavigationScene : ScriptObject
	{
		private NavigationScene(bool __dummy0) { }
		protected NavigationScene() { }

		/// <summary>
		/// Sets the navigation mesh whose chunks are used in the scene. Removes all chunks, and paths found before the call are 
		/// no longer valid. Without a navigation mesh there is no place to walk.
		/// </summary>
		/// <param name="mesh">
		/// Navigation mesh to use, or null for none. Must be loaded and have valid settings, see NavigationSettings::Validate().
		/// </param>
		[ShowInInspector]
		[NativeWrapper]
		public RRef<NavigationMesh> NavigationMesh
		{
			get { return Internal_GetNavigationMesh(mCachedPtr); }
			set { Internal_SetNavigationMesh(mCachedPtr, value); }
		}

		/// <summary>
		/// Finds the shortest path between two positions. Blocks until the search is done. See FindPathAsync() for long paths.
		/// </summary>
		/// <param name="start">World space position to start from.</param>
		/// <param name="end">World space position to walk to.</param>
		/// <param name="outPath">
		/// Path that was found. If there is no path to the end it leads as close to it as possible, see NavigationPath::Status. 
		/// Provide the same object to multiple calls to avoid allocating its memory each time.
		/// </param>
		/// <param name="options">Determines which agent the path is for, and how much time to spend on the search.</param>
		/// <returns>True if the path leads to the end.</returns>
		public bool FindPath(Vector3 start, Vector3 end, out NavigationPath outPath, NavigationPathOptions options)
		{
			return Internal_FindPath(mCachedPtr, ref start, ref end, out outPath, ref options);
		}

		/// <summary>
		/// Same as FindPath(), except that the search is done by a worker thread. The path is returned when the operation 
		/// completes.
		/// </summary>
		public AsyncOp<NavigationPath> FindPathAsync(Vector3 start, Vector3 end, NavigationPathOptions options)
		{
			return Internal_FindPathAsync(mCachedPtr, ref start, ref end, ref options);
		}

		/// <summary>
		/// Checks if the ground below a path is still the same as when the path was found. If not, there might be something in 
		/// the way.
		/// </summary>
		/// <param name="path">Path found in this scene.</param>
		/// <returns>
		/// False if the ground was changed or removed, or if the path is empty. New shortcuts next to the path have no effect.
		/// </returns>
		public bool IsPathValid(NavigationPath path)
		{
			return Internal_IsPathValid(mCachedPtr, ref path);
		}

		/// <summary>
		/// Finds the closest position on which an agent can stand. Ground directly below or above the position is preferred over 
		/// closer ground next to it, if an agent could step up to it.
		/// </summary>
		/// <param name="position">World space position to search around.</param>
		/// <param name="outPoint">Closest position on the ground, in world space. Only valid if the method returns true.</param>
		/// <param name="options">Determines which agent to search for, and how far from the position.</param>
		/// <returns>True if there is a position within the search distance.</returns>
		public bool FindNearestPoint(Vector3 position, out Vector3 outPoint, NavigationQueryOptions options)
		{
			return Internal_FindNearestPoint(mCachedPtr, ref position, out outPoint, ref options);
		}

		/// <summary>
		/// Checks if something is in the way of an agent that walks in a straight line. The line follows the ground, so the 
		/// height of the end is ignored. Much faster than finding a path.
		/// </summary>
		/// <param name="start">World space position to start from.</param>
		/// <param name="end">World space position to walk to.</param>
		/// <param name="outHit">Information about the hit. Only valid if the method returns true.</param>
		/// <param name="options">Determines which agent to check for.</param>
		/// <returns>
		/// True if the agent can&apos;t get to the end, because of an obstacle, a ledge, or as there is no place to walk close 
		/// to the start.
		/// </returns>
		public bool RayCast(Vector3 start, Vector3 end, out NavigationRayHit outHit, NavigationQueryOptions options)
		{
			return Internal_RayCast(mCachedPtr, ref start, ref end, out outHit, ref options);
		}

		/// <summary>
		/// Finds the shortest path between two positions. Blocks until the search is done. See FindPathAsync() for long paths.
		/// </summary>
		/// <param name="start">World space position to start from.</param>
		/// <param name="end">World space position to walk to.</param>
		/// <param name="outPath">
		/// Path that was found. If there is no path to the end it leads as close to it as possible, see NavigationPath::Status. 
		/// Provide the same object to multiple calls to avoid allocating its memory each time.
		/// </param>
		/// <returns>True if the path leads to the end.</returns>
		public bool FindPath(Vector3 start, Vector3 end, out NavigationPath outPath)
		{
			NavigationPathOptions options = NavigationPathOptions.Default();
			return Internal_FindPath(mCachedPtr, ref start, ref end, out outPath, ref options);
		}

		/// <summary>
		/// Same as FindPath(), except that the search is done by a worker thread. The path is returned when the operation 
		/// completes.
		/// </summary>
		public AsyncOp<NavigationPath> FindPathAsync(Vector3 start, Vector3 end)
		{
			NavigationPathOptions options = NavigationPathOptions.Default();
			return Internal_FindPathAsync(mCachedPtr, ref start, ref end, ref options);
		}

		/// <summary>
		/// Finds the closest position on which an agent can stand. Ground directly below or above the position is preferred over 
		/// closer ground next to it, if an agent could step up to it.
		/// </summary>
		/// <param name="position">World space position to search around.</param>
		/// <param name="outPoint">Closest position on the ground, in world space. Only valid if the method returns true.</param>
		/// <returns>True if there is a position within the search distance.</returns>
		public bool FindNearestPoint(Vector3 position, out Vector3 outPoint)
		{
			NavigationQueryOptions options = NavigationQueryOptions.Default();
			return Internal_FindNearestPoint(mCachedPtr, ref position, out outPoint, ref options);
		}

		/// <summary>
		/// Checks if something is in the way of an agent that walks in a straight line. The line follows the ground, so the 
		/// height of the end is ignored. Much faster than finding a path.
		/// </summary>
		/// <param name="start">World space position to start from.</param>
		/// <param name="end">World space position to walk to.</param>
		/// <param name="outHit">Information about the hit. Only valid if the method returns true.</param>
		/// <returns>
		/// True if the agent can&apos;t get to the end, because of an obstacle, a ledge, or as there is no place to walk close 
		/// to the start.
		/// </returns>
		public bool RayCast(Vector3 start, Vector3 end, out NavigationRayHit outHit)
		{
			NavigationQueryOptions options = NavigationQueryOptions.Default();
			return Internal_RayCast(mCachedPtr, ref start, ref end, out outHit, ref options);
		}

		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern void Internal_SetNavigationMesh(IntPtr thisPtr, RRef<NavigationMesh> mesh);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern RRef<NavigationMesh> Internal_GetNavigationMesh(IntPtr thisPtr);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern bool Internal_FindPath(IntPtr thisPtr, ref Vector3 start, ref Vector3 end, out NavigationPath outPath, ref NavigationPathOptions options);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern AsyncOp<NavigationPath> Internal_FindPathAsync(IntPtr thisPtr, ref Vector3 start, ref Vector3 end, ref NavigationPathOptions options);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern bool Internal_IsPathValid(IntPtr thisPtr, ref NavigationPath path);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern bool Internal_FindNearestPoint(IntPtr thisPtr, ref Vector3 position, out Vector3 outPoint, ref NavigationQueryOptions options);
		[MethodImpl(MethodImplOptions.InternalCall)]
		private static extern bool Internal_RayCast(IntPtr thisPtr, ref Vector3 start, ref Vector3 end, out NavigationRayHit outHit, ref NavigationQueryOptions options);
	}

	/** @} */
}
