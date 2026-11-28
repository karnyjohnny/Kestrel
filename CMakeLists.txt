cmake_minimum_required(VERSION 3.24)
project(kobuz LANGUAGES CXX VERSION 0.1.0)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Typ buildu" FORCE)
endif()

# Kompaktowy, szybki binary bez wyjątkow i RTTI w warstwie wire/parsers.
add_compile_options(-Wall -Wextra -Wpedantic)
add_compile_options($<$<CONFIG:Release>:-O2>)
add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN)

enable_testing()

# mbedTLS: tylko AES-GCM/SHA-256/DTLS. Build bez testow i przykladów.
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(MBEDTLS_PROGRAMS_BY_DEFAULT OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/mbedtls EXCLUDE_FROM_ALL)

# NVST wymaga use_srtp w DTLS (profil AES128_CM_HMAC_SHA1_80 = 0x0001).
set(KOBUZ_MBEDTLS_USER_CONFIG "${CMAKE_CURRENT_SOURCE_DIR}/src/net/mbedtls_user_config.h")
foreach(target mbedcrypto mbedx509 mbedtls)
  if(TARGET ${target})
    target_compile_definitions(${target} PUBLIC
      MBEDTLS_USER_CONFIG_FILE=\"${KOBUZ_MBEDTLS_USER_CONFIG}\"
      MBEDTLS_ALLOW_PRIVATE_ACCESS)
  endif()
endforeach()

# FFmpeg zbudowany lokalnie pod goldmont (N3350). Nie nadpisujemy go.
# Zaleznosci linkera i pulapki API opisane w
# KarnyNow/Dokumentacja-projektow/ApolloNowCpp20/docs/research/ffmpeg_build_audit.md
set(FFMPEG_ROOT "C:/Users/Laptop/Desktop/KarnyNow/ffmpeg/build_goldmont"
    CACHE PATH "Katalog z lokalnym buildem FFmpeg pod goldmont")
foreach(lib avcodec avutil swresample swscale)
  add_library(ffmpeg_${lib} STATIC IMPORTED)
  set_target_properties(ffmpeg_${lib} PROPERTIES
    IMPORTED_LOCATION "${FFMPEG_ROOT}/lib/lib${lib}.a"
    INTERFACE_INCLUDE_DIRECTORIES "${FFMPEG_ROOT}/include")
endforeach()

# usrsctp w trybie AF_CONN nad DTLS (SCTP dla bundle NVST).
set(sctp_build_programs OFF CACHE BOOL "" FORCE)
set(sctp_build_shared_lib OFF CACHE BOOL "" FORCE)
set(sctp_werror OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/usrsctp EXCLUDE_FROM_ALL)

add_subdirectory(src)
add_subdirectory(tests)

# Benchmark realnego toru dekod+prezentacja (DXVA2/D3D9Ex, D3D11VA, software).
add_executable(kobuz_render_bench tools/bench_render/bench_render.cpp)
target_link_libraries(kobuz_render_bench PRIVATE
  ffmpeg_avcodec ffmpeg_swresample ffmpeg_swscale ffmpeg_avutil
  d3d11 dxgi d3dcompiler d3d9 dxva2 ole32 user32
  bcrypt mfuuid mfplat mf strmiids
)
