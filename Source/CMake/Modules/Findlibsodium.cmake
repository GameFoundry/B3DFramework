# Find libsodium dependency
#
# This module defines
#  libsodium_INCLUDE_DIRS
#  libsodium_LIBRARIES
#  libsodium_FOUND

B3DStartFindPackage(libsodium)

B3DGetBundledDependencyFolder(libsodium libsodium_BUNDLED_INSTALL_DIR)
if(B3D_USE_BUNDLED_LIBRARIES OR NOT libsodium_INSTALL_DIR)
	set(libsodium_INSTALL_DIR ${libsodium_BUNDLED_INSTALL_DIR} CACHE PATH "Path to libsodium dependency" FORCE)
endif()

# Ensure the bundled copy is up to date, building it from source if no prebuilt package is available
B3DEnsureBundledDependency(libsodium BUILD_SCRIPT B3DBuildLibsodium.sh)

B3DPopulateDefaultPackageSearchPaths(libsodium)

B3DFindImportedIncludes(libsodium sodium.h)
B3DFindImportedLibraryWithConfigurationNames(libsodium libsodium STATIC sodium sodium)

if(libsodium_FOUND)
	target_compile_definitions(libsodium::libsodium INTERFACE SODIUM_STATIC)
endif()

B3DEndFindPackage(libsodium libsodium)
