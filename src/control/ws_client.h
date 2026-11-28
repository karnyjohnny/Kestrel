// Klient WebSocket nad WinHTTP (systemowy TLS, bez OpenSSL/curl).
// Uzywany do RTSPS GFN: RTSP jest przenoszone w ramkach tekstowych WS.
#pragma once

#include <windows.h>
#include <winhttp.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace kobuz::control {

class WsClient {
public:
    WsClient() noexcept = default;
    ~WsClient();
    WsClient(const WsClient&) = delete;
    WsClient& operator=(const WsClient&) = delete;

    bool connect(std::string_view host, std::uint16_t port, std::string_view path,
                 std::string_view extra_headers, std::string& error, bool secure = true);
    bool send_text(std::string_view text, std::string& error);
    std::optional<std::string> receive_text(std::string& error);
    bool connected() const noexcept { return socket_ != nullptr; }
    void close() noexcept;

private:
    HINTERNET session_ = nullptr;
    HINTERNET connection_ = nullptr;
    HINTERNET request_ = nullptr;
    HINTERNET socket_ = nullptr;  // po upgrade przejmuje wlascicielstwo request_
};

}  // namespace kobuz::control
