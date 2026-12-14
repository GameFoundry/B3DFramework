//************************************ B3D Framework - Copyright 2025 Marko Pintera **************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace b3d
{
	/// <summary>Flags that can be set per-resource package meta-data.</summary>
	public enum PackageResourceFlag
	{
		None = 0,
		/// <summary>
		/// The resource is saved without its bulk data, which its StreamingData hold (see IStreamable). A load gives it the 
		/// StreamingData of its data version, from registered packages.
		/// </summary>
		HasStreamingData = 4,
		/// <summary>Resource entry represents a folder and has no associated resource data.</summary>
		Folder = 1,
		/// <summary>
		/// Resource data is always stored uncompressed, no matter which options the package is saved with. See 
		/// Resource::IsCompressible().
		/// </summary>
		DontCompress = 2
	}
}
