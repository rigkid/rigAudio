# Leaf bus target: live audio / spectrum / CV / tempo values only, no miniaudio.
# Readers that need bus values (rigNode graph eval, rigPixelFx effects) include
# this file and link rigAudioBus instead of configuring the full pack.
if(NOT TARGET rigAudioBus)
	add_library(rigAudioBus STATIC
		"${CMAKE_CURRENT_LIST_DIR}/src/AudioBus.cpp"
		"${CMAKE_CURRENT_LIST_DIR}/src/AudioBus.h"
	)
	target_link_libraries(rigAudioBus PUBLIC rigkit)
	target_include_directories(rigAudioBus PUBLIC
		$<BUILD_INTERFACE:${CMAKE_CURRENT_LIST_DIR}/src>
	)
	target_compile_definitions(rigAudioBus PUBLIC RIGKIT_HAS_RIGAUDIOBUS=1)
endif()
