#!/bin/sh

. ./B3DBuildCommon.sh

echo "Builds GameNetworkingSockets from source"
echo ""

# Check prerequisites
if ! command -v cmake &> /dev/null; then
	echo "[Error] CMake is not installed. Please install CMake 4.2 or later."
	exit 1
fi

# Both native and cross builds use the same release. Keep its checkout separate from older builds.
GNS_VERSION="v1.6.1"
GNS_REVISION="d534c19aa760df3fb75fd20db13ba1932b8a5463"
GNS_SOURCE="$CurrentDirectory/../Intermediate/DependencySources/GameNetworkingSockets-$GNS_VERSION"

B3DCheckoutDependency "$GNS_SOURCE" "${B3D_GNS_SOURCE:-https://github.com/ValveSoftware/GameNetworkingSockets.git}" \
	"$GNS_VERSION" "$GNS_REVISION" || exit 1

# Keep the desktop checkout clean. A changed overlay patch gets a fresh copy of the same revision.
if [ -n "$GameNetworkingSocketsPlatformPatch" ]; then
	PatchHash=$(git hash-object "$GameNetworkingSocketsPlatformPatch") || exit 1
	PatchedSource="$CurrentDirectory/../Intermediate/DependencySources/GNS-$GNS_VERSION-$Platform-${PatchHash:0:12}"

	B3DCheckoutDependency "$PatchedSource" "$GNS_SOURCE" "$GNS_VERSION" "$GNS_REVISION" || exit 1

	if [ ! -f "$PatchedSource/.patched" ]; then
		git -C "$PatchedSource" apply "$GameNetworkingSocketsPlatformPatch" || exit 1
		touch "$PatchedSource/.patched" || exit 1
	fi

	GNS_SOURCE="$PatchedSource"
fi

# Check dependencies before configuring the transport.
ProtobufDependencyFolder="$PlatformDependencyFolder/Protobuf"

if [ -n "$GameNetworkingSocketsPlatformSource" ]; then
	# Standalone cross builds also work before the platform dependency batch has run.
	if [ ! -f "$ProtobufDependencyFolder/lib/${StaticLibraryPrefix}protobuf-lite${StaticLibraryExtension}" ] ||
		[ ! -x "$ProtobufDependencyFolder/bin/Release/protoc.exe" ]; then
		./B3DBuildProtobuf.sh --target "$Platform" || exit 1
	fi

	LibsodiumDependencyFolder="$PlatformDependencyFolder/libsodium"
	if [ ! -f "$LibsodiumDependencyFolder/lib/${StaticLibraryPrefix}sodium${StaticLibraryExtension}" ]; then
		./B3DBuildLibsodium.sh --target "$Platform" || exit 1
	fi
elif [ ! -d "$ProtobufDependencyFolder/include" ]; then
	echo "GameNetworkingSockets requires Protobuf. Build it now? (y/n)"
	read -r buildProtobuf

	if [[ "$buildProtobuf" != "y" && "$buildProtobuf" != "Y" ]]; then
		echo "[Error] Please build Protobuf first using ./B3DBuildProtobuf.sh"
		exit 1
	fi

	./B3DBuildProtobuf.sh || exit 1
fi

# Check for OpenSSL dependency
# GameNetworkingSockets requires OpenSSL. We check if OPENSSL_ROOT_DIR is set
# or if OpenSSL can be found in standard locations.

if [[ "$Platform" == "win32" || "$Platform" == "msys" ]]; then
	# On Windows, check if OPENSSL_ROOT_DIR is set or provide installation instructions
	if [ -z "$OPENSSL_ROOT_DIR" ]; then
		echo ""
		echo "======================================================================"
		echo "OpenSSL Required"
		echo "======================================================================"
		echo ""
		echo "GameNetworkingSockets requires OpenSSL to be installed."
		echo ""
		echo "To install OpenSSL on Windows:"
		echo "  1. Download the OpenSSL installer from:"
		echo "     https://slproweb.com/products/Win32OpenSSL.html"
		echo ""
		echo "  2. Choose the installer WITHOUT the 'Light' suffix"
		echo "     (e.g., 'Win64 OpenSSL v3.x.x' NOT 'Win64 OpenSSL v3.x.x Light')"
		echo ""
		echo "  3. Install to a location like: C:\\OpenSSL-Win64"
		echo ""
		echo "  4. Set the OPENSSL_ROOT_DIR environment variable:"
		echo "     set OPENSSL_ROOT_DIR=C:\\OpenSSL-Win64"
		echo ""
		echo "  5. Re-run this script"
		echo ""
		echo "Alternatively, you can install OpenSSL via vcpkg or build from source."
		echo ""
		echo "Do you want to continue anyway? CMake might find OpenSSL automatically. (y/n)"
		read -r continueAnyway

		if [[ "$continueAnyway" != "y" && "$continueAnyway" != "Y" ]]; then
			exit 1
		fi
	else
		echo "Using OpenSSL from: $OPENSSL_ROOT_DIR"
	fi
fi

GNSOutputFolder="$PlatformDependencyFolder/GameNetworkingSockets"
BuildFolder="$GNS_SOURCE/${B3D_DEPENDENCY_BUILD_FOLDER:-build}"

# Keep each path in a separate argument, including paths that contain spaces.
set -- -DProtobuf_USE_STATIC_LIBS=ON
if [ -n "$GameNetworkingSocketsPlatformSource" ]; then
	BuildFolder="$CurrentDirectory/../Intermediate/GNS-$Platform/$DependencyBuildFolder"
	set -- "$@" "-DGNS_SOURCE=$GNS_SOURCE" "-DProtobuf_ROOT=$ProtobufDependencyFolder" "-Dlibsodium_ROOT=$LibsodiumDependencyFolder"
