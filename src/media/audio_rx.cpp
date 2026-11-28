#include "media/audio_rx.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <deque>
#include <fstream>
#include <optional>
#include <vector>

#include "media/audio_player.h"
#include "media/audio_srtp.h"
#include "media/srtp.h"
#include "common/debug_log.h"

namespace kobuz::media {
namespace {

constexpr std::uint8_t kOpusPayloadType = 111;
constexpr std::uint8_t kRedPayloadType = 63;
constexpr std::size_t kMaxRedundantBlocks = 8;
constexpr std::size_t kMaxOpusBytes = 1275;

struct RedBlock {
    std::uint16_t timestamp_offset = 0;
    std::vector<std::uint8_t> payload;
};

// RFC 2198: naglowki blokow redundantnych (4 B) + jeden naglowek
// pierwotny (1 B), potem dane w tej samej kolejnosci.
bool parse_red(std::span<const std::uint8_t> payload,
               std::vector<RedBlock>& redundant,
               std::vector<std::uint8_t>& primary) {
    std::size_t offset = 0;
    std::size_t header_offset = 0;
    std::vector<std::pair<std::uint16_t, std::size_t>> headers;
    while (header_offset < payload.size()) {
        const std::uint8_t header = payload[header_offset];
        const std::uint8_t payload_type = header & 0x7f;
        if ((header & 0x80) == 0) {
            if (payload_type != kOpusPayloadType) return false;
            break;  // pierwotny
        }
        if (payload_type != kOpusPayloadType || headers.size() >= kMaxRedundantBlocks ||
            header_offset + 4 > payload.size()) {
            return false;
        }
        const std::uint16_t timestamp_offset =
            (static_cast<std::uint16_t>(payload[header_offset + 1]) << 6) |
            (static_cast<std::uint16_t>(payload[header_offset + 2]) >> 2);
        const std::size_t length =
            (static_cast<std::size_t>(payload[header_offset + 2] & 0x03) << 8) |
            static_cast<std::size_t>(payload[header_offset + 3]);
        if (length == 0 || length > kMaxOpusBytes) return false;
        headers.emplace_back(timestamp_offset, length);
        header_offset += 4;
    }
    if (header_offset >= payload.size() || headers.empty()) return false;
    offset = header_offset + 1;  // +1 za naglowek pierwotny
    std::size_t total_redundant = 0;
    for (const auto& [_, length] : headers) total_redundant += length;
    if (offset + total_redundant > payload.size()) return false;
    // GFN (inaczej niz RFC 2198) umieszcza dane redundantne PO danych
    // pierwotnych — primary to srodkowy fragment, nie koncowka.
    const std::size_t primary_end = payload.size() - total_redundant;
    if (primary_end <= offset || primary_end - offset > kMaxOpusBytes) return false;
    primary.assign(payload.begin() + static_cast<std::ptrdiff_t>(offset),
                   payload.begin() + static_cast<std::ptrdiff_t>(primary_end));
    redundant.clear();
    std::size_t block_offset = primary_end;
    for (const auto& [timestamp_offset, length] : headers) {
        redundant.push_back({timestamp_offset,
                             std::vector<std::uint8_t>(payload.begin() + static_cast<std::ptrdiff_t>(block_offset),
                                                       payload.begin() + static_cast<std::ptrdiff_t>(block_offset + length))});
        block_offset += length;
    }
    return true;
}

std::uint16_t be16(const std::uint8_t* data) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8) | data[1]);
}

std::uint32_t be32(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24) |
           (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) |
           static_cast<std::uint32_t>(data[3]);
}

}  // namespace

struct Candidate {
    std::string label;
    AudioSrtpReceiver receiver;
    SrtpReceiver announce_receiver;
    bool use_announce = false;
    std::uint64_t ok = 0;
    std::uint64_t fail = 0;

    std::optional<std::vector<std::uint8_t>> unprotect(
        std::span<const std::uint8_t> datagram) {
        return use_announce ? announce_receiver.unprotect(datagram)
                            : receiver.unprotect(datagram);
    }
};

constexpr std::uint64_t kImplMagic = 0xA0D10CAB'5EED'0001ull;

struct AudioRx::Impl {
    std::uint64_t magic = kImplMagic;
    std::deque<Candidate> candidates;
    std::size_t active = 0;
    AudioPlayer* player = nullptr;
    bool have_sequence = false;
    std::uint16_t last_sequence = 0;
    bool dump_only = false;
    std::size_t dumped = 0;
    AudioRxStats stats;
    std::uint64_t header_logs = 0;
    std::chrono::steady_clock::time_point next_candidate_report{};
};

