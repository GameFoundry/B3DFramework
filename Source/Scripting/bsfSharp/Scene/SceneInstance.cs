//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
using System;

namespace b3d
{
    /** @addtogroup Scene
     *  @{
     */

    public partial class SceneInstance
    {
        /// <summary>
        /// Returns settings of a specific type that apply to the whole scene. They have default values if they were never set.
        /// Each call creates a copy, so avoid calling this every frame. Use <see cref="OnSettingsChanged"/> to find out when to
        /// retrieve them again.
        /// </summary>
        /// <typeparam name="T">Type of the settings.</typeparam>
        /// <returns>Copy of the settings. Changes to it have no effect until it is provided to <see cref="SetSettings"/>.</returns>
        public T GetSettings<T>() where T : SceneSettings, new()
        {
            T settings = new T();
            if (settings is ManagedSceneSettings managedSettings)
            {
                ManagedSceneSettings.Internal_Read(mCachedPtr, managedSettings);
                return settings;
            }

            return (T)Internal_GetSettings(mCachedPtr, settings) ?? settings;
        }

        /// <summary>
        /// Changes settings that apply to the whole scene. Replaces existing settings of the same type.
        /// </summary>
        /// <param name="settings">Settings to copy to the scene.</param>
        public void SetSettings(SceneSettings settings)
        {
            if (settings == null)
                throw new ArgumentNullException(nameof(settings));

            if (settings is ManagedSceneSettings managedSettings)
                ManagedSceneSettings.Internal_Write(mCachedPtr, managedSettings);
            else
                Internal_SetSettings(mCachedPtr, settings);
        }
    }

    /** @} */
}
