// SCTP nad DTLS (AF_CONN usrsctp), profil 8 kanalow DCEP z NVST.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "net/dtls_client.h"

namespace kobuz::net {

struct SctpClientImpl;

class SctpClient {
public:
    using OnMessage = std::function<void(std::uint16_t sid, std::uint32_t ppid,
                                         std::span<const std::uint8_t> data)>;

    SctpClient();
    ~SctpClient();
    SctpClient(const SctpClient&) = delete;
    SctpClient& operator=(const SctpClient&) = delete;

    bool start(DtlsClient& dtls, OnMessage on_message, std::string& error);
    bool connected() const noexcept { return connected_; }

    // Karmienie danymi z DTLS (wywolane po mbedtls_ssl_read).
    void inject(std::span<const std::uint8_t> data);
    // Opracowanie kolejek usrsctp i powiadomien.
    void poll();

    // Wyslanie wiadomosci na wybranym kanale DCEP (np. SID 6 dla inputu).
    bool send(std::uint16_t sid, std::uint32_t ppid,
              std::span<const std::uint8_t> data, bool unordered,
              std::uint32_t lifetime_ms = 0);

    std::unique_ptr<SctpClientImpl> impl_;  // udostepnione dla conn_output

private:
    bool connected_ = false;
};

}  // namespace kobuz::net
