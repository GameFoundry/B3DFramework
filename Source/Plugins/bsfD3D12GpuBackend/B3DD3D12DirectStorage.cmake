# Copyright (c) 2026 Banshee Engine

include_guard(GLOBAL)

include(FetchContent)

set(B3D_DIRECT_STORAGE_PACKAGE_VERSION "1.3.0")

FetchContent_Declare(B3DDirectStorageSDK
	URL "https://www.nuget.org/api/v2/package/Microsoft.Direct3D.DirectStorage/${B3D_DIRECT_STORAGE_PACKAGE_VERSION}"
	URL_HASH "SHA256=8AB6C1082537565388B79050D94FDD7F5F437CD0F1D909E7B19F786042B97177"
	DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(B3DDirectStorageSDK)

if(CMAKE_GENERATOR_PLATFORM STREQUAL "ARM64" OR CMAKE_SYSTEM_PROCESSOR MATCHES "^(ARM64|arm64|aarch64)$")
	set(B3D_DIRECT_STORAGE_ARCHITECTURE ARM64)
elseif(CMAKE_SIZEOF_VOID_P EQUAL 8)
	set(B3D_DIRECT_STORAGE_ARCHITECTURE x64)
else()
	set(B3D_DIRECT_STORAGE_ARCHITECTURE x86)
endif()

set(B3D_DIRECT_STORAGE_INCLUDE_DIRECTORY "${b3ddirectstoragesdk_SOURCE_DIR}/native/include")
set(B3D_DIRECT_STORAGE_IMPORT_LIBRARY "${b3ddirectstoragesdk_SOURCE_DIR}/native/lib/${B3D_DIRECT_STORAGE_ARCHITECTURE}/dstorage.lib")
set(B3D_DIRECT_STORAGE_LIBRARY "${b3ddirectstoragesdk_SOURCE_DIR}/native/bin/${B3D_DIRECT_STORAGE_ARCHITECTURE}/dstorage.dll")
set(B3D_DIRECT_STORAGE_CORE_LIBRARY "${b3ddirectstoragesdk_SOURCE_DIR}/native/bin/${B3D_DIRECT_STORAGE_ARCHITECTURE}/dstoragecore.dll")
set(B3D_DIRECT_STORAGE_LICENSE "${b3ddirectstoragesdk_SOURCE_DIR}/LICENSE.txt")

foreach(requiredPath
	${B3D_DIRECT_STORAGE_INCLUDE_DIRECTORY}
	${B3D_DIRECT_STORAGE_IMPORT_LIBRARY}
	${B3D_DIRECT_STORAGE_LIBRARY}
	${B3D_DIRECT_STORAGE_CORE_LIBRARY}
	${B3D_DIRECT_STORAGE_LICENSE})

	if(NOT EXISTS "${requiredPath}")
		message(FATAL_ERROR "The DirectStorage SDK package is missing '${requiredPath}'.")
	endif()
endforeach()

B3DAddImportedLibrary(DirectStorage::dstorage SHARED
	"${B3D_DIRECT_STORAGE_IMPORT_LIBRARY}" "${B3D_DIRECT_STORAGE_IMPORT_LIBRARY}"
	"${B3D_DIRECT_STORAGE_LIBRARY}" "${B3D_DIRECT_STORAGE_LIBRARY}")

# Loaded by dstorage.dll at runtime
B3DAddImportedLibrary(DirectStorage::dstoragecore MODULE
	"" ""
	"${B3D_DIRECT_STORAGE_CORE_LIBRARY}" "${B3D_DIRECT_STORAGE_CORE_LIBRARY}")

# The package is downloaded to the build folder, which can be outside of the project folder
set_property(TARGET DirectStorage::dstorage DirectStorage::dstoragecore PROPERTY B3D_DEPLOY_IMPORTED_RUNTIME TRUE)

# Links @p target to DirectStorage, and installs its license. B3DSetUpPostBuildAndInstallSteps() copies and installs the
# runtime libraries, and must be called on @p target after this.
#
# @param	target	Name of the D3D12 backend target to configure.
function(B3DConfigureDirectStorage target)
	target_include_directories(${target} PRIVATE "${B3D_DIRECT_STORAGE_INCLUDE_DIRECTORY}")
	target_link_libraries(${target} PRIVATE DirectStorage::dstorage DirectStorage::dstoragecore)

	if(B3D_IS_ENGINE)
		set(installDirectory .)
	else()
		set(installDirectory bin)
	endif()

	install(FILES "${B3D_DIRECT_STORAGE_LICENSE}" DESTINATION ${installDirectory} RENAME DirectStorage-LICENSE.txt)
endfunction()
