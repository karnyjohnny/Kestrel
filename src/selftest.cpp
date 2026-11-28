// Szybkie testy wire-formatow bez sieci i bez plikow. Uruchamiane przez
// `kobuz --selftest` oraz przez test CTest.
#include "selftest.h"

#include "common/bytes.h"
#include "common/json.h"
#include "control/sdp.h"
#include "input/nvst_input.h"
#include "media/audio_srtp.h"
#include "media/wire.h"
#include "net/dtls_client.h"
#include "net/stun.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace kobuz {
namespace {

int failures = 0;

void check(bool condition, std::string_view what) {
    if (!condition) {
        ++failures;
        std::cerr << "  FAIL: " << what << '\n';
    }
}

void test_hex() {
    auto decoded = bytes::from_hex("00 01 ff 80");
    check(decoded.has_value(), "from_hex: poprawny napis");
    if (decoded) {
        check(decoded->size() == 4, "from_hex: dlugosc");
        check((*decoded)[0] == 0 && (*decoded)[1] == 1 && (*decoded)[2] == 0xff && (*decoded)[3] == 0x80,
              "from_hex: wartosci");
        check(bytes::to_hex(*decoded) == "0001ff80", "to_hex: roundtrip");
    }
    check(!bytes::from_hex("0g").has_value(), "from_hex: odrzuca smieci");
    check(!bytes::from_hex("abc").has_value(), "from_hex: odrzuca nieparzysta liczbe cyfr");
}

void test_rtp_and_gs() {
    // Naglowek z 05_video_rtp_headers_and_nal.log: pt=102, seq=0, ts=447913,
    // ssrc=0x807ee7a9, payload_offset=32, GS raw=...f0004003.
    std::vector<std::uint8_t> packet{
        0x90, 0x66, 0x00, 0x00, 0x00, 0x06, 0xd5, 0xa9,
        0x80, 0x7e, 0xe7, 0xa9,
        0x47, 0x53, 0x00, 0x04,
        0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
        0x05, 0x00, 0x20, 0x00, 0xf0, 0x00, 0x40, 0x03,
        0x00, 0x00, 0x00, 0x01, 0x67, 0x64};
    const auto rtp = wire::parse_rtp(packet);
    check(rtp.has_value(), "RTP: parsuje");
    if (!rtp) return;
    check(rtp->payload_type == wire::kVideoPayloadType, "RTP: PT=102");
    check(rtp->sequence == 0, "RTP: seq=0");
    check(rtp->timestamp == 447913, "RTP: ts=447913");
    check(rtp->ssrc == 0x807ee7a9u, "RTP: ssrc");
    check(rtp->has_gs, "RTP: rozszerzenie 0x4753");
    check(rtp->payload.size() == 6, "RTP: payload po 32 B naglowka");
    check(rtp->payload[4] == 0x67, "RTP: SPS w payload");

    const auto gs = wire::parse_gs(rtp->gs);
    check(gs.stream_packet_index == 0, "GS: SPI=0");
    check(gs.frame_index == 1, "GS: frame_index=1");
    check(gs.flags == 0x05, "GS: flags=0x05");
    check(gs.sof && gs.contains_pic && !gs.eof, "GS: SOF/PIC bez EOF");
    check(gs.fec_percentage == 15, "GS: FEC=15%");
    check(gs.fec_source_packets == 13, "GS: 13 pakietow zrodlowych");
    check(!gs.is_fec, "GS: pakiet nie jest FEC");

    // Zly profil rozszerzenia nie moze udawac GS.
    packet[12] = 0x00;
    const auto other = wire::parse_rtp(packet);
    check(other.has_value() && !other->has_gs, "RTP: obcy profil rozszerzenia");
}

void test_red() {
    // Syntetyczny blok RFC 2198: PT=111, brak offsetu, dlugosc 3.
    const std::array<std::uint8_t, 9> payload{0x6f, 0, 0, 0, 0x00, 0x03, 0x11, 0x22, 0x33};
    const auto red = wire::parse_red(payload);
    check(red.has_value(), "RED: parsuje");
    if (!red) return;
    check(red->payload_type == wire::kOpusPayloadType, "RED: PT=111");
    check(red->timestamp_offset == 0, "RED: offset=0");
    check(red->payload_start == 6 && red->payload_length == 3, "RED: okno danych");
}

void test_hid() {
    // 06_input_channel_bytes.log: dx=0, dy=3.
    const auto bytes_in = bytes::from_hex("0700000000000003000000000000000661321cb87b5b");
    check(bytes_in.has_value(), "HID: hex z logu");
    if (!bytes_in) return;
    const auto hid = wire::parse_hid(*bytes_in);
    check(hid.has_value(), "HID: parsuje");
    if (!hid) return;
    check(hid->kind == 7, "HID: typ 7");
    check(hid->dx == 0 && hid->dy == 3, "HID: dx=0 dy=3");
}

void test_sdp() {
    sdp::Attributes attrs;
    attrs.add_line("a=x-nv-general.rtpQueueMaxPackets:1024");
    attrs.add_line("a=x-nv-general.serverNetwork:2 ");
    attrs.add_line("a=x-nv-general.clientPorts.useReserved:1");
    attrs.add_line("m=video 5004");
    check(attrs.size() == 3, "SDP: ignoruje linie nie-a=");
    check(attrs.get_uint("x-nv-general.rtpQueueMaxPackets") == 1024, "SDP: liczba");
    check(attrs.get_uint("x-nv-general.serverNetwork") == 2, "SDP: liczba ze spacja");
    check(attrs.get_bool("x-nv-general.clientPorts.useReserved"), "SDP: bool");
    check(!attrs.get("m=video 5004").has_value(), "SDP: brak klucza");

    sdp::AnnounceInput in;
    in.local_address = "192.168.100.5";
    in.ice_ufrag = "SLgu";
    in.ice_password = "test-pwd";
    in.dtls_fingerprint = "00:11:22";
    in.encryption_key_hex = "TESTKEY";
    const std::string text = sdp::build_announce(in);
    check(text.find("a=x-nv-video[0].clientViewportWd:1280\r\n") != std::string::npos,
          "SDP ANNOUNCE: viewport");
    check(text.find("a=x-nv-video[0].maxFPS:60\r\n") != std::string::npos, "SDP ANNOUNCE: FPS");
    check(text.find("a=x-nv-video[0].packetSize:1280\r\n") != std::string::npos, "SDP ANNOUNCE: MTU");
    check(text.find("a=x-nv-video[0].enableRtpNack:1\r\n") != std::string::npos, "SDP ANNOUNCE: NACK");
    check(text.find("a=fingerprint:sha-256 00:11:22\r\n") != std::string::npos,
          "SDP ANNOUNCE: fingerprint");
    check(text.find("a=candidate:1 1 udp 2122260223 192.168.100.5 49006 typ host\r\n") !=
              std::string::npos,
          "SDP ANNOUNCE: kandydat ICE");
    check(text.find("m=video 5004\r\n") != std::string::npos, "SDP ANNOUNCE: m-line");
}

void test_stun_fingerprint() {
    kobuz::net::StunCredentials credentials{
        "Ab3d", "0123456789012345678901", "abcdefgh47998:Ab3d", "remote-password"};
    std::array<std::uint8_t, 12> transaction{};
    for (std::size_t i = 0; i < transaction.size(); ++i) {
        transaction[i] = static_cast<std::uint8_t>(i + 1);
    }
    const auto message = kobuz::net::build_binding_request(
        credentials, transaction, 0x6e0001ffu, kobuz::net::StunMode::NatOnly);
    check(message.size() > 28, "STUN: niepusty request");
    const std::uint16_t length = static_cast<std::uint16_t>((message[2] << 8) | message[3]);
    check(length == message.size() - 20, "STUN: pole length zgodne z rozmiarem");

    // CRC32 zgodny z referencyjnym przechwytem: liczony bez atrybutu FP,
    // przy length juz uwzgledniajacym FP.
    std::uint32_t crc = 0xffffffffu;
    for (std::size_t i = 0; i + 8 < message.size(); ++i) {
        crc ^= message[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
        }
    }
    const std::uint32_t expected = ~crc ^ 0x5354554eu;
    const std::size_t last = message.size() - 4;
    const std::uint32_t stored = (static_cast<std::uint32_t>(message[last]) << 24) |
                                 (static_cast<std::uint32_t>(message[last + 1]) << 16) |
                                 (static_cast<std::uint32_t>(message[last + 2]) << 8) |
                                 message[last + 3];
    check(stored == expected, "STUN: FINGERPRINT zgodny z CRC32");
}

void test_json() {
    std::string error;
    const auto value = json::parse(
        "{\"session_id\":\"abc\",\"session\":{\"negotiatedStreamProfile\":{\"fps\":60}},"
        "\"rtsps_endpoints\":[\"rtsps://x:322\"],\"flag\":true,\"n\":8.0}", error);
    check(value.has_value(), "JSON: parsuje");
    if (!value) return;
    check(value->find("session_id")->text() == "abc", "JSON: string");
    check(value->find("flag")->boolean() == true, "JSON: bool");
    check(value->find("n")->integer() == 8, "JSON: number");
    check(value->find("session")->find("negotiatedStreamProfile")->find("fps")->integer() == 60,
          "JSON: zagniezdzenie");
    check(value->find("rtsps_endpoints")->items().size() == 1, "JSON: tablica");
    check(!json::parse("{\"a\":}", error).has_value(), "JSON: odrzuca bledny dokument");
}

}  // namespace

