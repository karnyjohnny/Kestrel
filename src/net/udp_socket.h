// RAII wokół socketu UDP. Porty 49005/49006 sa wyłącznie zarezerwowane
// (SO_EXCLUSIVEADDRUSE) zanim wyślemy ANNOUNCE - tak jak w logach sondy.
#pragma once

#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace kobuz::net {

class UdpSocket {
public:
    UdpSocket() noexcept = default;
    ~UdpSocket();
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;
    UdpSocket(UdpSocket&& other) noexcept;
    UdpSocket& operator=(UdpSocket&& other) noexcept;

    // Wiąże 0.0.0.0:port, ustawia nieblokujące I/O. Zwraca opis błędu.
    bool reserve(std::uint16_t port, std::string& error);
    bool is_open() const noexcept { return socket_ != INVALID_SOCKET; }
    std::uint16_t local_port() const noexcept { return port_; }

    struct Datagram {
        std::vector<std::uint8_t> bytes;
        sockaddr_in from{};
    };
    std::optional<Datagram> receive(std::string& error);
    bool send_to(const sockaddr_in& target, std::span<const std::uint8_t> payload,
                 std::string& error);
    void close() noexcept;

private:
    SOCKET socket_ = INVALID_SOCKET;
    std::uint16_t port_ = 0;
};

// Inicjalizacja Winsock (raz na proces).
bool init_winsock(std::string& error);

sockaddr_in endpoint(std::string_view host, std::uint16_t port, std::string& error);

}  // namespace kobuz::net