else
	set -- "$@" "-DProtobuf_INCLUDE_DIR=$ProtobufDependencyFolder/include"

	if [ -n "$OPENSSL_ROOT_DIR" ]; then
		set -- "$@" "-DOPENSSL_ROOT_DIR=$OPENSSL_ROOT_DIR"
	fi

	if [[ "$Platform" == "win32" || "$Platform" == "msys" ]]; then
		set -- "$@" "-DProtobuf_LIBRARY_RELEASE=$ProtobufDependencyFolder/lib/Release/libprotobuf.lib"
		set -- "$@" "-DProtobuf_LIBRARY_DEBUG=$ProtobufDependencyFolder/lib/Debug/libprotobufd.lib"
		set -- "$@" "-DProtobuf_PROTOC_EXECUTABLE=$ProtobufDependencyFolder/bin/Release/protoc.exe"
	else
		set -- "$@" "-DProtobuf_LIBRARY=$ProtobufDependencyFolder/lib/${StaticLibraryPrefix}protobuf${StaticLibraryExtension}"
		set -- "$@" "-DProtobuf_PROTOC_EXECUTABLE=$ProtobufDependencyFolder/bin/protoc"
	fi
fi

cmake -S "${GameNetworkingSocketsPlatformSource:-$GNS_SOURCE}" -B "$BuildFolder" -G "$CMakeGenerator" \
	-DCMAKE_INSTALL_PREFIX="$GNSOutputFolder" \
	-DBUILD_TESTS=OFF -DBUILD_EXAMPLES=OFF -DUSE_STEAMWEBRTC=OFF \
	$GameNetworkingSocketsPlatformArgs $B3D_EXTRA_CMAKE_ARGS "$@" || exit 1

cmake --build "$BuildFolder" --config Release || exit 1

if [[ "$Platform" == "win32" || "$Platform" == "msys" ]]; then
	cmake --build "$BuildFolder" --config Debug || exit 1
fi

B3DCleanDependencyFolder "$GNSOutputFolder" || exit 1
cd "$BuildFolder" || exit 1

if [ -n "$GameNetworkingSocketsPlatformSource" ]; then
	cmake --install . --config Release || exit 1
elif [[ "$Platform" == "win32" || "$Platform" == "msys" ]]; then
	mkdir -p "$GNSOutputFolder/lib/Release" "$GNSOutputFolder/lib/Debug" "$GNSOutputFolder/bin/Release" "$GNSOutputFolder/bin/Debug" || exit 1

	# Copy Release binaries
	echo "Copying Release binaries..."
	cp -p bin/Release/GameNetworkingSockets${SharedLibraryExtension} "$GNSOutputFolder/bin/Release/" || exit 1
	cp -p src/Release/GameNetworkingSockets_s${StaticLibraryExtension} "$GNSOutputFolder/lib/Release/" || exit 1
	cp -p src/Release/GameNetworkingSockets${ImportLibraryExtension} "$GNSOutputFolder/lib/Release/" || exit 1

	# Copy Debug binaries
	echo "Copying Debug binaries..."
	cp -p bin/Debug/GameNetworkingSockets${SharedLibraryExtension} "$GNSOutputFolder/bin/Debug/" || exit 1
	cp -p src/Debug/GameNetworkingSockets_s${StaticLibraryExtension} "$GNSOutputFolder/lib/Debug/" || exit 1
	cp -p src/Debug/GameNetworkingSockets${ImportLibraryExtension} "$GNSOutputFolder/lib/Debug/" || exit 1
	cp -p bin/Debug/GameNetworkingSockets.pdb "$GNSOutputFolder/bin/Debug/" 2>/dev/null || true
	cp -p src/Debug/GameNetworkingSockets_s.pdb "$GNSOutputFolder/lib/Debug/" 2>/dev/null || true
else
	mkdir -p "$GNSOutputFolder/lib" "$GNSOutputFolder/bin" || exit 1

	# Copy Release binaries
	echo "Copying Release binaries..."
	cp -p bin/Release/${StaticLibraryPrefix}GameNetworkingSockets${SharedLibraryExtension}* "$GNSOutputFolder/bin/" || exit 1
	cp -p src/Release/${StaticLibraryPrefix}GameNetworkingSockets_s${StaticLibraryExtension} "$GNSOutputFolder/lib/" || exit 1
fi

if [ -z "$GameNetworkingSocketsPlatformSource" ]; then
	mkdir -p "$GNSOutputFolder/include" || exit 1
	cp -a "$GNS_SOURCE/include/steam" "$GNSOutputFolder/include/" || exit 1
fi

B3DStampDependencyBuild "$GNSOutputFolder"

echo ""
echo "======================================================================"
echo "Build complete!"
echo "======================================================================"
echo ""
echo "GameNetworkingSockets has been built and installed to:"
echo "  $GNSOutputFolder"
echo ""
echo "Dependencies used:"
echo "  Protobuf: $ProtobufDependencyFolder"
if [ -n "$LibsodiumDependencyFolder" ]; then
	echo "  libsodium: $LibsodiumDependencyFolder"
elif [ -n "$OPENSSL_ROOT_DIR" ]; then
	echo "  OpenSSL: $OPENSSL_ROOT_DIR"
fi
echo ""
