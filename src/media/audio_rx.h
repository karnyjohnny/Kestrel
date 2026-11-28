// Demux audio z bundle'u: SRTP -> RTP -> RED(RFC 2198) -> Opus.
// Strumień audio idzie RTP na tym samym UDP co DTLS/SCTP, nie przez SCTP.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace kobuz::media {

class AudioPlayer;
struct SrtpMaterial;

struct AudioRxStats {
    std::uint64_t rtp_packets = 0;
    std::uint64_t red_packets = 0;
    std::uint64_t redundant_blocks = 0;
    std::uint64_t opus_frames = 0;
    std::uint64_t srtp_authenticated = 0;
    std::uint64_t srtp_failed = 0;
    std::uint64_t duplicates = 0;
};

class AudioRx {
public:
    AudioRx();
    ~AudioRx();
    AudioRx(const AudioRx&) = delete;
    AudioRx& operator=(const AudioRx&) = delete;

    bool configure(std::span<const std::uint8_t> kmi, std::uint16_t dtls_profile,
                   bool client_active, AudioPlayer& player, std::string& error,
                   std::span<const std::uint8_t> kmi_gcm = {});

    // Dodatkowy kandydat: audio pod kluczem SRTP z ANNOUNCE (wideo).
    bool add_announce_material(const SrtpMaterial& material, std::string& error);

    // Tryb diagnostyczny: nie odszyfrowuj, tylko zrzucaj pierwsze pakiety
    // do pliku do analizy offline — bez dotykania kodu kryptograficznego.
    void configure_dump_only();
    std::size_t dumped_packets() const noexcept;

    // Datagram z socketu bundle'u. Sam decyduje, czy to RTP (v=2).
    void push(std::span<const std::uint8_t> datagram);
    AudioRxStats stats() const;

private:
    struct Impl;
    Impl* impl_;
};

}  // namespace kobuz::media
