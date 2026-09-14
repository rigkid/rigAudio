file(READ "${CMAKE_CURRENT_LIST_DIR}/pack.json" PACK_JSON)
string(JSON PACK_NAME GET "${PACK_JSON}" name)

foreach(_dep IN ITEMS rigNodeComponent rigComponent)
	if(NOT TARGET ${_dep})
		if(DEFINED RIGKIT_ROOT AND NOT RIGKIT_ROOT STREQUAL "")
			set(_dep_dir "${RIGKIT_ROOT}/packs/${_dep}")
		else()
			set(_dep_dir "${CMAKE_SOURCE_DIR}/packs/${_dep}")
		endif()
		if(EXISTS "${_dep_dir}/CMakeLists.txt")
			add_subdirectory("${_dep_dir}" "${CMAKE_BINARY_DIR}/packs/${_dep}")
		else()
			message(FATAL_ERROR "rigAudio requires ${_dep} under packs/${_dep}")
		endif()
	endif()
endforeach()

add_library(${PACK_NAME} STATIC
	src/rigAudio.cpp
	src/rigAudio.h
	src/AudioFile.cpp
	src/AudioFile.h
	src/AudioTags.cpp
	src/AudioTags.h
	src/AudioWriter.cpp
	src/AudioWriter.h
	src/BeatClock.cpp
	src/BeatClock.h
	src/CaptureSettings.h
	src/Mixer.cpp
	src/Mixer.h
	src/PlaybackSettings.h
	src/SendFx.cpp
	src/ISendFx.h
	src/ISynth.h
	src/TestTone.h
	src/MiniAudioImpl.c
)
target_link_libraries(${PACK_NAME} PUBLIC rigkit rigNodeComponent rigComponent)
target_include_directories(${PACK_NAME} PUBLIC
	$<BUILD_INTERFACE:${CMAKE_CURRENT_LIST_DIR}/src>
)
target_include_directories(${PACK_NAME} PRIVATE
	"${CMAKE_CURRENT_LIST_DIR}/third_party/miniaudio"
)
if(UNIX AND NOT APPLE)
	target_link_libraries(${PACK_NAME} PRIVATE pthread dl m)
endif()
message(STATUS "Configured pack: ${PACK_NAME} (miniaudio capture + mixer/synth/sendfx/beat)")
