# Find ProtobufLite dependency
#
# This module defines
#  ProtobufLite_INCLUDE_DIRS
#  ProtobufLite_LIBRARIES
#  ProtobufLite_FOUND

B3DStartFindPackage(ProtobufLite)

B3DGetBundledDependencyFolder(Protobuf ProtobufLite_BUNDLED_INSTALL_DIR)
if(B3D_USE_BUNDLED_LIBRARIES OR NOT ProtobufLite_INSTALL_DIR)
	set(ProtobufLite_INSTALL_DIR ${ProtobufLite_BUNDLED_INSTALL_DIR} CACHE PATH "Path to ProtobufLite dependency" FORCE)
endif()

# Ensure the bundled copy is up to date, building it from source if no prebuilt package is available
B3DEnsureBundledDependency(ProtobufLite BUILD_SCRIPT B3DBuildProtobuf.sh)

B3DPopulateDefaultPackageSearchPaths(ProtobufLite)

B3DFindImportedIncludes(ProtobufLite google/protobuf/message_lite.h)
B3DFindImportedLibraryWithConfigurationNames(ProtobufLite ProtobufLite STATIC protobuf-lite protobuf-lite)

if(ProtobufLite_FOUND AND B3D_PLATFORM STREQUAL "PS5")
	target_compile_definitions(ProtobufLite::ProtobufLite INTERFACE GOOGLE_PROTOBUF_NO_THREADLOCAL GOOGLE_PROTOBUF_NO_RTTI)
	target_compile_options(ProtobufLite::ProtobufLite INTERFACE "$<$<COMPILE_LANGUAGE:CXX>:-Wno-invalid-constexpr>")
endif()

B3DEndFindPackage(ProtobufLite ProtobufLite)
