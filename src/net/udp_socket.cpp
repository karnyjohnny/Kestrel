#include "net/udp_socket.h"

#include <algorithm>

namespace kobuz::net {
namespace {

std::string win_error(int code) {
    char* text = nullptr;
    FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                       FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, static_cast<DWORD>(code), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                   reinterpret_cast<LPSTR>(&text), 0, nullptr);
    std::string result = text ? text : "nieznany blad Winsock";
    if (text) LocalFree(text);
    while (!result.empty() && (result.back() == '\r' || result.back() == '\n')) result.pop_back();
    return result + " (kod " + std::to_string(code) + ")";
}

}  // namespace

bool init_winsock(std::string& error) {
    static bool initialized = false;
    if (initialized) return true;
    WSADATA data{};
    const int result = WSAStartup(MAKEWORD(2, 2), &data);
    if (result != 0) {
        error = "WSAStartup: " + win_error(result);
        return false;
    }
    initialized = true;
    return true;
}

UdpSocket::~UdpSocket() { close(); }

UdpSocket::UdpSocket(UdpSocket&& other) noexcept
    : socket_(other.socket_), port_(other.port_) {
    other.socket_ = INVALID_SOCKET;
    other.port_ = 0;
}

UdpSocket& UdpSocket::operator=(UdpSocket&& other) noexcept {
    if (this != &other) {
        close();
        socket_ = other.socket_;
        port_ = other.port_;
        other.socket_ = INVALID_SOCKET;
        other.port_ = 0;
    }
    return *this;
}

void UdpSocket::close() noexcept {
    if (socket_ != INVALID_SOCKET) {
        closesocket(socket_);
        socket_ = INVALID_SOCKET;
    }
    port_ = 0;
}

bool UdpSocket::reserve(std::uint16_t port, std::string& error) {
    std::string init_error;
    if (!init_winsock(init_error)) {
        error = init_error;
        return false;
    }
    socket_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket_ == INVALID_SOCKET) {
        error = "socket: " + win_error(WSAGetLastError());
        return false;
    }
    // SO_EXCLUSIVEADDRUSE jest atomowym testem dostepnosci portu;
    // SO_REUSEADDR pozwolilby na dwuznaczna dostawe pakietow.
    BOOL exclusive = TRUE;
    if (setsockopt(socket_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                   reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) == SOCKET_ERROR) {
        error = "SO_EXCLUSIVEADDRUSE: " + win_error(WSAGetLastError());
        close();
        return false;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(port);
    if (::bind(socket_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) ==
        SOCKET_ERROR) {
        error = "bind " + std::to_string(port) + ": " + win_error(WSAGetLastError());
        close();
        return false;
    }
    u_long nonblocking = 1;
    if (ioctlsocket(socket_, FIONBIO, &nonblocking) == SOCKET_ERROR) {
        error = "ioctlsocket: " + win_error(WSAGetLastError());
        close();
        return false;
    }
    port_ = port;
    return true;
}

std::optional<UdpSocket::Datagram> UdpSocket::receive(std::string& error) {
    if (!is_open()) {
        error = "socket nie jest otwarty";
        return std::nullopt;
    }
    std::vector<std::uint8_t> buffer(2048);
    sockaddr_in from{};
    int from_length = sizeof(from);
    const int received = recvfrom(socket_, reinterpret_cast<char*>(buffer.data()),
                                  static_cast<int>(buffer.size()), 0,
                                  reinterpret_cast<sockaddr*>(&from), &from_length);
    if (received == SOCKET_ERROR) {
        const int code = WSAGetLastError();
        if (code == WSAEWOULDBLOCK) return std::nullopt;  // brak danych to nie blad
        error = "recvfrom: " + win_error(code);
        return std::nullopt;
    }
    buffer.resize(static_cast<std::size_t>(received));
    return Datagram{std::move(buffer), from};
}

bool UdpSocket::send_to(const sockaddr_in& target, std::span<const std::uint8_t> payload,
                        std::string& error) {
    const int sent = sendto(socket_, reinterpret_cast<const char*>(payload.data()),
                            static_cast<int>(payload.size()), 0,
                            reinterpret_cast<const sockaddr*>(&target), sizeof(target));
    if (sent == SOCKET_ERROR) {
        error = "sendto: " + win_error(WSAGetLastError());
        return false;
    }
    if (static_cast<std::size_t>(sent) != payload.size()) {
        error = "sendto: wysłano " + std::to_string(sent) + " z " +
                std::to_string(payload.size()) + " bajtow";
        return false;
    }
    return true;
}

sockaddr_in endpoint(std::string_view host, std::uint16_t port, std::string& error) {
    sockaddr_in result{};
    result.sin_family = AF_INET;
    result.sin_port = htons(port);
    const std::string name(host);
    const unsigned long address = inet_addr(name.c_str());
    if (address != INADDR_NONE) {
        result.sin_addr.s_addr = address;
        return result;
    }
    ADDRINFOA hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    ADDRINFOA* resolved = nullptr;
    const int code = getaddrinfo(name.c_str(), nullptr, &hints, &resolved);
    if (code != 0 || resolved == nullptr) {
        error = "getaddrinfo " + name + ": " + win_error(code);
        return result;
    }
    result.sin_addr = reinterpret_cast<sockaddr_in*>(resolved->ai_addr)->sin_addr;
    freeaddrinfo(resolved);
    return result;
}

}  // namespace kobuz::net
