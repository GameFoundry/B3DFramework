# FrameworkTests.dll - Contains test suites and FrameworkTestSuiteFactory
set(FRAMEWORK_TESTS_FILES_TO_EXCLUDE
	"B3DNetworkTest.cpp"
	"B3DUnitTestRunner.cpp"
)

B3DGlobSourceFiles(${CMAKE_CURRENT_SOURCE_DIR} "" "" FRAMEWORK_TESTS_SOURCE_FILES)

# Filter out excluded files
foreach(excludeFile ${FRAMEWORK_TESTS_FILES_TO_EXCLUDE})
	list(FILTER FRAMEWORK_TESTS_SOURCE_FILES EXCLUDE REGEX "${excludeFile}$")
endforeach()

# FrameworkTests target (DLL)
add_library(FrameworkTests SHARED ${FRAMEWORK_TESTS_SOURCE_FILES})

# Test suites declare renderer materials, whose shaders must be in the prebuilt shader store
B3DRegisterShaderCookModule(FrameworkTests)

# Shaders of the test suites, cooked into the prebuilt shader store so platforms that cannot compile shaders at runtime run them too.
# Tests resolve them through ShaderRegistry as "Tests/<name>.bsl", a path relative to the engine shader folder.
set_property(GLOBAL APPEND PROPERTY B3D_SHADER_COOK_INPUT_FOLDERS "${B3D_FRAMEWORK_ROOT_FOLDER}/Data/Shaders/Tests")

# Common flags
B3DSetDefaultLinkAndCompileFlags(FrameworkTests)
B3DUsePrecompiledHeader(FrameworkTests)

# Defines
target_compile_definitions(FrameworkTests PRIVATE -DB3D_FRAMEWORK_TESTS_EXPORTS)

# Includes
target_include_directories(FrameworkTests PRIVATE
	"${B3D_FRAMEWORK_SOURCE_FOLDER}/Engine/Utility"
	"${B3D_FRAMEWORK_SOURCE_FOLDER}/Engine/Utility/ThirdParty"
	"${CMAKE_CURRENT_SOURCE_DIR}"
	"${CMAKE_CURRENT_SOURCE_DIR}/TestSuites"
	"${CMAKE_CURRENT_SOURCE_DIR}/Factories"
	"${CMAKE_CURRENT_SOURCE_DIR}/Utility"
	"${CMAKE_CURRENT_SOURCE_DIR}/RTTI")

# Libraries
target_link_libraries(FrameworkTests PUBLIC bsf)

# Plugin dependencies (needed for Core layer tests)
B3DAddRuntimeDependencies(FrameworkTests)
foreach(pluginDependency bsfFBXImporter bsfFontImporter bsfFreeImgImporter bsfSL)
	if(TARGET ${pluginDependency})
		add_dependencies(FrameworkTests ${pluginDependency})
	endif()
endforeach()

# IDE specific
set_property(TARGET FrameworkTests PROPERTY FOLDER Tests)

# Install
B3DSetUpPostBuildAndInstallSteps(FrameworkTests)

# UnitTestRunner.exe - Minimal loader that loads test DLLs
add_executable(UnitTestRunner B3DUnitTestRunner.cpp)

# Common flags
B3DSetDefaultLinkAndCompileFlags(UnitTestRunner)

# Working directory
set_target_properties(UnitTestRunner PROPERTIES VS_DEBUGGER_WORKING_DIRECTORY "$(OutDir)")

# Includes (needs access to bsf headers for DynamicLibrary, etc.)
target_include_directories(UnitTestRunner PRIVATE
	"${B3D_FRAMEWORK_SOURCE_FOLDER}/Engine/Utility"
	"${B3D_FRAMEWORK_SOURCE_FOLDER}/Engine/Utility/ThirdParty")

# Libraries - links to bsf for CrashHandler, CommandLine, DynamicLibrary, etc.
target_link_libraries(UnitTestRunner bsf)

# IDE specific
set_property(TARGET UnitTestRunner PROPERTY FOLDER Tests)

# Ensure FrameworkTests is built when UnitTestRunner is built
add_dependencies(UnitTestRunner FrameworkTests)

# Install
B3DSetUpPostBuildAndInstallSteps(UnitTestRunner)

# Plugin test DLLs self-register in B3D_PLUGIN_TEST_TARGETS as their own subdirectories are
# processed (mirrors B3D_STATIC_PLUGIN_TARGETS). Wire UnitTestRunner -> each plugin test DLL here,
# now that the runner exe target exists. This file knows nothing about specific plugins.
get_property(B3D_PLUGIN_TEST_TARGETS GLOBAL PROPERTY B3D_PLUGIN_TEST_TARGETS)
foreach(pluginTestTarget ${B3D_PLUGIN_TEST_TARGETS})
	add_dependencies(UnitTestRunner ${pluginTestTarget})
endforeach()

# Register test (runs all layers by default)
add_test(NAME UnitTests COMMAND $<TARGET_FILE:UnitTestRunner>)
