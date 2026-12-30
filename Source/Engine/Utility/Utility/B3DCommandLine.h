//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "FileSystem/B3DPath.h"

namespace b3d
{
	/** @addtogroup System
	 *  @{
	 */

	/**
	 * Provides access to command-line arguments passed to the application. Supports parsing parameters in various
	 * formats: -param, --param, /param, -param=value, --param=value, /param:value.
	 */
	class CommandLine
	{
	public:
		/**
		 * Initialize the command-line from argc/argv (Unix-style).
		 *
		 * @param	argc	Argument count.
		 * @param	argv	Argument values.
		 */
		B3D_EXPORT static void Initialize(int argc, char* argv[]);

		/**
		 * Initialize the command-line from a single string (Windows-style).
		 *
		 * @param	commandLine	The full command-line string including executable path.
		 */
		B3D_EXPORT static void Initialize(const String& commandLine);

		/** Gets the full command-line string (excluding executable path). Arguments that contain spaces are in quotes. */
		static const String& Get() { return sCommandLine; }

		/**
		 * Get the executable path from the command-line.
		 *
		 * @return	The full path to the executable (e.g., "C:\Program Files\MyApp\MyApp.exe").
		 */
		static const Path& GetExecutablePath() { return sExecutablePath; }

		/**
		 * Get the number of arguments (excluding executable).
		 *
		 * @return	The argument count.
		 */
		static u32 GetArgumentCount() { return (u32)sArguments.size(); }

		/**
		 * Get argument at specific index (0-based, excluding executable), without the quotes around it.
		 *
		 * @param	index	The argument index (0-based).
		 * @return			The argument string, or empty string if index is out of bounds.
		 */
		B3D_EXPORT static const String& GetArgument(u32 index);

		/**
		 * Check if a parameter exists on the command-line.
		 * Supports formats: -param, --param, /param (case-insensitive).
		 *
		 * @param	name	The parameter name.
		 * @return			True if the parameter exists, false otherwise.
		 */
		B3D_EXPORT static bool HasParameter(const String& name);

		/**
		 * Get parameter value as string.
		 * Supports formats: -param=value, --param=value, /param:value, -param value.
		 *
		 * @param	name			The parameter name.
		 * @param	defaultValue	The default value if parameter doesn't exist.
		 * @return					The parameter value, or default value if not found.
		 */
		B3D_EXPORT static String GetParameterValue(const String& name, const String& defaultValue = StringUtility::kBlank);

		/**
		 * Get parameter value as integer.
		 *
		 * @param	name			The parameter name.
		 * @param	defaultValue	The default value if parameter doesn't exist or isn't a valid integer.
		 * @return					The parameter value as integer.
		 */
		B3D_EXPORT static i32 GetParameterValueAsInt(const String& name, i32 defaultValue = 0);

		/**
		 * Get parameter value as float.
		 *
		 * @param	name			The parameter name.
		 * @param	defaultValue	The default value if parameter doesn't exist or isn't a valid float.
		 * @return					The parameter value as float.
		 */
		B3D_EXPORT static float GetParameterValueAsFloat(const String& name, float defaultValue = 0.0f);

		/**
		 * Get parameter value as boolean.
		 * Accepts: true/false, 1/0, yes/no, on/off (case-insensitive).
		 * Switches without values return true.
		 *
		 * @param	name			The parameter name.
		 * @param	defaultValue	The default value if parameter doesn't exist.
		 * @return					The parameter value as boolean.
		 */
		B3D_EXPORT static bool GetParameterValueAsBool(const String& name, bool defaultValue = false);

		/**
		 * Get all command-line parameters as a map.
		 * Keys are normalized to lowercase.
		 *
		 * @return	Const reference to the parameters map.
		 */
		static const UnorderedMap<String, String>& GetAllParameters() { return sParameters; }

	private:
		/** Populates sCommandLine, sArguments and sParameters from @p tokens, the arguments without the executable path or quotes around them. */
		static void Parse(const TArray<String>& tokens);

		B3D_EXPORT static Path sExecutablePath;
		B3D_EXPORT static String sCommandLine;
		B3D_EXPORT static TArray<String> sArguments;
		B3D_EXPORT static UnorderedMap<String, String> sParameters;
	};

	/** @} */
}
