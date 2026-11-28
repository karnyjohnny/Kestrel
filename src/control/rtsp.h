// RTSP/1.0 przenoszone w ramkach tekstowych WebSocket (RTSPS GFN).
// Odpowiedzi moga zawierac rowniez zdarzenia X_NV_EVENT - czekamy na CSeq.
#pragma once

#include "control/ws_client.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace kobuz::control {

struct RtspResponse {
    unsigned status = 0;
    std::string reason;
    std::string body;
    std::string raw;

    std::string header(std::string_view name) const;
};

class RtspClient {
public:
    explicit RtspClient(std::string session_id) : session_id_(std::move(session_id)) {}

    bool connect(std::string_view host, std::uint16_t port, std::string_view path,
                 std::string& error, bool secure = true);
    bool connected() const noexcept { return ws_.connected(); }

    RtspResponse options(std::string_view url, std::string& error);
    RtspResponse describe(std::string_view url, std::string& error);
    RtspResponse setup(std::string_view url, std::string_view stream_id, std::string& error);
    RtspResponse setup(std::string_view url, std::string_view stream_id,
                       std::uint16_t video_port, std::uint16_t bundle_port,
                       std::string& error);
    RtspResponse announce(std::string_view url, std::string_view sdp, std::string& error);
    RtspResponse play(std::string_view url, std::string& error);
    RtspResponse get_parameter(std::string_view url, std::string& error);
    RtspResponse teardown(std::string_view url, std::string& error);

    const std::string& session_header() const noexcept { return session_header_; }
    const std::string& ping_payload() const noexcept { return ping_payload_; }
    const std::string& ping_version() const noexcept { return ping_version_; }

private:
    RtspResponse request(std::string_view method, std::string_view url,
                         std::string_view extra_headers, std::string_view body,
                         std::string& error, std::string_view request_target = {});

    WsClient ws_;
    std::string session_id_;
    std::string session_header_;
    std::string ping_payload_;
    std::string ping_version_;
    unsigned cseq_ = 0;
};

}  // namespace kobuz::control
