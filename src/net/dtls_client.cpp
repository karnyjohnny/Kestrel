#include "net/dtls_client.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecp.h>
#include <mbedtls/error.h>
#include <mbedtls/entropy.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509.h>
#include <mbedtls/x509_crt.h>

#include "common/bytes.h"
#include "common/debug_log.h"

#include <string_view>

namespace kobuz::net {

struct DtlsClientImpl {
    std::mutex write_mutex;
    std::mutex queue_mutex;
    std::deque<std::vector<std::uint8_t>> rx_queue;
    std::string keylog_path;
    mbedtls_entropy_context entropy{};
    mbedtls_ctr_drbg_context ctr_drbg{};
    mbedtls_pk_context pk{};
    mbedtls_x509write_cert writer{};
    mbedtls_x509_crt certificate{};
    mbedtls_ssl_config config{};
    mbedtls_ssl_context ssl{};
    std::vector<std::uint8_t> der;
    UdpSocket* socket = nullptr;
    sockaddr_in peer{};
    std::chrono::steady_clock::time_point deadline{};
    int intermediate_deadline_ms = -1;

    bool initialized = false;
    bool ssl_ready = false;
};

namespace {

int bio_send(void* context, const unsigned char* data, std::size_t length) {
    auto* impl = static_cast<DtlsClientImpl*>(context);
    if (impl->socket == nullptr) return MBEDTLS_ERR_SSL_WANT_WRITE;
    // Kestrel: log rekordu DTLS. Typ 22=handshake, 20=CCS, 23=appdata,
    // 21=alert. Porownanie z KD_TX DTLS dzialajacego probe rozstrzygnie,
    // czy problem lezy w warstwie rekordow, nie w protokole SCTP.
    // ClientHello/retransmisje sa krotkie - logujemy je w calosci, zeby
    // mozna bylo porownac z captures/ref_ch.pcapng bajt w bajt.
    std::size_t shown = std::min<std::size_t>(length, length <= 600 ? length : 16);
    KLOG("dtls", "RECORD TX type=" << static_cast<int>(data[0])
         << " len=" << length
         << " head=" << bytes::to_hex(std::span<const std::uint8_t>(data, shown)));
    std::string error;
    const auto bytes = std::span<const std::uint8_t>(data, length);
    if (!impl->socket->send_to(impl->peer, bytes, error)) return MBEDTLS_ERR_SSL_WANT_WRITE;
    return static_cast<int>(length);
}

int bio_recv(void* context, unsigned char* data, std::size_t length) {
    auto* impl = static_cast<DtlsClientImpl*>(context);
    std::vector<std::uint8_t> datagram;
    {
        std::lock_guard<std::mutex> lock(impl->queue_mutex);
        if (impl->rx_queue.empty()) return MBEDTLS_ERR_SSL_WANT_READ;
        datagram = std::move(impl->rx_queue.front());
        impl->rx_queue.pop_front();
    }
    if (datagram.empty()) return MBEDTLS_ERR_SSL_WANT_READ;
    const std::size_t copied = std::min(length, datagram.size());
    std::copy_n(datagram.begin(), copied, data);
    return static_cast<int>(copied);
}

void timer_set(void* context, std::uint32_t milliseconds, std::uint32_t intermediate) {
    auto* impl = static_cast<DtlsClientImpl*>(context);
    const auto now = std::chrono::steady_clock::now();
    if (intermediate != 0) {
        impl->intermediate_deadline_ms = static_cast<int>(milliseconds);
    } else {
        impl->deadline = now + std::chrono::milliseconds(milliseconds);
        impl->intermediate_deadline_ms = -1;
    }
}

int timer_get(void* context) {
    auto* impl = static_cast<DtlsClientImpl*>(context);
    const auto now = std::chrono::steady_clock::now();
    if (now >= impl->deadline) return 1;
    if (impl->intermediate_deadline_ms > 0) return 0;
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                               impl->deadline - now).count();
    return static_cast<int>(remaining);
}

void export_keys_for_wireshark(void* context, mbedtls_ssl_key_export_type type,
                               const unsigned char* secret, std::size_t secret_len,
                               const unsigned char client_random[32],
                               const unsigned char[32], mbedtls_tls_prf_types) {
    if (type != MBEDTLS_SSL_KEY_EXPORT_TLS12_MASTER_SECRET) return;
    auto* impl = static_cast<DtlsClientImpl*>(context);
    if (impl->keylog_path.empty()) return;
    std::ofstream output(impl->keylog_path, std::ios::app);
    if (!output) return;
    const auto client = std::span<const std::uint8_t>(client_random, 32);
    const auto master = std::span<const std::uint8_t>(secret, secret_len);
    output << "CLIENT_RANDOM " << bytes::to_hex(client) << ' '
           << bytes::to_hex(master) << '\n';
}

std::string mbed_error(int result) {
    char buffer[256]{};
    mbedtls_strerror(result, buffer, sizeof(buffer));
    return std::string(buffer) + " (" + std::to_string(result) + ")";
}

}  // namespace

