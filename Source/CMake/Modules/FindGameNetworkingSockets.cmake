# Find GameNetworkingSockets
#
# This module defines
#  GameNetworkingSockets_INCLUDE_DIRS
#  GameNetworkingSockets_LIBRARIES
#  GameNetworkingSockets_FOUND

B3DStartFindPackage(GameNetworkingSockets)

B3DGetBundledDependencyFolder(GameNetworkingSockets GameNetworkingSockets_BUNDLED_INSTALL_DIR)
if(B3D_USE_BUNDLED_LIBRARIES OR NOT GameNetworkingSockets_INSTALL_DIR)
	set(GameNetworkingSockets_INSTALL_DIR ${GameNetworkingSockets_BUNDLED_INSTALL_DIR} CACHE PATH "Path to GameNetworkingSockets dependency" FORCE)
endif()

# The PS5 transport links two separately packaged static libraries. They must be available before a source build.
if(B3D_PLATFORM STREQUAL "PS5")
	find_package(ProtobufLite REQUIRED)
	find_package(libsodium REQUIRED)
endif()

# Ensure the bundled copy is up to date, building it from source if no prebuilt package is available
B3DEnsureBundledDependency(GameNetworkingSockets BUILD_SCRIPT B3DBuildGameNetworkingSockets.sh)

B3DPopulateDefaultPackageSearchPaths(GameNetworkingSockets)

B3DFindImportedIncludes(GameNetworkingSockets steam/steamnetworkingsockets.h)

if(B3D_PLATFORM STREQUAL "PS5")
	B3DFindImportedLibraryWithConfigurationNames(GameNetworkingSockets GameNetworkingSockets STATIC GameNetworkingSockets_s GameNetworkingSockets_s)

	if(GameNetworkingSockets_FOUND)
		target_compile_definitions(GameNetworkingSockets::GameNetworkingSockets INTERFACE STEAMNETWORKINGSOCKETS_STATIC_LINK)
		target_link_libraries(GameNetworkingSockets::GameNetworkingSockets INTERFACE
			$<LINK_ONLY:ProtobufLite::ProtobufLite> $<LINK_ONLY:libsodium::libsodium>)
	endif()
else()
	B3DFindImportedLibrary(GameNetworkingSockets GameNetworkingSockets SHARED)
endif()

B3DEndFindPackage(GameNetworkingSockets GameNetworkingSockets)
