#include "net/stun.h"

#include <algorithm>

#include <mbedtls/md.h>

namespace kobuz::net {
namespace {

constexpr std::uint16_t kUsername = 0x0006;
constexpr std::uint16_t kUseCandidate = 0x0025;  // RFC 5245; 0x000c to NONCE
constexpr std::uint16_t kMessageIntegrity = 0x0008;
constexpr std::uint16_t kPriority = 0x0024;
constexpr std::uint16_t kErrorCode = 0x0009;
constexpr std::uint16_t kXorMappedAddress = 0x0020;
constexpr std::uint16_t kFingerprint = 0x8028;
constexpr std::uint16_t kIceControlling = 0x802a;
constexpr std::uint32_t kMagicCookie = 0x2112a442;

void append_u16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}
void append_u32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    for (int i = 3; i >= 0; --i) out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}
std::uint16_t read_u16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>((p[0] << 8) | p[1]);
}
std::uint32_t read_u32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
}

void set_length(std::vector<std::uint8_t>& message, std::uint16_t length) {
    message[2] = static_cast<std::uint8_t>(length >> 8);
    message[3] = static_cast<std::uint8_t>(length);
}

std::array<std::uint8_t, 20> hmac_sha1(std::span<const std::uint8_t> data,
                                       std::string_view key) {
    std::array<std::uint8_t, 20> out{};
    mbedtls_md_context_t context{};
    mbedtls_md_init(&context);
    const auto* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
    if (info == nullptr || mbedtls_md_setup(&context, info, 1) != 0 ||
        mbedtls_md_hmac_starts(&context, reinterpret_cast<const unsigned char*>(key.data()),
                               key.size()) != 0 ||
        mbedtls_md_hmac_update(&context, data.data(), data.size()) != 0 ||
        mbedtls_md_hmac_finish(&context, out.data()) != 0) {
        out.fill(0);
    }
    mbedtls_md_free(&context);
    return out;
}