DtlsClient::DtlsClient() : impl_(std::make_unique<DtlsClientImpl>()) {}
DtlsClient::~DtlsClient() {
    if (!impl_) return;
    if (impl_->ssl_ready) mbedtls_ssl_free(&impl_->ssl);
    if (impl_->initialized) mbedtls_ssl_config_free(&impl_->config);
    mbedtls_x509_crt_free(&impl_->certificate);
    mbedtls_x509write_crt_free(&impl_->writer);
    mbedtls_pk_free(&impl_->pk);
    mbedtls_ctr_drbg_free(&impl_->ctr_drbg);
    mbedtls_entropy_free(&impl_->entropy);
}

bool parse_fingerprint(std::string_view text, std::array<std::uint8_t, 32>& out) {
    std::string compact;
    for (const char c : text) {
        if (c == ':' || c == ' ' || c == '-') continue;
        compact.push_back(c);
    }
    auto decoded = bytes::from_hex(compact);
    if (!decoded || decoded->size() != out.size()) return false;
    std::copy(decoded->begin(), decoded->end(), out.begin());
    return true;
}

bool DtlsClient::generate_identity(std::string& fingerprint, std::string& error) {
    auto& impl = *impl_;
    mbedtls_entropy_init(&impl.entropy);
    mbedtls_ctr_drbg_init(&impl.ctr_drbg);
    mbedtls_pk_init(&impl.pk);
    mbedtls_x509write_crt_init(&impl.writer);
    mbedtls_x509_crt_init(&impl.certificate);

    int result = mbedtls_ctr_drbg_seed(&impl.ctr_drbg, mbedtls_entropy_func,
                                       &impl.entropy,
                                       reinterpret_cast<const unsigned char*>("kobuz-dtls"),
                                       10);
    if (result != 0) {
        error = "ctr_drbg_seed: " + mbed_error(result);
        return false;
    }
    result = mbedtls_pk_setup(&impl.pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
    if (result == 0) {
        result = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(impl.pk),
                                     mbedtls_ctr_drbg_random, &impl.ctr_drbg);
    }
    if (result != 0) {
        error = "generacja klucza EC: " + mbed_error(result);
        return false;
    }

    mbedtls_mpi serial{};
    mbedtls_mpi_init(&serial);
    result = mbedtls_mpi_lset(&serial, 1);
    if (result == 0) {
        mbedtls_x509write_crt_set_serial(&impl.writer, &serial);
        mbedtls_x509write_crt_set_version(&impl.writer, 2);
        mbedtls_x509write_crt_set_md_alg(&impl.writer, MBEDTLS_MD_SHA256);
        result = mbedtls_x509write_crt_set_subject_name(&impl.writer, "CN=kobuz");
    }
    if (result == 0) result = mbedtls_x509write_crt_set_issuer_name(&impl.writer, "CN=kobuz");
    if (result == 0) {
        result = mbedtls_x509write_crt_set_validity(&impl.writer, "20260101000000",
                                                    "20300101000000");
    }
    if (result == 0) result = mbedtls_x509write_crt_set_basic_constraints(&impl.writer, 1, 0);
    mbedtls_mpi_free(&serial);
    if (result != 0) {
        error = "certyfikat: " + mbed_error(result);
        return false;
    }
    mbedtls_x509write_crt_set_subject_key(&impl.writer, &impl.pk);
    mbedtls_x509write_crt_set_issuer_key(&impl.writer, &impl.pk);

    // mbedTLS zapisuje DER na koncu bufora - wycinamy tylko zajeta czesc.
    std::array<unsigned char, 4096> buffer{};
    result = mbedtls_x509write_crt_der(&impl.writer, buffer.data(), buffer.size(),
                                       mbedtls_ctr_drbg_random, &impl.ctr_drbg);
    if (result <= 0) {
        error = "x509write_crt_der: " + mbed_error(result);
        return false;
    }
    impl.der.assign(buffer.end() - result, buffer.end());
    result = mbedtls_x509_crt_parse(&impl.certificate, impl.der.data(), impl.der.size());
    if (result != 0) {
        error = "x509_crt_parse: " + mbed_error(result);
        return false;
    }

    std::array<unsigned char, 32> digest{};
    mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
               impl.der.data(), impl.der.size(), digest.data());
    // Wzorzec z nvst.rs:5791 (nvst_fingerprint_hex): wielkie litery i
    // dwucyrowe heksy rozdzielone dwukropkiem. Run 16 C11 potwierdzil, ze
    // serwer akceptuje taki fingerprint i nie zamyka DTLS.
    const auto hex = bytes::to_hex(digest);
    fingerprint.clear();
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        if (i != 0) fingerprint.push_back(':');
        for (const char c : hex.substr(i, 2)) {
            fingerprint.push_back(static_cast<char>(c >= 'a' && c <= 'f' ? c - 32 : c));
        }
    }
    impl.initialized = true;
    return true;
}

