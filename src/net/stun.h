// Minimalny STUN Binding (RFC 5389 + uzycie ICE z logow/ApolloNow).
// Bez zaleznosci: HMAC-SHA1 i CRC32 z mbedTLS / wlasny CRC32.
#pragma once

#include "net/udp_socket.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace kobuz::net {

struct StunCredentials {
    std::string local_ufrag;
    std::string local_password;
    std::string remote_ufrag;
    std::string remote_password;
};

struct StunResponse {
    std::uint32_t mapped_ip = 0;   // IPv4 w porzadku sieciowym
    std::uint16_t mapped_port = 0;
};

// Zwraca surowy Binding Request z atrybutami USERNAME, PRIORITY,
// ICE-CONTROLLING, USE-CANDIDATE, MESSAGE-INTEGRITY i FINGERPRINT.
// Tryb zgodny z przechwytem klienta Rust:
//   NatOnly   - tylko USERNAME + MESSAGE-INTEGRITY + FINGERPRINT (poczatkowy NATT),
//   IceCheck  - dodatkowo ICE-CONTROLLING + PRIORITY,
//   Nominated - dodatkowo USE-CANDIDATE (dopiero po prawdziwej odpowiedzi).
enum class StunMode { NatOnly, IceCheck, Nominated };

std::vector<std::uint8_t> build_binding_request(const StunCredentials& credentials,
                                                const std::array<std::uint8_t, 12>& transaction_id,
                                                std::uint64_t priority,
                                                StunMode mode = StunMode::Nominated,
                                                std::uint64_t tie_breaker = 0x4242424242424242ull);

std::optional<StunResponse> parse_binding_success(std::span<const std::uint8_t> datagram,
                                                  const std::array<std::uint8_t, 12>& transaction_id,
                                                  std::string& error);

}  // namespace kobuz::net
