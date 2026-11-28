// SRTP dla audio z bundle'u. Klucze pochodza z eksportera DTLS-SRTP
// (RFC 5705/5764), nie z handoffu — handoff to wideo Mjolnir.
// Profil 0x0001 = AES128_CM_HMAC_SHA1_80, 0x0006 = AEAD_AES_256_GCM.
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

class AudioSrtpReceiver {
public:
    AudioSrtpReceiver();
    ~AudioSrtpReceiver();
    AudioSrtpReceiver(const AudioSrtpReceiver&) = delete;
    AudioSrtpReceiver& operator=(const AudioSrtpReceiver&) = delete;

    // kmi — wyexportowane z DTLS; client_active decyduje, ktora polowka
    // (client/server write) uzywamy do odbioru (RFC 5764 §4.2).
    bool set_material(std::span<const std::uint8_t> kmi, std::uint16_t profile,
                      bool client_active, std::string& error,
                      std::size_t tag_override = 0, std::size_t mki_length = 0);

    // Zwraca RTP bez tagu SRTP (naglowek nietkniety).
    std::optional<std::vector<std::uint8_t>> unprotect(
        std::span<const std::uint8_t> datagram, bool verify_tag = true);

    std::uint64_t authenticated_packets() const noexcept { return authenticated_; }
    std::uint64_t failed_packets() const noexcept { return failed_; }
    std::string key_fingerprint() const;  // SHA-256 kluczy, bez tajemnicy
    const std::vector<std::uint8_t>& cipher_key() const { return cipher_key_; }
    const std::vector<std::uint8_t>& session_salt() const { return session_salt_; }

    // Tylko do analizy offline: wymuszenie startowego ROC.
    void set_initial_roc(std::uint32_t roc) { rollover_counter_ = roc; }

    // Pierwszy bajt plaintextu przy zadanym SSRC/ROC (bez zmiany stanu).
    std::optional<std::uint8_t> probe_first_byte(
        std::span<const std::uint8_t> datagram, std::uint32_t ssrc,
        std::uint32_t roc) const;

private:
    enum class Mode { None, AesCmSha1, AesGcm } mode_ = Mode::None;
    std::size_t tag_length_ = 0;
    std::size_t mki_length_ = 0;
    std::size_t cipher_key_length_ = 0;
    std::vector<std::uint8_t> cipher_key_;
    std::vector<std::uint8_t> auth_key_;
    std::vector<std::uint8_t> session_salt_;
    void* cipher_ = nullptr;
    void* hmac_ = nullptr;
    bool have_sequence_ = false;
    std::uint32_t highest_extended_ = 0;
    std::uint32_t rollover_counter_ = 0;
    std::uint64_t authenticated_ = 0;
    std::uint64_t failed_ = 0;
};

// Test z wektorow RFC 3711 B.2/B.3 (zwraca liczbe niepowodzen).
int audio_srtp_selftest();

}  // namespace kobuz::media