bool DtlsClient::handshake(UdpSocket& socket, const sockaddr_in& peer,
                           std::string_view remote_fingerprint, std::string& error,
                           const std::function<void()>& on_wait) {
    auto& impl = *impl_;
    if (!impl.initialized) {
        error = "Najpierw generate_identity()";
        return false;
    }
    std::array<std::uint8_t, 32> remote{};
    if (!remote_fingerprint.empty() && !parse_fingerprint(remote_fingerprint, remote)) {
        error = "Niepoprawny fingerprint serwera";
        return false;
    }

    mbedtls_ssl_config_init(&impl.config);
    int result = mbedtls_ssl_config_defaults(&impl.config, MBEDTLS_SSL_IS_CLIENT,
                                             MBEDTLS_SSL_TRANSPORT_DATAGRAM,
                                             MBEDTLS_SSL_PRESET_DEFAULT);
    if (result != 0) {
        error = "ssl_config_defaults: " + mbed_error(result);
        return false;
    }
    mbedtls_ssl_conf_authmode(&impl.config, MBEDTLS_SSL_VERIFY_NONE);
    // Wzorzec z captures/ref_ch.pcapng (dzialajacy probe): serwer wybiera
    // 0xc02b i oferuje tylko te dwa szyfry. Ograniczenie listy zdejmuje
    // rozjazd w ClientHello (60 szyfrow vs 2) i upraszcza negocjacje.
    static const int kCipherSuites[] = {
        MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
        MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
        0,
    };
    mbedtls_ssl_conf_ciphersuites(&impl.config, kCipherSuites);
    mbedtls_ssl_conf_rng(&impl.config, mbedtls_ctr_drbg_random, &impl.ctr_drbg);
#ifdef MBEDTLS_SSL_DTLS_SRTP
    // Profil 0x0001 (AES128_CM_HMAC_SHA1_80) - jedyny obojetny dla mbedTLS 3.6.
    static const mbedtls_ssl_srtp_profile profiles[] = {
        MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80, MBEDTLS_TLS_SRTP_UNSET};
    result = mbedtls_ssl_conf_dtls_srtp_protection_profiles(&impl.config, profiles);
#endif
    if (result == 0) {
        result = mbedtls_ssl_conf_own_cert(&impl.config, &impl.certificate, &impl.pk);
    }
    if (result != 0) {
        error = "konfiguracja DTLS: " + mbed_error(result);
        return false;
    }

    result = mbedtls_ssl_setup(&impl.ssl, &impl.config);
    if (result != 0) {
        error = "mbedtls_ssl_setup: " + mbed_error(result);
        return false;
    }
    impl.ssl_ready = true;
    mbedtls_ssl_set_export_keys_cb(&impl.ssl, export_keys_for_wireshark, impl_.get());
    mbedtls_ssl_set_mtu(&impl.ssl, 1200);
    impl.socket = &socket;
    impl.peer = peer;
    mbedtls_ssl_set_bio(&impl.ssl, impl_.get(), bio_send, bio_recv, nullptr);
    mbedtls_ssl_set_timer_cb(&impl.ssl, impl_.get(), timer_set, timer_get);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (true) {
        result = mbedtls_ssl_handshake(&impl.ssl);
        if (result == 0) {
            connected_ = true;
            KLOG("dtls", "HANDSHAKE OK cipher=" << mbedtls_ssl_get_ciphersuite(&impl.ssl));
#ifdef MBEDTLS_SSL_DTLS_SRTP
            mbedtls_dtls_srtp_info srtp_info{};
            mbedtls_ssl_get_dtls_srtp_negotiation_result(&impl.ssl, &srtp_info);
            char profile_hex[8]{};
            std::snprintf(profile_hex, sizeof(profile_hex), "%04x",
                          static_cast<unsigned>(srtp_info.private_chosen_dtls_srtp_profile));
            KLOG("dtls", "SRTP profile=0x" << profile_hex);
#endif
            return true;
        }
        if (result != MBEDTLS_ERR_SSL_WANT_READ && result != MBEDTLS_ERR_SSL_WANT_WRITE) {
            error = "DTLS handshake: " + mbed_error(result);
            return false;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            error = "DTLS handshake timeout (15 s)";
            return false;
        }
        if (on_wait) on_wait();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

void DtlsClient::set_keylog(std::string_view path) {
    impl_->keylog_path = std::string(path);
    std::ofstream output(impl_->keylog_path, std::ios::trunc);
}

void DtlsClient::inject_datagram(std::span<const std::uint8_t> datagram) {
    if (datagram.empty()) return;
    // Krotkie rekordy (alert, CCS) logujemy w calosci - pozwala to
    // rozszyfrowac alert kluczem z kobuz_debug/dtls_keys.txt.
    KLOG("dtls", "RECORD RX len=" << datagram.size()
         << " head=" << bytes::to_hex(datagram.subspan(
                0, std::min<std::size_t>(datagram.size(), datagram.size() < 128 ? 64 : 16))));
    std::lock_guard<std::mutex> lock(impl_->queue_mutex);
    impl_->rx_queue.emplace_back(datagram.begin(), datagram.end());
}

bool DtlsClient::write_app(std::span<const std::uint8_t> data, std::string& error) {
    if (!connected_) {
        error = "DTLS nie jest polaczony";
        return false;
    }
    std::lock_guard<std::mutex> lock(impl_->write_mutex);
    const int written = mbedtls_ssl_write(&impl_->ssl, data.data(), data.size());
    if (written < 0) {
        error = "mbedtls_ssl_write: " + mbed_error(written);
        return false;
    }
    if (static_cast<std::size_t>(written) != data.size()) {
        error = "DTLS zapisal " + std::to_string(written) + " z " +
                std::to_string(data.size()) + " bajtow";
        return false;
    }
    return true;
}

std::optional<std::vector<std::uint8_t>> DtlsClient::read_app(std::string& error) {
    if (!connected_) {
        error = "DTLS nie jest polaczony";
        return std::nullopt;
    }
    std::array<unsigned char, 2048> buffer{};
    const int received = mbedtls_ssl_read(&impl_->ssl, buffer.data(), buffer.size());
    if (received == MBEDTLS_ERR_SSL_WANT_READ || received == MBEDTLS_ERR_SSL_WANT_WRITE) {
        return std::nullopt;  // brak danych to nie blad
    }
    if (received < 0) {
        error = "mbedtls_ssl_read: " + mbed_error(received);
        return std::nullopt;
    }
    return std::vector<std::uint8_t>(buffer.begin(),
                                     buffer.begin() + static_cast<std::ptrdiff_t>(received));
}

}  // namespace kobuz::net
