#!/bin/sh
# Copyright 2025-2026 Marko Pintera. All rights reserved.

. ./B3DBuildCommon.sh

echo "Builds Recast and Detour from source"
echo ""

RECAST_NAVIGATION_VERSION="v1.6.0"
RECAST_NAVIGATION_REVISION="6dc1667f580357e8a2154c28b7867bea7e8ad3a7"
SourceFolder="$CurrentDirectory/../Intermediate/DependencySources/recastnavigation-$RECAST_NAVIGATION_VERSION"

B3DCheckoutDependency "$SourceFolder" https://github.com/recastnavigation/recastnavigation.git \
	"$RECAST_NAVIGATION_VERSION" "$RECAST_NAVIGATION_REVISION" || exit 1

cd "$SourceFolder" || exit 1

# Apply patch. Recast's fastest way of splitting an area into regions reserves memory for one region per cell along the side of
# a tile. A row of cells can have more than that, as those of all floors count, in which case it writes past the end of the
# memory. The patch reserves enough memory, and reports an error if there are too many regions.
RecastPatch="$CurrentDirectory/Patches/RecastNavigation.patch"
if git apply --reverse --check "$RecastPatch" 2>/dev/null; then
	echo "Recast patch is already applied."
else
	echo "Applying Recast patch..."
	git apply "$RecastPatch" || exit 1
fi

# Setup output folders
OutputFolder="$PlatformDependencyFolder/RecastNavigation"
B3DCleanDependencyFolder "$OutputFolder"

# Each platform needs its own CMake cache
BuildFolder="${DependencyBuildFolder:-${B3D_DEPENDENCY_BUILD_FOLDER:-build}}"

# 64-bit polygon references are needed for large worlds, as 32 bits limit the number of tiles and polygons per tile.
# FindRecastNavigation.cmake sets the matching define for the code that uses the library.
#
# POLICY_VERSION_MINIMUM is needed because Recast's cmake_minimum_required is older than CMake 4.x allows.
cmake -S . -B "$BuildFolder" -G "$CMakeGenerator" \
	-DCMAKE_INSTALL_PREFIX="$OutputFolder" \
	-DCMAKE_INSTALL_LIBDIR=lib \
	-DCMAKE_POSITION_INDEPENDENT_CODE=ON \
	-DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
	-DBUILD_SHARED_LIBS=OFF \
	-DRECASTNAVIGATION_DT_POLYREF64=ON \
	-DRECASTNAVIGATION_DEMO=OFF \
	-DRECASTNAVIGATION_TESTS=OFF \
	-DRECASTNAVIGATION_EXAMPLES=OFF \
	$B3D_EXTRA_CMAKE_ARGS || exit 1

# Build and install only the libraries the engine uses. Debug libraries have a "-d" suffix.
for Configuration in Release Debug; do
	cmake --build "$BuildFolder" --config $Configuration --target Recast Detour || exit 1
	cmake --install "$BuildFolder/Recast" --config $Configuration || exit 1
	cmake --install "$BuildFolder/Detour" --config $Configuration || exit 1
done

# License file for redistribution
cp -p License.txt "$OutputFolder/License.txt" || exit 1

B3DStampDependencyBuild "$OutputFolder"

echo ""
echo "======================================================================"
echo "Build complete!"
echo "======================================================================"
echo ""
echo "Recast and Detour have been built and installed to:"
echo "  $OutputFolder"
echo ""
