// Odbiornik wideo Mjolnir: SRTP -> RTP/GS -> access unit H.264.
// Nie zapisuje wszystkich pakietow na dysk (inaczej niz sonda).
#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "media/srtp.h"
#include "media/wire.h"

namespace kobuz::media {

class VideoReceiver {
public:
    using AccessUnit = std::function<void(std::uint32_t frame_index,
                                          std::span<const std::uint8_t> annex_b)>;

    explicit VideoReceiver(AccessUnit on_access_unit);

    bool set_material(const SrtpMaterial& material) { return srtp_.set_material(material); }

    // Zwraca false tylko dla pakietow, ktorych nie dalo sie ani zignorowac,
    // ani zlozyc. Statystyki sa inkrementowane dla kazdego datagramu.
    bool push(std::span<const std::uint8_t> datagram);

    std::uint64_t packets() const noexcept { return packets_; }
    std::uint64_t authenticated() const noexcept { return srtp_.authenticated_packets(); }
    std::uint64_t rejected() const noexcept { return srtp_.failed_packets(); }
    std::uint64_t frames() const noexcept { return frames_; }
    std::uint64_t fec_packets() const noexcept { return fec_packets_; }

private:
    void flush();

    SrtpReceiver srtp_;
    AccessUnit on_access_unit_;
    std::vector<std::uint8_t> current_;
    std::uint32_t current_frame_ = 0;
    bool collecting_ = false;
    std::uint64_t packets_ = 0;
    std::uint64_t frames_ = 0;
    std::uint64_t fec_packets_ = 0;
};

}  // namespace kobuz::media
