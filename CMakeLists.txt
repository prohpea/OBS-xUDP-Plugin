cmake_minimum_required(VERSION 3.20)
project(obs-xudp-plugin LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "obs-xudp-plugin requires 64-bit (x64) Windows target.")
endif()

set(OBS_SDK_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/deps/obs-sdk/include")
set(OBS_SDK_LIB "${CMAKE_CURRENT_SOURCE_DIR}/deps/obs-sdk/lib/obs.lib")

if(MSVC)
  add_compile_options(
    /W4
    /D_CRT_SECURE_NO_WARNINGS
    /DWIN32_LEAN_AND_MEAN
    $<$<CONFIG:Release>:/O2>
    $<$<CONFIG:RelWithDebInfo>:/O2>
  )
endif()

add_library(obs-color-correction SHARED
  src/plugin.c
  src/udp_worker.c
)

target_include_directories(obs-color-correction PRIVATE
  "${OBS_SDK_INCLUDE_DIR}"
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(obs-color-correction PRIVATE
  "${OBS_SDK_LIB}"
  ws2_32
)

add_executable(test_udp_protocol
  tests/test_udp_protocol.c
  src/udp_worker.c
)

target_include_directories(test_udp_protocol PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_definitions(test_udp_protocol PRIVATE
  XUDP_TEST_BUILD=1
)

target_link_libraries(test_udp_protocol PRIVATE
  ws2_32
)
