// Wire-formaty NVST. Wszystkie rozmiary i maski wzięte z logow sondy oraz
// z reference/OpenNOW/.../nvst.rs (NvVideoPacket::parse, RtpHeader::parse).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace kobuz::wire {

inline constexpr std::uint16_t kGsProfile = 0x4753;
inline constexpr std::size_t kGsExtensionBytes = 16;
inline constexpr std::uint8_t kVideoPayloadType = 102;
inline constexpr std::uint8_t kOpusPayloadType = 111;
inline constexpr std::uint8_t kRedPayloadType = 63;

inline constexpr std::uint8_t kFlagPic = 0x01;
inline constexpr std::uint8_t kFlagEof = 0x02;
inline constexpr std::uint8_t kFlagSof = 0x04;

struct RtpPacket {
    std::uint8_t payload_type = 0;
    std::uint16_t sequence = 0;
    std::uint32_t timestamp = 0;
    std::uint32_t ssrc = 0;
    bool marker = false;
    bool padding = false;
    bool has_gs = false;
    std::array<std::uint8_t, kGsExtensionBytes> gs{};
    std::span<const std::uint8_t> payload;
};

// Parsuje naglowek RTP wraz z rozszerzeniem 0x4753. Nie kopiuje danych.
std::optional<RtpPacket> parse_rtp(std::span<const std::uint8_t> datagram);

struct GsVideo {
    std::uint32_t stream_packet_index = 0;  // 24 bity
    std::uint32_t frame_index = 0;
    std::uint8_t flags = 0;
    std::uint8_t fec_current_block = 0;
    std::uint8_t fec_last_block = 0;
    std::uint8_t fec_percentage = 0;
    std::uint16_t fec_index = 0;
    std::uint16_t fec_source_packets = 0;
    bool is_fec = false;
    bool sof = false;
    bool eof = false;
    bool contains_pic = false;
};

GsVideo parse_gs(const std::array<std::uint8_t, kGsExtensionBytes>& ext) noexcept;

// RFC 2198: pierwszy blok naglowka RED. `payload_start` wskazuje na dane
// wlasciwego bloku (np. Opus).
struct RedHeader {
    std::uint8_t payload_type = 0;
    std::uint32_t timestamp_offset = 0;
    std::size_t payload_start = 0;
    std::size_t payload_length = 0;
};
std::optional<RedHeader> parse_red(std::span<const std::uint8_t> payload);

// Pakiet HID z logu 06: typ 7 (relatywny), 22 B; dane sa big-endian.
struct HidPacket {
    std::uint8_t kind = 0;
    std::int16_t dx = 0;  // big-endian, bajty 4-5
    std::int16_t dy = 0;  // big-endian, bajty 6-7
};
std::optional<HidPacket> parse_hid(std::span<const std::uint8_t> bytes);
// 22-bajtowy pakiet HID typu 7 (relatywny ruch myszy) z logow 06.
std::vector<std::uint8_t> build_hid_relative(std::int16_t dx, std::int16_t dy,
                                              std::uint64_t timestamp_us);

}  // namespace kobuz::wire