AudioRx::AudioRx() : impl_(new Impl()) {
    KLOG("audio", "AudioRx ctor this=" << std::hex << reinterpret_cast<std::uintptr_t>(this)
         << " impl=" << reinterpret_cast<std::uintptr_t>(impl_) << std::dec);
}
AudioRx::~AudioRx() {
    if (impl_) impl_->magic = 0;
    KLOG("audio", "AudioRx dtor this=" << std::hex << reinterpret_cast<std::uintptr_t>(this)
         << std::dec);
    delete impl_;
}

bool AudioRx::configure(std::span<const std::uint8_t> kmi, std::uint16_t dtls_profile,
                        bool client_active, AudioPlayer& player, std::string& error,
                        std::span<const std::uint8_t> kmi_gcm) {
    // Dwie polowki KMI sa probowane rownolegle: aktywna (server-write)
    // i alternatywna (client-write). Dzieki temu jedna sesja live mowi,
    // czy problem lezy w wyborze polowki, czy w samym eksporterze.
    impl_->candidates.clear();
    { std::ofstream cleared("kobuz_debug/audio_rtp_probe.bin", std::ios::binary); }
    // RFC 7714 przypisuje AEAD_AES_256_GCM do 0x0008; mbedTLS nazywa ten
    // sam suite 0x0006 — naszReceiver rozpoznaje 0x0006.
    if (dtls_profile == 0x0008) dtls_profile = 0x0006;
    const bool sides[] = {true, false};
    for (bool active_side : sides) {
        impl_->candidates.emplace_back();  // AudioSrtpReceiver nie jest ruchomy
        auto& candidate = impl_->candidates.back();
        if (!candidate.receiver.set_material(kmi, dtls_profile, active_side, error)) {
            return false;
        }
        candidate.label = active_side ? "server-half" : "client-half";
    }
    // Serwer moze szyfrowac audio AEAD_AES_256_GCM nawet gdy mbedTLS
    // zglosil profil 0x0001 — probujemy rowniez 88 B KMI z tego samego
    // eksportera (dlugosc nie jest czescia negocjacji).
    if (kmi_gcm.size() == 88) {
        for (bool active_side : sides) {
            impl_->candidates.emplace_back();
            auto& candidate = impl_->candidates.back();
            if (!candidate.receiver.set_material(kmi_gcm, 0x0006, active_side, error)) {
                return false;
            }
            candidate.label = active_side ? "gcm/server-half" : "gcm/client-half";
        }
    }
    impl_->active = client_active ? 0 : 1;
    impl_->player = &player;
    impl_->have_sequence = false;
    impl_->last_sequence = 0;
    impl_->next_candidate_report = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    KLOG("audio", "KMI probe: obie polowki, profil=0x" << std::hex << dtls_profile << std::dec
         << " KMI=" << kmi.size() << " B this="
         << reinterpret_cast<std::uintptr_t>(this) << " impl="
         << reinterpret_cast<std::uintptr_t>(impl_));
    return true;
}

bool AudioRx::add_announce_material(const SrtpMaterial& material, std::string& error) {
    impl_->candidates.emplace_back();
    auto& candidate = impl_->candidates.back();
    if (!candidate.announce_receiver.set_material(material)) {
        error = "Nie udalo sie ustawic klucza SRTP z ANNOUNCE";
        return false;
    }
    candidate.use_announce = true;
    candidate.label = "announce/GCM8";
    return true;
}

void AudioRx::configure_dump_only() {
    impl_->candidates.clear();
    impl_->dump_only = true;
    impl_->dumped = 0;
    { std::ofstream cleared("kobuz_debug/audio_rtp_probe.bin", std::ios::binary); }
    KLOG("audio", "Tryb dump-only: zbieram 8 pakietow RTP do analizy offline");
}

std::size_t AudioRx::dumped_packets() const noexcept { return impl_->dumped; }

