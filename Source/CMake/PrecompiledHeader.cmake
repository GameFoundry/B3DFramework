# Compiles the common engine headers once and shares them between all C++ source files of the target. Third party sources are
# left out. Does nothing unless B3D_USE_PRECOMPILED_HEADERS is enabled. Must be called from the folder the target was created in,
# after all of its sources were added.
#
# @param	target		Target to set up the precompiled header for. Must have the include directories of bsf.
function(B3DUsePrecompiledHeader target)
	if(NOT B3D_USE_PRECOMPILED_HEADERS)
		return()
	endif()

	target_precompile_headers(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${B3D_FRAMEWORK_SOURCE_FOLDER}/Engine/Core/B3DPrerequisites.h>")

	get_target_property(sourceFiles ${target} SOURCES)
	list(FILTER sourceFiles INCLUDE REGEX "(^|/)ThirdParty/")

	if(sourceFiles)
		set_source_files_properties(${sourceFiles} PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
	endif()
endfunction()
