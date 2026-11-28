cmake_minimum_required(VERSION 3.20)
project(N3350H264Bench LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(FFMPEG_INCLUDE_DIR "" CACHE PATH "FFmpeg source/install include root (contains libavcodec/, libavutil/, libavformat/)")
set(FFMPEG_BUILD_DIR "" CACHE PATH "FFmpeg build directory containing libavcodec.a, libavformat.a, etc.")
set(FFMPEG_LIBRARIES "" CACHE STRING "Optional explicit FFmpeg libraries, semicolon-separated")
set(FFMPEG_EXTRA_LIBRARIES "" CACHE STRING "Extra static FFmpeg dependencies, e.g. bz2;z;iconv;ws2_32;bcrypt")

if(NOT FFMPEG_INCLUDE_DIR)
  message(FATAL_ERROR "Set -DFFMPEG_INCLUDE_DIR=<path to FFmpeg source/include root>")
endif()
if(NOT FFMPEG_BUILD_DIR)
  message(FATAL_ERROR "Set -DFFMPEG_BUILD_DIR=<path to your FFmpeg build_goldmont>")
endif()

if(NOT FFMPEG_LIBRARIES)
  foreach(_lib avformat avcodec swresample swscale avutil)
    find_library(${_lib}_LIB NAMES ${_lib} lib${_lib}.a
      PATHS "${FFMPEG_BUILD_DIR}/lib" "${FFMPEG_BUILD_DIR}" "${FFMPEG_BUILD_DIR}/lib${_lib}"
      NO_DEFAULT_PATH)
    if(NOT ${_lib}_LIB)
      message(FATAL_ERROR "Cannot find ${_lib} library under ${FFMPEG_BUILD_DIR}; set -DFFMPEG_LIBRARIES explicitly")
    endif()
    list(APPEND FFMPEG_LIBRARIES "${${_lib}_LIB}")
  endforeach()
endif()

add_executable(n3350_h264_bench src/main.cpp)
target_include_directories(n3350_h264_bench PRIVATE
  "${FFMPEG_INCLUDE_DIR}"
  "${FFMPEG_BUILD_DIR}/include"
  "${FFMPEG_BUILD_DIR}"
)

if(MINGW)
  target_link_libraries(n3350_h264_bench PRIVATE
    -Wl,--start-group
    ${FFMPEG_LIBRARIES}
    ${FFMPEG_EXTRA_LIBRARIES}
    -Wl,--end-group
    ncrypt crypt32 secur32 bcrypt ws2_32
    d3d9 dxva2 d3d11 dxgi d3dcompiler pdh comdlg32 ole32 user32 gdi32
  )
  # program ma wmain (szerokie argumenty) - MinGW wymaga -municode,
  # a GUI CRT (WinMain) nie jest tu potrzebny.
  target_link_options(n3350_h264_bench PRIVATE -static-libgcc -static-libstdc++ -municode -mconsole)
  target_compile_options(n3350_h264_bench PRIVATE -Wall -Wextra -Wno-unused-parameter)
  # Goldmont is the CPU target. Do not use -march=native when building on a different PC.
  target_compile_options(n3350_h264_bench PRIVATE $<$<CONFIG:Release>:-O2;-march=goldmont;-mtune=goldmont>)
else()
  target_link_libraries(n3350_h264_bench PRIVATE
    ${FFMPEG_LIBRARIES}
    ${FFMPEG_EXTRA_LIBRARIES}
    d3d9 dxva2 d3d11 dxgi d3dcompiler pdh comdlg32 ole32 user32 gdi32
  )
endif()

set_target_properties(n3350_h264_bench PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)