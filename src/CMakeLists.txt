add_library(kobuz_core STATIC
  common/bytes.cpp
  common/json.cpp
  common/debug_log.cpp
  control/sdp.cpp
  control/ws_client.cpp
  control/rtsp.cpp
  media/wire.cpp
  media/srtp.cpp
  media/audio_srtp.cpp
  media/audio_player.cpp
  media/audio_rx.cpp
  media/video_rx.cpp
  media/h264_decoder.cpp
  media/d3d11_player.cpp
  input/nvst_input.cpp
  input/raw_input_win.cpp
  net/udp_socket.cpp
  net/stun.cpp
  net/dtls_client.cpp
  net/sctp_client.cpp
  session/config.cpp
  session/handoff.cpp
  selftest.cpp
)
target_include_directories(kobuz_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/third_party/usrsctp/usrsctplib)
target_link_libraries(kobuz_core PUBLIC
  ws2_32 winhttp mbedcrypto mbedx509 mbedtls
  ffmpeg_avcodec ffmpeg_swresample ffmpeg_avutil
  m atomic mfuuid ole32 strmiids user32
  dxva2 d3d9 d3d11 dxgi d3dcompiler usrsctp
  bcrypt uuid avrt winmm
)
target_compile_definitions(kobuz_core PUBLIC _WIN32_WINNT=0x0602)

add_executable(kobuz main.cpp)
target_link_libraries(kobuz PRIVATE kobuz_core)
