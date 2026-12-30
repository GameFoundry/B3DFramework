# Find RecastNavigation dependency
#
# This module defines
#  RecastNavigation_INCLUDE_DIRS
#  RecastNavigation_LIBRARIES
#  RecastNavigation_FOUND

B3DStartFindPackage(RecastNavigation)

B3DGetBundledDependencyFolder(RecastNavigation RecastNavigation_BUNDLED_INSTALL_DIR)
if(B3D_USE_BUNDLED_LIBRARIES OR NOT RecastNavigation_INSTALL_DIR)
	set(RecastNavigation_INSTALL_DIR ${RecastNavigation_BUNDLED_INSTALL_DIR} CACHE PATH "Path to RecastNavigation dependency" FORCE)
endif()

# Ensure the bundled copy is up to date, building it from source if no prebuilt package is available
B3DEnsureBundledDependency(RecastNavigation BUILD_SCRIPT B3DBuildRecastNavigation.sh)

B3DPopulateDefaultPackageSearchPaths(RecastNavigation)

B3DFindImportedIncludes(RecastNavigation recastnavigation/Recast.h)
B3DFindImportedLibraryWithConfigurationNames(RecastNavigation Recast STATIC Recast Recast-d)
B3DFindImportedLibraryWithConfigurationNames(RecastNavigation Detour STATIC Detour Detour-d)

if(RecastNavigation_FOUND)
	# The library is built with 64-bit polygon references. Its headers need the same define, or their types won't match.
	target_compile_definitions(RecastNavigation::Detour INTERFACE DT_POLYREF64)
endif()

B3DEndFindPackage(RecastNavigation Recast)
