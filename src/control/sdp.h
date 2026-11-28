// Minimalny SDP dla RTSPS NVST: parsowanie DESCRIBE i budowa ANNOUNCE.
// Nie uzywamy zadnej biblioteki SDP - format to linie `a=klucz:wartosc`.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace kobuz::sdp {

class Attributes {
public:
    void add_line(std::string_view line);
    std::optional<std::string_view> get(std::string_view key) const noexcept;
    std::uint32_t get_uint(std::string_view key, std::uint32_t fallback = 0) const noexcept;
    bool get_bool(std::string_view key, bool fallback = false) const noexcept;
    std::size_t size() const noexcept { return values_.size(); }

private:
    std::unordered_map<std::string, std::string> values_;
};

// Dane potrzebne do zbudowania ANNOUNCE. Wartosci sa jawne, zeby nic nie
// "wygadywac" z domyslow - wszystko pochodzi z negocjacji albo z logow.
struct AnnounceInput {
    std::uint16_t width = 1280;
    std::uint16_t height = 720;
    std::uint16_t fps = 60;
    std::uint32_t bitrate_kbps = 8000;
    std::uint32_t packet_size = 1280;
    bool enable_nack = true;
    std::uint8_t frame_pacing_mode = 2;
    std::uint8_t bit_depth = 8;
    std::uint8_t chroma_format = 0;
    std::string local_address;
    std::uint16_t client_bundle_port = 49006;
    std::string ice_ufrag;
    std::string ice_password;
    std::string dtls_fingerprint;  // "AA:BB:...", bez prefixu sha-256
    std::string encryption_key_hex;  // tylko do uzycia wewnetrznego, nigdy do logu
    std::uint32_t encryption_key_id = 0;
    bool mic_on_bundle = true;
};

std::string build_announce(const AnnounceInput& input);

}  // namespace kobuz::sdp