void test_nvst_input() {
    // Wektory golden z N3350Now/vendor/opennow-streamer/.../nvst_input.rs:1983-2023
    const auto mouse = input::mouse_relative(24, 24, 0x01861330);
    if (bytes::to_hex(mouse.bytes) !=
        "06022800000000240e0000000000000a07000000001800180000000000000000000000003013860100000000") {
        std::cerr << "  mouse actual(" << mouse.bytes.size() << "): " << bytes::to_hex(mouse.bytes) << '\n';
        check(false, "NVST input: mouse_relative golden 44 B");
    }
    check(mouse.route == input::Route::ControlPartial, "NVST input: mysz na SID 6");
    const auto key_down = input::key(0x41, 1, true, 0x015b15b1);
    if (bytes::to_hex(key_down.bytes) !=
        "060230000000002c0e000000000000120300000000410001000000000000000000000000b1155b0100000000b1155b0100000000") {
        std::cerr << "  key actual(" << key_down.bytes.size() << "): " << bytes::to_hex(key_down.bytes) << '\n';
        check(false, "NVST input: key golden 52 B (Podwojny timestamp)");
    }
    check(key_down.route == input::Route::ControlReliable, "NVST input: klawisz na SID 0");
    check(bytes::to_hex(input::control_keepalive(0)) == "0002040000000000",
          "NVST input: keepalive golden");
    check(media::audio_srtp_selftest() == 0, "Audio SRTP: wektory RFC 3711 B.2/B.3");
    check(net::dtls_prf_selftest() == 0, "DTLS PRF: zgodnosc z mbedtls_ssl_tls_prf");
    const auto afk = input::anti_afk_pulse(0x015b15b1);
    check(afk.size() == 2, "NVST input: anti-AFK to 2 komunikaty (F13 down/up)");
    check(afk[0].size() == 52 && afk[0][16] == 0x03 &&
          afk[0][21] == 0x7c, "NVST input: F13 down (VK 0x7C)");
    check(afk[1][16] == 0x04 && afk[1][21] == 0x7c,
          "NVST input: F13 up (VK 0x7C)");
}

int run_selftest() {
    failures = 0;
    test_nvst_input();
    test_hex();
    test_rtp_and_gs();
    test_red();
    test_hid();
    test_stun_fingerprint();
    test_sdp();
    test_json();
    return failures;
}

}  // namespace kobuz
