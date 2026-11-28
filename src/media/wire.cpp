#include "media/wire.h"

#include "common/bytes.h"

#include <algorithm>

namespace kobuz::wire {
namespace {

constexpr std::size_t kRtpFixedHeader = 12;

std::int16_t be_i16(const std::uint8_t* p) noexcept {
    return static_cast<std::int16_t>(static_cast<std::uint16_t>(bytes::be16(p)));
}

}  // namespace

std::optional<RtpPacket> parse_rtp(std::span<const std::uint8_t> datagram) {
    if (datagram.size() < kRtpFixedHeader) return std::nullopt;
    const std::uint8_t first = datagram[0];
    if ((first >> 6) != 2) return std::nullopt;  // RTP wersja 2

    const std::size_t csrc_count = first & 0x0f;
    std::size_t offset = kRtpFixedHeader + csrc_count * 4;
    if (datagram.size() < offset) return std::nullopt;

    RtpPacket packet;
    packet.payload_type = datagram[1] & 0x7f;
    packet.marker = (datagram[1] & 0x80) != 0;
    packet.sequence = bytes::be16(datagram.data() + 2);
    packet.timestamp = bytes::be32(datagram.data() + 4);
    packet.ssrc = bytes::be32(datagram.data() + 8);
    packet.padding = (first & 0x20) != 0;

    if ((first & 0x10) != 0) {
        if (datagram.size() < offset + 4) return std::nullopt;
        const std::uint16_t profile = bytes::be16(datagram.data() + offset);
        const std::uint16_t words = bytes::be16(datagram.data() + offset + 2);
        const std::size_t extension_length = 4 + static_cast<std::size_t>(words) * 4;
        if (datagram.size() < offset + extension_length) return std::nullopt;
        if (profile == kGsProfile) {
            if (words * 4 != kGsExtensionBytes) return std::nullopt;
            packet.has_gs = true;
            std::copy_n(datagram.begin() + static_cast<std::ptrdiff_t>(offset + 4),
                        static_cast<std::ptrdiff_t>(kGsExtensionBytes), packet.gs.begin());
        }
        offset += extension_length;
    }

    packet.payload = datagram.subspan(offset);
    if (packet.padding) {
        if (packet.payload.empty()) return std::nullopt;
        const std::size_t pad = packet.payload.back();
        if (pad == 0 || pad > packet.payload.size()) return std::nullopt;
        packet.payload = packet.payload.first(packet.payload.size() - pad);
    }
    return packet;
}

GsVideo parse_gs(const std::array<std::uint8_t, kGsExtensionBytes>& ext) noexcept {
    const std::uint32_t packet_word = bytes::le32(ext.data());
    const std::uint32_t flags_word = bytes::le32(ext.data() + 8);
    const std::uint32_t fec_word = bytes::le32(ext.data() + 12);
    const std::uint8_t multi_fec_blocks = ext[11];

    GsVideo video;
    video.stream_packet_index = (packet_word >> 8) & 0x00ff'ffffu;
    video.frame_index = bytes::le32(ext.data() + 4);
    video.flags = static_cast<std::uint8_t>(flags_word & 0x0f);
    video.fec_current_block = static_cast<std::uint8_t>((multi_fec_blocks >> 4) & 0x03);
    video.fec_last_block = static_cast<std::uint8_t>((multi_fec_blocks >> 6) & 0x03);
    video.fec_percentage = static_cast<std::uint8_t>((fec_word >> 4) & 0xff);
    video.fec_index = static_cast<std::uint16_t>((fec_word >> 12) & 0x3ff);
    video.fec_source_packets = static_cast<std::uint16_t>((fec_word >> 22) & 0x3ff);
    video.is_fec = video.fec_percentage != 0 && video.fec_index >= video.fec_source_packets;
    video.sof = (video.flags & kFlagSof) != 0;
    video.eof = (video.flags & kFlagEof) != 0;
    video.contains_pic = (video.flags & kFlagPic) != 0;
    return video;
}

std::optional<RedHeader> parse_red(std::span<const std::uint8_t> payload) {
    if (payload.size() < 3) return std::nullopt;
    RedHeader header;
    std::size_t header_size = 0;
    if ((payload[0] & 0x80) != 0) {
        header.payload_type = payload[0] & 0x7f;
        header.timestamp_offset = 0;
        header_size = 3;
    } else {
        if (payload.size() < 6) return std::nullopt;
        header.payload_type = payload[0] & 0x7f;
        header.timestamp_offset = bytes::be24(payload.data() + 1);
        header_size = 6;
    }
    const std::size_t length = bytes::be16(payload.data() + header_size - 2);
    if (length > payload.size() - header_size) return std::nullopt;
    header.payload_start = header_size;
    header.payload_length = length;
    return header;
}

std::vector<std::uint8_t> build_hid_relative(std::int16_t dx, std::int16_t dy,
                                              std::uint64_t timestamp_us) {
    std::vector<std::uint8_t> out(22, 0);
    out[0] = 7;
    out[4] = static_cast<std::uint8_t>(static_cast<std::uint16_t>(dx) >> 8);
    out[5] = static_cast<std::uint8_t>(static_cast<std::uint16_t>(dx));
    out[6] = static_cast<std::uint8_t>(static_cast<std::uint16_t>(dy) >> 8);
    out[7] = static_cast<std::uint8_t>(static_cast<std::uint16_t>(dy));
    for (int i = 0; i < 8; ++i) {
        out[14 + i] = static_cast<std::uint8_t>(timestamp_us >> (8 * (7 - i)));
    }
    return out;
}

std::optional<HidPacket> parse_hid(std::span<const std::uint8_t> bytes_in) {
    // 06_input_channel_bytes.log: `07 00 00 <dx BE i16> <dy BE i16> ...`
    if (bytes_in.size() < 22) return std::nullopt;
    HidPacket packet;
    packet.kind = bytes_in[0];
    if (packet.kind != 7) return packet;  // pozostale typy maja inny uklad
    packet.dx = be_i16(bytes_in.data() + 4);
    packet.dy = be_i16(bytes_in.data() + 6);
    return packet;
}

}  // namespace kobuz::wire
