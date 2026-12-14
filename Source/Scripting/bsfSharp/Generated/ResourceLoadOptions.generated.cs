//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace b3d
{
#if IS_B3D
	/// <summary>Options that may be used to customize resource load operation.</summary>
	[StructLayout(LayoutKind.Sequential), SerializeObject]
	public partial struct ResourceLoadOptions
	{
		public ResourceLoadOptions(bool asynchronousLoad = true, bool loadDependencies = true, bool keepInternalReference = true)
		{
			this.AsynchronousLoad = asynchronousLoad;
			this.LoadDependencies = loadDependencies;
			this.KeepInternalReference = keepInternalReference;
		}

		/// <summary>
		/// If true, Load() returns right away and the resource loads in the background. Resources whose type doesn&apos;t allow 
		/// asynchronous loading load synchronously regardless.
		/// </summary>
		public bool AsynchronousLoad;
		/// <summary>If true, every resource the resource depends on is loaded as well, at every level.</summary>
		public bool LoadDependencies;
		/// <summary>
		/// If true, the resource system keeps an internal reference to the resource, so it stays loaded when all handles to it 
		/// are released. Each Load() with this option adds one, which Resources::ReleaseInternalReference() or 
		/// Resources::UnloadAllUnused() releases. Resources loaded as dependencies never get an internal reference, regardless 
		/// of this option: the resources that reference them keep them loaded.
		/// </summary>
		public bool KeepInternalReference;
	}
#endif
}