std::uint32_t crc32(std::span<const std::uint8_t> data) {
    std::uint32_t crc = 0xffffffffu;
    for (const auto byte : data) {
        crc ^= byte;
        for (int i = 0; i < 8; ++i) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

void add_attribute(std::vector<std::uint8_t>& message, std::uint16_t type,
                   std::span<const std::uint8_t> value) {
    append_u16(message, type);
    append_u16(message, static_cast<std::uint16_t>(value.size()));
    message.insert(message.end(), value.begin(), value.end());
    while (message.size() % 4 != 0) message.push_back(0);
}

}  // namespace

std::vector<std::uint8_t> build_binding_request(const StunCredentials& credentials,
                                                const std::array<std::uint8_t, 12>& transaction_id,
                                                std::uint64_t priority, StunMode mode,
                                                std::uint64_t tie_breaker) {
    std::vector<std::uint8_t> message{0x00, 0x01, 0x00, 0x00};
    append_u32(message, kMagicCookie);
    message.insert(message.end(), transaction_id.begin(), transaction_id.end());

    const std::string username = credentials.remote_ufrag + ":" + credentials.local_ufrag;
    add_attribute(message, kUsername,
                  {reinterpret_cast<const std::uint8_t*>(username.data()), username.size()});
    if (mode != StunMode::NatOnly) {
        // Kestrel: kolejność z przechwytu działającego probe (ramka 1201):
        // ICE-CONTROLLING PRZED PRIORITY. Kolejność atrybutów wchodzi do
        // MESSAGE-INTEGRITY, więc nie można jej dowolnie zmieniać.
        std::array<std::uint8_t, 8> tie_bytes{};
        for (int i = 0; i < 8; ++i) {
            tie_bytes[i] = static_cast<std::uint8_t>(tie_breaker >> (8 * (7 - i)));
        }
        add_attribute(message, kIceControlling, tie_bytes);
        std::array<std::uint8_t, 4> priority_value{};
        for (int i = 0; i < 4; ++i) {
            priority_value[i] = static_cast<std::uint8_t>(priority >> (8 * (3 - i)));
        }
        add_attribute(message, kPriority, priority_value);
    }
    if (mode == StunMode::Nominated) add_attribute(message, kUseCandidate, {});

    // MESSAGE-INTEGRITY: w polu length wpisujemy length z uwzglednieniem
    // samego atrybutu MI (4 + 20 bajtow).
    // message.size() ZAWIERA juz 20-bajtowy naglowek STUN. RFC 5389 wymaga
    // length liczonego od poczatku payloadu: size - 20 + 24.
    set_length(message, static_cast<std::uint16_t>(message.size() - 20 + 24));
    const auto digest = hmac_sha1(message, credentials.remote_password);
    add_attribute(message, kMessageIntegrity, digest);

    // FINGERPRINT: CRC32 liczony jest nad wiadomoscia BEZ atrybutu FP, ale
    // pole length ma juz wartosc koncowa (z FP). Sprawdzone bajt w bajt
    // na pakiecie dzialajacego probe (captures/probe_handshake.pcapng).
    const std::uint16_t final_length =
        static_cast<std::uint16_t>(message.size() - 12);  // -20 naglowek +8 FP
    set_length(message, final_length);
    const std::uint32_t fingerprint = crc32(message) ^ 0x5354554eu;
    std::array<std::uint8_t, 4> fp_value{};
    for (int i = 0; i < 4; ++i) fp_value[i] = static_cast<std::uint8_t>(fingerprint >> (8 * (3 - i)));
    add_attribute(message, kFingerprint, fp_value);
    return message;
}

std::optional<StunResponse> parse_binding_success(std::span<const std::uint8_t> datagram,
                                                  const std::array<std::uint8_t, 12>& transaction_id,
                                                  std::string& error) {
    if (datagram.size() < 20 || read_u16(datagram.data()) != 0x0101) {
        error = "to nie jest STUN Binding Success";
        return std::nullopt;
    }
    // Obserwowany sporadyczny crash (0xc0000005) w tej funkcji przy
    // pustym wskazniku transaction_id — zamiast padac, odrzucamy pakiet.
    const std::uint8_t* transaction = transaction_id.data();
    if (transaction == nullptr || datagram.data() == nullptr) {
        error = "STUN: pusty bufor transakcji";
        return std::nullopt;
    }
    if (read_u32(datagram.data() + 4) != kMagicCookie ||
        !std::equal(transaction, transaction + transaction_id.size(), datagram.begin() + 8)) {
        error = "STUN: zla transakcja";
        return std::nullopt;
    }
    const std::size_t total = 20 + read_u16(datagram.data() + 2);
    if (total > datagram.size()) {
        error = "STUN: ucinany pakiet";
        return std::nullopt;
    }
    StunResponse response;
    for (std::size_t offset = 20; offset + 4 <= total;) {
        const std::uint16_t type = read_u16(datagram.data() + offset);
        const std::size_t length = read_u16(datagram.data() + offset + 2);
        const std::size_t end = offset + 4 + length;
        if (end > total) {
            error = "STUN: zly atrybut";
            return std::nullopt;
        }
        if (type == kXorMappedAddress && length >= 8) {
            const auto* value = datagram.data() + offset + 4;
            if (value[1] == 0x01) {
                response.mapped_port = static_cast<std::uint16_t>(
                    read_u16(value + 2) ^ static_cast<std::uint16_t>(kMagicCookie >> 16));
                response.mapped_ip = read_u32(value + 4) ^ kMagicCookie;
            }
        }
        if (type == kErrorCode && length >= 4) {
            error = "STUN error " + std::to_string(datagram[offset + 6] * 100 +
                                                   datagram[offset + 7]);
            return std::nullopt;
        }
        offset = end + ((4 - length % 4) % 4);
    }
    return response;
}

}  // namespace kobuz::net
