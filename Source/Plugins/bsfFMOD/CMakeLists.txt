# Source files and their filters
B3DGlobSourceFiles(${CMAKE_CURRENT_SOURCE_DIR} "" "" BS_FMOD_SRC)
B3DGlobSourceFiles(${CMAKE_CURRENT_SOURCE_DIR} "../Shared/Audio/" "" BS_FMOD_SRC)
list(APPEND BS_FMOD_SRC "../bsfOpenAudio/B3DOggVorbisEncoder.cpp")

# Packages
if(B3D_AUDIO_BACKEND MATCHES "FMOD")
	find_package(FMOD)
	find_package(ogg)
	find_package(vorbis)
endif()
	
# Target
B3DAddPlugin(bsfFMOD ENGINE ${BS_FMOD_SRC})
B3DRegisterAudioBackend(FMOD bsfFMOD)

# Common flags
B3DSetDefaultLinkAndCompileFlags(bsfFMOD)

# Includes
target_include_directories(bsfFMOD PRIVATE
	"./"
	"../bsfOpenAudio/"
	"../Shared/Audio/")

# Libraries
## External libs: FMOD, Vorbis, Ogg
target_link_libraries(bsfFMOD PRIVATE ${FMOD_LIBRARIES})	
target_link_libraries(bsfFMOD PRIVATE ${ogg_LIBRARIES})
target_link_libraries(bsfFMOD PRIVATE ${vorbis_LIBRARIES})

# IDE specific
set_property(TARGET bsfFMOD PROPERTY FOLDER Plugins)

# Install
if(B3D_AUDIO_BACKEND MATCHES "FMOD")
	B3DSetUpPostBuildAndInstallSteps(bsfFMOD)
endif()
