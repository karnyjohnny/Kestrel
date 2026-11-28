#include "session/config.h"

#include <sstream>

namespace kobuz {

std::string describe(const SessionConfig& c) {
    std::ostringstream out;
    out << "Sesja: " << c.session_id << '\n'
        << "Gra/urzadzenie: " << c.device_id << '\n'
        << "Sygnalizacja: " << c.wss_endpoint << " | " << c.rtsps_endpoint << '\n'
        << "Peer: " << c.peer_ip << ':' << c.peer_video_port << '-' << c.peer_video_port_end
        << " (audio " << c.peer_bundle_port << ")\n"
        << "Porty lokalne: wideo/mjolnir=" << c.mjolnir_port
        << " bundle=" << c.bundle_port << '\n'
        << "Wideo: " << c.codec << ' ' << c.width << 'x' << c.height << '@' << c.fps
        << " " << c.color_quality << ", " << c.max_bitrate_kbps << " kbps, PT=" 
        << static_cast<int>(c.video_payload_type) << '\n'
        << "Audio: Opus PT=" << static_cast<int>(c.audio_payload_type)
        << " RED PT=" << static_cast<int>(c.red_payload_type) << ' '
        << c.audio_clock_hz << " Hz/" << static_cast<int>(c.audio_channels) << "ch\n"
        << "SRTP: " << c.srtp_profile << " (material "
        << (c.has_srtp_key ? "obecny" : "brak") << ")\n"
        << "MTU pakietu: " << c.packet_size << " B, reorder window "
        << c.reorder_window_packets << " pakietow";
    return out.str();
}

}  // namespace kobuz
