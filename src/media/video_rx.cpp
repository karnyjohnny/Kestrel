#include "media/video_rx.h"

#include <algorithm>

namespace kobuz::media {
namespace {

// GameStream wstawia na poczatku SOF wlasy naglowek ramki. Zamiast zgadywac
// jego rozmiar, szukamy pierwszego kodu startu NAL (H.264 Annex B).
std::size_t h264_start(std::span<const std::uint8_t> payload) {
    for (std::size_t i = 0; i + 3 < payload.size(); ++i) {
        if (payload[i] == 0 && payload[i + 1] == 0 && payload[i + 2] == 1) {
            //  00 00 01  oraz  00 00 00 01 - start jest jeden bajt wczesniej.
            if (i > 0 && payload[i - 1] == 0 && i > 1 && payload[i - 2] == 0) return i - 1;
            return i;
        }
    }
    return payload.size();
}

}  // namespace

VideoReceiver::VideoReceiver(AccessUnit on_access_unit)
    : on_access_unit_(std::move(on_access_unit)) {}

void VideoReceiver::flush() {
    if (!collecting_ || current_.empty()) {
        collecting_ = false;
        current_.clear();
        return;
    }
    if (on_access_unit_) on_access_unit_(current_frame_, current_);
    ++frames_;
    collecting_ = false;
    current_.clear();
}

bool VideoReceiver::push(std::span<const std::uint8_t> datagram) {
    ++packets_;
    auto plaintext = srtp_.unprotect(datagram);
    if (!plaintext) return false;
    const auto rtp = wire::parse_rtp(*plaintext);
    if (!rtp) return false;
    if (rtp->payload_type != wire::kVideoPayloadType) return true;  // STUN/RTCP itp.
    if (!rtp->has_gs) return false;
    const auto gs = wire::parse_gs(rtp->gs);
    if (gs.is_fec) {
        ++fec_packets_;
        return true;
    }
    if (gs.sof && collecting_) flush();  // poprzednia ramka nie dostala EOF
    if (gs.sof) {
        collecting_ = true;
        current_frame_ = gs.frame_index;
        current_.clear();
    }
    if (!collecting_) return true;

    const std::size_t offset = gs.sof ? h264_start(rtp->payload) : 0;
    if (offset < rtp->payload.size()) {
        const auto begin = rtp->payload.begin() + static_cast<std::ptrdiff_t>(offset);
        current_.insert(current_.end(), begin, rtp->payload.end());
    }
    if (gs.eof) flush();
    return true;
}

}  // namespace kobuz::media
