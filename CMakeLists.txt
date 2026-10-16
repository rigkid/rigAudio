file(READ "${CMAKE_CURRENT_LIST_DIR}/pack.json" PACK_JSON)
string(JSON PACK_NAME GET "${PACK_JSON}" name)

foreach(_dep IN ITEMS rigNodeComponent rigComponent rigMusicComponent rigProject)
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
	src/MiniAudioImpl.c
	src/file/AudioFile.cpp
	src/file/AudioFile.h
	src/file/AudioTags.cpp
	src/file/AudioTags.h
	src/file/AudioWriter.cpp
	src/file/AudioWriter.h
	src/file/AudioConvert.cpp
	src/file/AudioConvert.h
	src/mixer/Mixer.cpp
	src/mixer/Mixer.h
	src/mixer/ISynth.h
	src/mixer/GainEnv.h
	src/mixer/TestTone.h
	src/mixer/XyScope.cpp
	src/mixer/XyScope.h
	src/mixer/PlaybackSettings.h
	src/fx/ISendFx.h
	src/fx/SendFx.cpp
	src/fx/PassFx.cpp
	src/fx/SchroederFx.cpp
	src/fx/BitcrushFx.cpp
	src/fx/DelayFx.cpp
	src/fx/ExciterFx.cpp
	src/fx/DriveFx.cpp
	src/fx/PhaserFx.cpp
	src/fx/SvfFilterFx.cpp
	src/fx/EllipseFx.cpp
	src/fx/EqFx.cpp
	src/fx/WidthFx.cpp
	src/fx/LimiterFx.cpp
	src/fx/CeilingFx.cpp
	src/fx/DeesserFx.cpp
	src/fx/RingModFx.cpp
	src/capture/CaptureSettings.h
	src/beat/BeatClock.cpp
	src/beat/BeatClock.h
	src/analysis/AudioFeatures.cpp
	src/analysis/AudioFeatures.h
	src/MusicSerializers.cpp
	src/MusicSerializers.h
)
target_link_libraries(${PACK_NAME} PUBLIC rigkit rigNodeComponent rigComponent rigMusicComponent)
if(TARGET rigProject)
	target_link_libraries(${PACK_NAME} PUBLIC rigProject)
endif()
target_include_directories(${PACK_NAME} PUBLIC
	$<BUILD_INTERFACE:${CMAKE_CURRENT_LIST_DIR}/src>
)
target_include_directories(${PACK_NAME} PRIVATE
	"${CMAKE_CURRENT_LIST_DIR}/third_party/miniaudio"
)
if(UNIX AND NOT APPLE)
	target_link_libraries(${PACK_NAME} PRIVATE pthread dl m)
endif()

if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/tools/audio_features_smoke.cpp")
	add_executable(audio_features_smoke "${CMAKE_CURRENT_LIST_DIR}/tools/audio_features_smoke.cpp")
	target_link_libraries(audio_features_smoke PRIVATE ${PACK_NAME})
endif()

message(STATUS "Configured pack: ${PACK_NAME} (miniaudio capture + mixer/synth/sendfx/beat)")
