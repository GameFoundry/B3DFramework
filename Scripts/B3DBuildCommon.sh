#!/bin/sh

CurrentDirectory="$( cd "$( dirname "${BASH_SOURCE[0]}" )" &> /dev/null && pwd )"

# Dependency install root. Normal builds install into the framework's Dependencies folder, but user can override.
PlatformDependencyFolder="${B3D_DEPENDENCY_OUTPUT_ROOT:-$CurrentDirectory/../Dependencies}"

# Target platform selection. Pass `--target <platform>` to cross-compile a dependency for a
# non-host platform; with no flag we build for the host (derived from $OSTYPE). Parsing is
# done without consuming the caller's positional parameters (these scripts are sourced), so
# per-dependency scripts keep their own argv intact.
Platform=""
_expectTarget=0
for _arg in "$@"; do
	if [ "$_expectTarget" -eq 1 ]; then
		Platform="$_arg"
		_expectTarget=0
		continue
	fi
	case "$_arg" in
		--target) _expectTarget=1 ;;
		--target=*) Platform="${_arg#*=}" ;;
	esac
done
Platform="${Platform:-$OSTYPE}"

# Newer versions of Git for Windows report "cygwin" instead of "msys"
if [[ $Platform == "cygwin" ]]; then
	Platform="win32"
fi

# Extra arguments forwarded to every dependency's `cmake` configure step. Empty for the
# built-in host platforms; a platform fragment (sourced below) may set it, e.g. to inject a
# cross-compilation toolchain file. Left intentionally unquoted at the call sites so multiple
# arguments word-split correctly.
B3D_EXTRA_CMAKE_ARGS="${B3D_EXTRA_CMAKE_ARGS:-}"

if [[ $Platform == "win32" || $Platform == "msys" ]]; then
	DefaultCMakeGenerator="Visual Studio 18 2026"
	SharedLibraryExtension=".dll"
	StaticLibraryExtension=".lib"
	ImportLibraryExtension=".lib"
	StaticLibraryPrefix=""
	ExecutableExtension=".exe"
elif [[ $Platform == "darwin"* ]]; then
	DefaultCMakeGenerator="Ninja Multi-Config"
	SharedLibraryExtension=".dylib"
	StaticLibraryExtension=".a"
	ImportLibraryExtension=""
	StaticLibraryPrefix="lib"
	ExecutableExtension=""

	# Make sure dependencies build with the same minimum macOS version as the engine
	export MACOSX_DEPLOYMENT_TARGET="${MACOSX_DEPLOYMENT_TARGET:-26.0}"
elif [[ $Platform == "linux-gnu"* ]]; then
	DefaultCMakeGenerator="Ninja Multi-Config"
	SharedLibraryExtension=".so"
	StaticLibraryExtension=".a"
	ImportLibraryExtension=""
	StaticLibraryPrefix="lib"
	ExecutableExtension=""
else
	# Non-built-in target: defer to a platform fragment that lives next to the platform's
	# overlay. The fragment must set DefaultCMakeGenerator and the *LibraryExtension / prefix
	# variables (and typically B3D_EXTRA_CMAKE_ARGS). Keeping it out-of-tree lets proprietary
	# console targets stay self-contained.
	PlatformBuildFragment="$CurrentDirectory/../Platform/$Platform/Scripts/B3DBuildPlatform.sh"
	if [ ! -f "$PlatformBuildFragment" ]; then
		echo "[Error] Unknown platform '$Platform'. Built-in values: win32, darwin, linux-gnu."
		echo "        For other targets, provide a build fragment at:"
		echo "        $PlatformBuildFragment"
		exit 1
	fi
	. "$PlatformBuildFragment"
fi

# CMake generator used by B3DBuild*.sh scripts. Override by exporting B3D_CMAKE_GENERATOR
# before running a script, e.g. `B3D_CMAKE_GENERATOR="Ninja" ./B3DBuildSnappy.sh`.
CMakeGenerator="${B3D_CMAKE_GENERATOR:-$DefaultCMakeGenerator}"

# Clone a pinned release once. Refuse a different revision instead of resetting an existing checkout.
B3DCheckoutDependency() {
	local source="$1" repository="$2" tag="$3" revision="$4"

	if [ ! -d "$source/.git" ]; then
		git clone --depth 1 --branch "$tag" "$repository" "$source" || return 1
	fi

	if [ "$(git -C "$source" rev-parse HEAD)" != "$revision" ]; then
		echo "[Error] Expected $tag ($revision) in $source."
		return 1
	fi
}

# Wipes a dependency output folder while preserving .reqversion
B3DCleanDependencyFolder() {
	FolderToClean="$1"
	if [ -z "$FolderToClean" ]; then
		echo "[Error] B3DCleanDependencyFolder called without a folder argument."
		return 1
	fi

	if [ ! -d "$FolderToClean" ]; then
		mkdir -p "$FolderToClean"
		return 0
	fi

	ReqVersionFile="$FolderToClean/.reqversion"
	if [ -f "$ReqVersionFile" ]; then
		SavedReqVersionFile=$(mktemp)
		cp "$ReqVersionFile" "$SavedReqVersionFile"
		rm -rf "$FolderToClean"
		mkdir -p "$FolderToClean"
		cp "$SavedReqVersionFile" "$ReqVersionFile"
		rm -f "$SavedReqVersionFile"
	else
		rm -rf "$FolderToClean"
		mkdir -p "$FolderToClean"
	fi
}

# Stamps a freshly built dependency folder so the build system treats it as current: .builtfromsource records the
# version the source tree requires (read from .reqversion), so an automatic package download never overwrites the local
# build and CI knows to publish it. .version is left to the upload script, as it records the published package the folder
# holds. Uploading or downloading a published package clears the stamp again. A folder without .reqversion is
# hand-managed and left alone.
B3DStampDependencyBuild() {
	FolderToStamp="$1"
	if [ -z "$FolderToStamp" ]; then
		echo "[Error] B3DStampDependencyBuild called without a folder argument."
		return 1
	fi

	ReqVersionFile="$FolderToStamp/.reqversion"
	if [ ! -f "$ReqVersionFile" ]; then
		return 0
	fi

	BuiltVersion=$(tr -d '\r\n' < "$ReqVersionFile")
	echo "$BuiltVersion" > "$FolderToStamp/.builtfromsource"
}
