#include "control/ws_client.h"

#include <array>
#include <bcrypt.h>
#include <span>

namespace kobuz::control {
namespace {

std::wstring wide(std::string_view text) {
    if (text.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                           static_cast<int>(text.size()), nullptr, 0);
    std::wstring result(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        result.data(), length);
    return result;
}

std::string base64(std::span<const std::uint8_t> input) {
    static constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((input.size() + 2) / 3) * 4);
    for (std::size_t i = 0; i < input.size(); i += 3) {
        const std::uint32_t group = (static_cast<std::uint32_t>(input[i]) << 16) |
                                   ((i + 1 < input.size() ? static_cast<std::uint32_t>(input[i + 1]) : 0) << 8) |
                                   (i + 2 < input.size() ? static_cast<std::uint32_t>(input[i + 2]) : 0);
        out.push_back(alphabet[(group >> 18) & 0x3f]);
        out.push_back(alphabet[(group >> 12) & 0x3f]);
        out.push_back(i + 1 < input.size() ? alphabet[(group >> 6) & 0x3f] : '=');
        out.push_back(i + 2 < input.size() ? alphabet[group & 0x3f] : '=');
    }
    return out;
}

std::string websocket_key() {
    std::array<std::uint8_t, 16> random{};
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, random.data(),
                                        static_cast<ULONG>(random.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        return {};
    }
    return base64(random);
}

std::string winhttp_error(std::string_view what, DWORD code) {
    return std::string(what) + ": WinHTTP blad " + std::to_string(code);
}

}  // namespace

WsClient::~WsClient() { close(); }

void WsClient::close() noexcept {
    if (socket_) {
        WinHttpWebSocketClose(socket_, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS,
                              nullptr, 0);
        WinHttpCloseHandle(socket_);
        socket_ = nullptr;
        request_ = nullptr;  // upgrade przejal wlascicielstwo
    }
    if (request_) { WinHttpCloseHandle(request_); request_ = nullptr; }
    if (connection_) { WinHttpCloseHandle(connection_); connection_ = nullptr; }
    if (session_) { WinHttpCloseHandle(session_); session_ = nullptr; }
}

bool WsClient::connect(std::string_view host, std::uint16_t port, std::string_view path,
                       std::string_view extra_headers, std::string& error, bool secure) {
    close();
    // Bez proxy: systemowe proxy mogloby przechwycic RTSPS i zepsuc handshake.
    session_ = WinHttpOpen(L"kobuz/0.1", WINHTTP_ACCESS_TYPE_NO_PROXY,
                           WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session_) {
        error = "WinHttpOpen nie udal sie";
        return false;
    }
    (void)WinHttpSetTimeouts(session_, 30000, 30000, 30000, 15000);

    connection_ = WinHttpConnect(session_, wide(host).c_str(), port, 0);
    if (!connection_) {
        error = winhttp_error("WinHttpConnect", GetLastError());
        close();
        return false;
    }
    const std::wstring wide_path = wide(path);
    request_ = WinHttpOpenRequest(connection_, L"GET", wide_path.c_str(), nullptr,
                                  WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                  secure ? WINHTTP_FLAG_SECURE : 0);
    if (!request_) {
        error = winhttp_error("WinHttpOpenRequest", GetLastError());
        close();
        return false;
    }
    if (!WinHttpSetOption(request_, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0)) {
        error = winhttp_error("WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET", GetLastError());
        close();
        return false;
    }
    const std::string key = websocket_key();
    if (key.empty()) {
        error = "Nie udalo sie wygenerowac klucza WebSocket";
        close();
        return false;
    }
    std::string headers =
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Version: 13\r\n"
        "Sec-WebSocket-Key: " + key + "\r\n";
    headers.append(extra_headers);

    if (!WinHttpSendRequest(request_, wide(headers).c_str(), static_cast<DWORD>(headers.size()),
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        error = winhttp_error("WinHttpSendRequest", GetLastError());
        close();
        return false;
    }
    if (!WinHttpReceiveResponse(request_, nullptr)) {
        error = winhttp_error("WinHttpReceiveResponse", GetLastError());
        close();
        return false;
    }
    DWORD status = 0;
    DWORD status_size = sizeof(status);
    if (!WinHttpQueryHeaders(request_,
                             WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                             WINHTTP_NO_HEADER_INDEX)) {
        error = winhttp_error("WinHttpQueryHeaders(status)", GetLastError());
        close();
        return false;
    }
    if (status != 101) {
        error = "WebSocket upgrade odrzucony, HTTP " + std::to_string(status);
        close();
        return false;
    }
    socket_ = WinHttpWebSocketCompleteUpgrade(request_, 0);
    if (!socket_) {
        error = winhttp_error("WinHttpWebSocketCompleteUpgrade", GetLastError());
        close();
        return false;
    }
    request_ = nullptr;
    return true;
}

bool WsClient::send_text(std::string_view text, std::string& error) {
    if (!socket_) {
        error = "WebSocket nie jest polaczony";
        return false;
    }
    const DWORD result = WinHttpWebSocketSend(
        socket_, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
        const_cast<void*>(static_cast<const void*>(text.data())),
        static_cast<DWORD>(text.size()));
    if (result != 0) {
        error = winhttp_error("WinHttpWebSocketSend", result);
        return false;
    }
    return true;
}

std::optional<std::string> WsClient::receive_text(std::string& error) {
    if (!socket_) {
        error = "WebSocket nie jest polaczony";
        return std::nullopt;
    }
    std::string message;
    std::array<char, 8192> buffer{};
    while (true) {
        DWORD received = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE type{};
        const DWORD result = WinHttpWebSocketReceive(socket_, buffer.data(),
                                                     static_cast<DWORD>(buffer.size()),
                                                     &received, &type);
        if (result != 0) {
            error = winhttp_error("WinHttpWebSocketReceive", result);
            return std::nullopt;
        }
        if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
            error = "Serwer zamknal WebSocket";
            return std::nullopt;
        }
        if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE ||
            type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE) {
            message.append(buffer.data(), received);
            if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) return message;
        }
        // Ramki kontrolne sa obslugiwane przez WinHTTP; ignorujemy je.
    }
}

}  // namespace kobuz::control
