//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
using System;
using System.Runtime.CompilerServices;

namespace b3d
{
    /** @addtogroup Scene
     *  @{
     */

    /// <summary>
    /// Base class for scene settings defined in script code. They are saved together with the scene, and follow the same
    /// serialization rules as components. Use <see cref="SceneInstance.GetSettings"/> and
    /// <see cref="SceneInstance.SetSettings"/> to access them.
    /// </summary>
    public class ManagedSceneSettings : SceneSettings
    {
        /// <summary>
        /// Creates settings with default values.
        /// </summary>
        protected ManagedSceneSettings()
        {
            Internal_CreateInstance(this);
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void Internal_CreateInstance(ManagedSceneSettings settings);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void Internal_Read(IntPtr sceneInstance, ManagedSceneSettings settings);

        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void Internal_Write(IntPtr sceneInstance, ManagedSceneSettings settings);
    }

    /** @} */
}
