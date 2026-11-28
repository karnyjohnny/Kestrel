// Parametry sesji wyciagniete z logow (probe_kit/telemetry_dump) i z handoffu.
// Wartosci domyslne to profil z 30-minutowej sesji diagnostycznej.
#pragma once

#include <cstdint>
#include <string>

namespace kobuz {

struct SessionConfig {
    // Sygnalizacja
    std::string wss_endpoint;
    std::string rtsps_endpoint;
    std::string session_id;
    std::string device_id;
    std::string local_address = "192.168.100.5";
    std::string peer_ip;

    // Transport
    std::uint16_t mjolnir_port = 49005;   // wideo, SRTP
    std::uint16_t bundle_port = 49006;    // audio + input + RTCP
    std::uint16_t peer_video_port = 5004;
    std::uint16_t peer_video_port_end = 5005;
    std::uint16_t peer_bundle_port = 5004;
    std::uint32_t packet_size = 1280;
    std::string srtp_profile = "AEAD_AES_256_GCM_8";

    // Media
    std::uint16_t width = 1280;
    std::uint16_t height = 720;
    std::uint16_t fps = 60;
    std::uint32_t max_bitrate_kbps = 8000;
    std::string codec = "H264";
    std::string color_quality = "8bit_420";
    std::uint8_t video_payload_type = 102;
    std::uint8_t audio_payload_type = 111;
    std::uint8_t red_payload_type = 63;
    std::uint32_t audio_clock_hz = 48000;
    std::uint8_t audio_channels = 2;
    std::uint16_t hid_device_mask = 4;
    std::uint32_t reorder_window_packets = 1024;
    std::uint32_t timeout_ms = 8000;
    std::uint32_t startup_timeout_ms = 60000;

    // Material SRTP i poświadczenia ICE — tajne, nie wypisujemy ich w logach.
    bool has_srtp_key = false;
    std::string srtp_key_hex;
    std::string ice_ufrag;
    std::string ice_password;
    std::string local_dtls_fingerprint;
};

// Zwraca czytelny opis konfiguracji bez sekretow.
std::string describe(const SessionConfig& config);

}  // namespace kobuz
