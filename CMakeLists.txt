file(READ "${CMAKE_CURRENT_LIST_DIR}/pack.json" PACK_JSON)
string(JSON PACK_NAME GET "${PACK_JSON}" name)

if(NOT TARGET rigNodeComponent)
	if(DEFINED RIGKIT_ROOT AND NOT RIGKIT_ROOT STREQUAL "")
		set(_rigNodeComponent_dir "${RIGKIT_ROOT}/packs/rigNodeComponent")
	else()
		set(_rigNodeComponent_dir "${CMAKE_SOURCE_DIR}/packs/rigNodeComponent")
	endif()
	if(EXISTS "${_rigNodeComponent_dir}/CMakeLists.txt")
		add_subdirectory("${_rigNodeComponent_dir}" "${CMAKE_BINARY_DIR}/packs/rigNodeComponent")
	else()
		message(FATAL_ERROR "rigAudio requires rigNodeComponent under packs/rigNodeComponent")
	endif()
endif()

add_library(${PACK_NAME} STATIC
	src/rigAudio.cpp
	src/rigAudio.h
	src/MiniAudioImpl.c
)
target_link_libraries(${PACK_NAME} PUBLIC rigkit rigNodeComponent)
target_include_directories(${PACK_NAME} PUBLIC
	$<BUILD_INTERFACE:${CMAKE_CURRENT_LIST_DIR}/src>
)
target_include_directories(${PACK_NAME} PRIVATE
	"${CMAKE_CURRENT_LIST_DIR}/third_party/miniaudio"
)
if(UNIX AND NOT APPLE)
	target_link_libraries(${PACK_NAME} PRIVATE pthread dl m)
endif()
message(STATUS "Configured pack: ${PACK_NAME} (miniaudio capture -> node AudioBus)")
