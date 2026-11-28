// Odbiorca SRTP dla Mjolnira: AEAD_AES_256_GCM_8 (libsrtp policy _8).
// Wyprowadzenie kluczy i IV zgodne z OpenNOW/nvst.rs (RFC 3711/7714).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace kobuz::media {

struct SrtpMaterial {
    std::array<std::uint8_t, 32> master_key{};
    std::array<std::uint8_t, 12> master_salt{};
};

class SrtpReceiver {
public:
    ~SrtpReceiver();
    SrtpReceiver();
    SrtpReceiver(const SrtpReceiver&) = delete;
    SrtpReceiver& operator=(const SrtpReceiver&) = delete;

    bool set_material(const SrtpMaterial& material);

    // Zwraca odszyfrowany datagram (naglowek RTP nietkniety, bez tagu GCM).
    // verify_tag=false tylko do analizy zrzutu: CSV zapisuje pierwsze 256 B
    // datagramu, wiec tag GCM z konca pakietu tam nie istnieje.
    std::optional<std::vector<std::uint8_t>> unprotect(
        std::span<const std::uint8_t> datagram, bool verify_tag = true);

    std::uint64_t authenticated_packets() const noexcept { return authenticated_; }
    std::uint64_t failed_packets() const noexcept { return failed_; }

    // SHA-256(klucz_sesyjny || salt_sesyjny) — do porownania implementacji,
    // nie ujawnia samego klucza.
    std::string key_fingerprint() const;

private:
    void* cipher_ = nullptr;  // mbedtls_gcm_context (nie wycieka do naglowka)
    std::array<std::uint8_t, 32> encryption_key_{};
    std::array<std::uint8_t, 12> session_salt_{};
    bool ready_ = false;
    bool have_sequence_ = false;
    std::uint16_t highest_sequence_ = 0;  // zachowane dla kompatybilności
    std::uint32_t highest_extended_ = 0;  // ROC<<16 | seq — poprawne zawijanie
    std::uint32_t rollover_counter_ = 0;
    std::uint64_t authenticated_ = 0;
    std::uint64_t failed_ = 0;
};

// Helpers do testow i do generowania klucza wysylanego w ANNOUNCE.
bool hex_to_material(std::string_view key_hex, std::string_view salt_hex, SrtpMaterial& out);
std::string material_to_key_hex(const SrtpMaterial& material);  // 64 wielkie heksy
std::uint32_t material_key_id(const SrtpMaterial& material);   // == SSRC wideo

// Losowy material: 32 B klucza, 4 B key_id; salt = 8*00 || key_id (BE).
// Regula wyprowadzona z 09_nvst_handoff.json (salt kocowka == ssrc == keyId).
SrtpMaterial generate_material();

}  // namespace kobuz::media
