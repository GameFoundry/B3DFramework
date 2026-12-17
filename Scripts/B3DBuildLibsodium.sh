#!/bin/sh
# Copyright 2026 Marko Pintera. All rights reserved.

. ./B3DBuildCommon.sh

echo "Builds libsodium from source"
echo ""

# Upstream uses Autotools. Platforms that cross-compile with CMake supply their own project.
if [ -z "$LibsodiumPlatformSource" ]; then
	echo "[Error] Building libsodium is not supported on platform '$Platform'."
	exit 1
fi

LIBSODIUM_VERSION="1.0.22-RELEASE"
LIBSODIUM_REVISION="77e1ce5d6dee871c49ef211222ba18ef0c486bda"
LibsodiumSource="$CurrentDirectory/../Intermediate/DependencySources/libsodium-$LIBSODIUM_VERSION"
LibsodiumOutputFolder="$PlatformDependencyFolder/libsodium"

B3DCheckoutDependency "$LibsodiumSource" "${B3D_LIBSODIUM_SOURCE:-https://github.com/jedisct1/libsodium.git}" \
	"$LIBSODIUM_VERSION" "$LIBSODIUM_REVISION" || exit 1

cd "$LibsodiumSource" || exit 1

cmake -S "$LibsodiumPlatformSource" -B "$DependencyBuildFolder" -G "$CMakeGenerator" \
	-DSODIUM_SOURCE="$LibsodiumSource" -DCMAKE_INSTALL_PREFIX="$LibsodiumOutputFolder" \
	$B3D_EXTRA_CMAKE_ARGS || exit 1

cmake --build "$DependencyBuildFolder" --config Release || exit 1

B3DCleanDependencyFolder "$LibsodiumOutputFolder" || exit 1
cmake --install "$DependencyBuildFolder" --config Release || exit 1

B3DStampDependencyBuild "$LibsodiumOutputFolder"
