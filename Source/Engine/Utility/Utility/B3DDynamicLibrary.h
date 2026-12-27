//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DUtilityPrerequisites.h"

namespace b3d
{
	/** @addtogroup System
	 *  @{
	 */

	/** Class that holds data about a dynamic library. */
	class DynamicLibrary final
	{
	public:
		/** Platform-specific file extension for a dynamic library (e.g. "dll"). */
		static constexpr const char* kExtension = B3D_DYNLIB_EXTENSION;

		/** Platform-specific name prefix for a dynamic library (e.g. "lib" on Unix), or null if none. */
		static constexpr const char* kPrefix = B3D_DYNLIB_PREFIX;

		/** Builds the platform-specific file name of a dynamic library from its base name (e.g. "Foo" -> "libFoo.dylib"). */
		B3D_EXPORT static String GetFileName(const StringView& baseName);

		/**
		 * Normalizes a dynamic library file name, prepending the platform prefix and appending the extension only when
		 * they are not already present. Idempotent: both "Foo" and "libFoo.dylib" yield "libFoo.dylib".
		 */
		B3D_EXPORT static String EnsureFileName(const StringView& name);

		/** Constructs the dynamic library object and loads the library with the specified name. */
		B3D_EXPORT DynamicLibrary(String name);
		B3D_EXPORT ~DynamicLibrary();

		/** Loads the library. Does nothing if library is already loaded. */
		B3D_EXPORT void Load();

		/** Unloads the library. Does nothing if library is not loaded. */
		B3D_EXPORT void Unload();

		/** Get the name of the library. */
		const String& GetName() const { return mName; }

		/** Checks if the library has been successfully loaded. Load failures are reported through the error log. */
		bool IsLoaded() const { return mHandle != nullptr; }

		/**
		 * Returns the address of the given symbol from the loaded library.
		 *
		 * @param name		The name of the symbol to search for.
		 * @return			If the function succeeds, the returned value is a handle to the symbol. Otherwise null.
		 */
		B3D_EXPORT void* GetSymbol(const char* name) const;

	protected:
		friend class DynamicLibraryManager;

		/** Gets the last loading error. */
		B3D_EXPORT String DynlibError();

	protected:
		const String mName;
		void* mHandle = nullptr;
	};

	/** @} */
} // namespace b3d
