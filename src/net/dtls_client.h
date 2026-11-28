// DTLS 1.2 klienta bundle'u (mbedTLS), z wlasnym certyfikatem i pinem
// odcisku serwera. Wzorzec: stary C11 i OpenNOW (use_srtp profile 1).
#pragma once

#include "net/udp_socket.h"

#include <array>
#include <cstdint>
#include <memory>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace kobuz::net {

struct DtlsClientImpl;

class DtlsClient {
public:
    DtlsClient();
    ~DtlsClient();
    DtlsClient(const DtlsClient&) = delete;
    DtlsClient& operator=(const DtlsClient&) = delete;

    // Tworzy klucz EC i samopodpisany certyfikat. Zwraca fingerprint SHA-256
    // w formacie "AA:BB:..." do wpisania do ANNOUNCE.
    bool generate_identity(std::string& fingerprint, std::string& error);

    // on_wait jest wywolywane przy kazdym WANT_READ/WANT_WRITE brute procedury
    // handshake - mozna w nim prowadzic pump STUN na tym samym socketcie.
    bool handshake(UdpSocket& socket, const sockaddr_in& peer,
                   std::string_view remote_fingerprint, std::string& error,
                   const std::function<void()>& on_wait = {});
    bool connected() const noexcept { return connected_; }

    // Dane z socketu bundle sa demuxowane przez pump; DTLS trafia tutaj.
    void inject_datagram(std::span<const std::uint8_t> datagram);

    // Zapis kluczy w formacie SSLKEYLOGFILE dla tshark ( tylko debug ).
    void set_keylog(std::string_view path);

    // RFC 5705/5764 EXTRACTOR-dtls_srtp — KMI dla audio z bundle'u.
    // Dlugosc zalezy od wynegocjowanego profilu (60 B dla 0x0001,
    // 88 B dla AEAD_AES_256_GCM). Zwraca takze profil.
    bool export_dtls_srtp(std::vector<std::uint8_t>& out, std::uint16_t& profile,
                          std::string& error) const;

    // Eksporter o dowolnej dlugosci — serwer moze uzywac AEAD_AES_256_GCM
    // (88 B KMI) niezaleznie od profilu zgloszonego w use_srtp.
    bool export_extractor(std::size_t length, std::vector<std::uint8_t>& out,
                          std::string& error) const;

    // Dane aplikacji (SCTP nad DTLS).
    bool write_app(std::span<const std::uint8_t> data, std::string& error);
    std::optional<std::vector<std::uint8_t>> read_app(std::string& error);

private:
    std::unique_ptr<DtlsClientImpl> impl_;
    bool connected_ = false;
};

// Test zgodnosci naszego PRF z mbedtls_ssl_tls_prf (zwraca liczbe bledow).
int dtls_prf_selftest();

// Zamienia "AA:BB:.." na 32 bajty; akceptuje tez ciaglly hex.
bool parse_fingerprint(std::string_view text, std::array<std::uint8_t, 32>& out);

}  // namespace kobuz::net
