#include "control/rtsp.h"

#include <algorithm>
#include <charconv>
#include <cctype>

namespace kobuz::control {
namespace {

std::string trim(std::string_view text) {
    std::size_t first = 0;
    std::size_t last = text.size();
    while (first < last && std::isspace(static_cast<unsigned char>(text[first]))) ++first;
    while (last > first && std::isspace(static_cast<unsigned char>(text[last - 1]))) --last;
    return std::string(text.substr(first, last - first));
}

std::string to_lower(std::string_view text) {
    std::string result(text);
    std::transform(result.begin(), result.end(), result.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return result;
}

RtspResponse parse_response(std::string_view text) {
    RtspResponse response;
    response.raw = std::string(text);
    const std::size_t header_end = text.find("\r\n\r\n");
    const std::size_t headers_size = header_end == std::string_view::npos ? text.size() : header_end;
    if (header_end != std::string_view::npos) response.body = std::string(text.substr(header_end + 4));

    const std::size_t first_end = text.find("\r\n");
    if (first_end != std::string_view::npos && first_end <= headers_size) {
        const auto line = text.substr(0, first_end);
        const std::size_t space = line.find(' ');
        if (space != std::string_view::npos) {
            unsigned status = 0;
            const auto number = line.substr(space + 1);
            const auto [end, error] =
                std::from_chars(number.data(), number.data() + number.size(), status);
            if (error == std::errc{}) {
                response.status = status;
                const std::size_t reason_start = line.find(' ', space + 1);
                if (reason_start != std::string_view::npos) {
                    response.reason = trim(line.substr(reason_start + 1));
                }
            }
        }
    }
    return response;
}

}  // namespace

std::string RtspResponse::header(std::string_view name) const {
    const std::string wanted = to_lower(name);
    std::size_t line_start = 0;
    const std::size_t header_end = raw.find("\r\n\r\n");
    const std::string_view headers = std::string_view(raw).substr(
        0, header_end == std::string::npos ? raw.size() : header_end);
    while (line_start <= headers.size()) {
        const std::size_t line_end = headers.find("\r\n", line_start);
        const auto line = headers.substr(line_start, line_end == std::string_view::npos
                                                        ? std::string_view::npos
                                                        : line_end - line_start);
        const std::size_t colon = line.find(':');
        if (colon != std::string_view::npos && to_lower(line.substr(0, colon)) == wanted) {
            return trim(line.substr(colon + 1));
        }
        if (line_end == std::string_view::npos) break;
        line_start = line_end + 2;
    }
    return {};
}

bool RtspClient::connect(std::string_view host, std::uint16_t port, std::string_view path,
                         std::string& error, bool secure) {
    // Potwierdzone w nvst_rtsp.rs: handshake WS musi miec x-nv-sessionid.
    const std::string headers = "x-nv-sessionid: " + session_id_ + "\r\nContent-Length: 0\r\n";
    return ws_.connect(host, port, path, headers, error, secure);
}

RtspResponse RtspClient::request(std::string_view method, std::string_view url,
                                 std::string_view extra_headers, std::string_view body,
                                 std::string& error, std::string_view request_target) {
    const unsigned cseq = ++cseq_;
    const std::string_view target = request_target.empty() ? url : request_target;
    std::string message;
    message.append(method).append(" ").append(target).append(" RTSP/1.0\r\n");
    message.append("CSeq: ").append(std::to_string(cseq)).append("\r\n");
    message.append("Request-Id: ").append(std::to_string(cseq)).append("\r\n");
    message.append("X-GS-Version: 14.2\r\n");
    const std::size_t scheme_end = url.find("://");
    const std::size_t host_start = scheme_end == std::string_view::npos ? 0 : scheme_end + 3;
    const std::size_t host_end = url.find('/', host_start);
    message.append("Host: ").append(url.substr(host_start, host_end == std::string_view::npos
                                                               ? std::string_view::npos
                                                               : host_end - host_start)).append("\r\n");
    message.append("x-nv-sessionid: ").append(session_id_).append("\r\n");
    if (!session_header_.empty()) message.append("Session: ").append(session_header_).append("\r\n");
    message.append(extra_headers);
    if (!body.empty()) {
        message.append("Content-Type: application/sdp\r\n");
        message.append("Content-Length: ").append(std::to_string(body.size())).append("\r\n");
    }
    message.append("\r\n");
    message.append(body);

    if (!ws_.send_text(message, error)) return {};

    const std::string expected = "CSeq: " + std::to_string(cseq);
    for (int attempt = 0; attempt < 32; ++attempt) {
        auto frame = ws_.receive_text(error);
        if (!frame) return {};
        if (frame->find(expected) == std::string::npos) continue;  // X_NV_EVENT itd.
        RtspResponse response = parse_response(*frame);
        if (response.status == 0) {
            error = "Niepoprawna odpowiedz RTSP: " + *frame;
            return {};
        }
        if (method == "SETUP" && response.status == 200) {
            session_header_ = response.header("Session");
            ping_payload_ = response.header("X-Nv-Ping-Payload");
            ping_version_ = response.header("x-nv-ping");
        }
        return response;
    }
    error = "Nie otrzymano odpowiedzi na CSeq " + std::to_string(cseq);
    return {};
}

RtspResponse RtspClient::options(std::string_view url, std::string& error) {
    return request("OPTIONS", url, "", "", error);
}

RtspResponse RtspClient::describe(std::string_view url, std::string& error) {
    return request("DESCRIBE", url,
                   "Accept: application/sdp\r\n"
                   "x-nv-abtesting: 2\r\n",
                   "", error);
}

RtspResponse RtspClient::setup(std::string_view url, std::string_view stream_id,
                               std::string& error) {
    // W logach: `SETUP streamid=video/0/0 RTSP/1.0`, bez pelnego URL w linii.
    return request("SETUP", url, "x-nv-ping: 6\r\nTransport: \r\n", "",
                   error, std::string("streamid=").append(stream_id));
}

RtspResponse RtspClient::setup(std::string_view url, std::string_view stream_id,
                               std::uint16_t video_port, std::uint16_t bundle_port,
                               std::string& error) {
    const std::string transport = "unicast;X-GS-ClientPort=" +
        std::to_string(video_port) + "-" + std::to_string(bundle_port);
    return request("SETUP", url, "x-nv-ping: 6\r\nTransport: " + transport + "\r\n", "",
                   error, std::string("streamid=").append(stream_id));
}

RtspResponse RtspClient::announce(std::string_view url, std::string_view sdp,
                                  std::string& error) {
    return request("ANNOUNCE", url, "", sdp, error);
}

RtspResponse RtspClient::play(std::string_view url, std::string& error) {
    return request("PLAY", url, "", "", error);
}

RtspResponse RtspClient::get_parameter(std::string_view url, std::string& error) {
    return request("GET_PARAMETER", url, "", "", error);
}

RtspResponse RtspClient::teardown(std::string_view url, std::string& error) {
    return request("TEARDOWN", url, "", "", error);
}

}  // namespace kobuz::control