void AudioRx::push(std::span<const std::uint8_t> datagram) {
    if (!impl_ || impl_->magic != kImplMagic) {
        KLOG("audio", "PUSH BLAD: this=" << std::hex << reinterpret_cast<std::uintptr_t>(this)
             << " impl=" << reinterpret_cast<std::uintptr_t>(impl_) << std::dec);
        return;
    }
    // RTP v2 (0b10xxxxxx); DTLS to 20..63, STUN zaczyna sie od 0x00/0x01.
    if (datagram.size() < 12 || (datagram[0] >> 6) != 2) return;
    const std::uint8_t payload_type = datagram[1] & 0x7f;
    if (payload_type != kOpusPayloadType && payload_type != kRedPayloadType) return;
    if (impl_->dump_only) {
        if (impl_->dumped >= 8) return;
        ++impl_->dumped;
        std::ofstream dump("kobuz_debug/audio_rtp_probe.bin",
                           std::ios::binary | std::ios::app);
        if (dump) {
            const std::uint16_t length = static_cast<std::uint16_t>(datagram.size());
            dump.write(reinterpret_cast<const char*>(&length), sizeof(length));
            dump.write(reinterpret_cast<const char*>(datagram.data()),
                       static_cast<std::streamsize>(datagram.size()));
        }
        return;
    }
    const auto report_time = std::chrono::steady_clock::now();
    if (report_time >= impl_->next_candidate_report) {
        impl_->next_candidate_report = report_time + std::chrono::seconds(5);
        for (const auto& candidate : impl_->candidates) {
            KLOG("audio", "KMI probe " << candidate.label << " ok=" << candidate.ok
                 << " fail=" << candidate.fail);
        }
    }
    std::optional<std::vector<std::uint8_t>> plaintext;
    for (std::size_t i = 0; i < impl_->candidates.size(); ++i) {
        auto attempt = impl_->candidates[i].unprotect(datagram);
        if (attempt) {
            ++impl_->candidates[i].ok;
            if (!plaintext) plaintext = std::move(attempt);
        } else {
            ++impl_->candidates[i].fail;
        }
    }
    if (!plaintext) {
        if (impl_->header_logs < 4) {
            ++impl_->header_logs;
            std::string header;
            for (std::size_t i = 0; i < std::min<std::size_t>(datagram.size(), 24); ++i) {
                char byte_text[4]{};
                std::snprintf(byte_text, sizeof(byte_text), "%02x ", datagram[i]);
                header += byte_text;
            }
            KLOG("audio", "RTP FAIL pt=" << static_cast<unsigned>(payload_type)
                 << " seq=" << be16(datagram.data() + 2)
                 << " ssrc=" << std::hex << be32(datagram.data() + 4) << std::dec
                 << " bytes=" << datagram.size() << " head=" << header);
            // Zrzut do analizy offline: dlugosc (2 B) + surowy datagram.
            std::ofstream dump("kobuz_debug/audio_rtp_probe.bin",
                               std::ios::binary | std::ios::app);
            if (dump) {
                const std::uint16_t length = static_cast<std::uint16_t>(datagram.size());
                dump.write(reinterpret_cast<const char*>(&length), sizeof(length));
                dump.write(reinterpret_cast<const char*>(datagram.data()),
                           static_cast<std::streamsize>(datagram.size()));
            }
        }
        return;
    }
    ++impl_->stats.rtp_packets;
    const std::uint16_t sequence = be16(datagram.data() + 2);
    const std::uint32_t timestamp = be32(datagram.data() + 4);
    std::uint16_t gap = 0;
    if (impl_->have_sequence) {
        const std::int16_t distance = static_cast<std::int16_t>(sequence - impl_->last_sequence);
        if (distance <= 0) {
            ++impl_->stats.duplicates;
            return;
        }
        gap = static_cast<std::uint16_t>(distance - 1);
    }
    impl_->have_sequence = true;
    impl_->last_sequence = sequence;

    std::size_t offset = 12 + static_cast<std::size_t>(datagram[0] & 0x0f) * 4;
    if ((datagram[0] & 0x10) != 0) {
        if (plaintext->size() < offset + 4) return;
        offset += 4 + static_cast<std::size_t>(be16(datagram.data() + offset + 2)) * 4;
    }
    if (offset >= plaintext->size()) return;
    const auto payload = std::span<const std::uint8_t>(plaintext->data() + offset,
                                                       plaintext->size() - offset);

    if (payload_type == kOpusPayloadType) {
        impl_->player->submit(timestamp, std::vector<std::uint8_t>(payload.begin(), payload.end()));
        ++impl_->stats.opus_frames;
        return;
    }
    std::vector<RedBlock> redundant;
    std::vector<std::uint8_t> primary;
    if (!parse_red(payload, redundant, primary)) return;
    ++impl_->stats.red_packets;

    // Brakujace pakiety uzupelniamy najstarszymi z dostepnych blokow
    // redundantnych (to najblizsze poprzednie pakiety), potem pierwotny.
    const std::size_t recover = std::min<std::size_t>(gap, redundant.size());
    const std::size_t first = redundant.size() - recover;
    for (std::size_t i = first; i < redundant.size(); ++i) {
        impl_->player->submit(timestamp - redundant[i].timestamp_offset, redundant[i].payload);
        ++impl_->stats.opus_frames;
        ++impl_->stats.redundant_blocks;
    }
    impl_->player->submit(timestamp, std::move(primary));
    ++impl_->stats.opus_frames;
}

AudioRxStats AudioRx::stats() const {
    AudioRxStats result = impl_->stats;
    result.srtp_authenticated = impl_->candidates.empty() ? 0
        : impl_->candidates[impl_->active].receiver.authenticated_packets();
    result.srtp_failed = impl_->candidates.empty() ? 0
        : impl_->candidates[impl_->active].receiver.failed_packets();
    return result;
}

}  // namespace kobuz::media
