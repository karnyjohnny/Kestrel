#include "net/dtls_client.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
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
#include <mbedtls/sha256.h>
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
    std::uint16_t srtp_profile = 0;
    // mbedtls_ssl_get_session() jest jednorazowe — cache'ujemy master secret,
    // zeby moc wyexportowac KMI roznych dlugosci z tej samej sesji.
    std::array<std::uint8_t, 48> master_secret{};
    bool have_master_secret = false;
    std::array<std::uint8_t, 48> callback_master{};
    bool have_callback_master = false;
    std::array<std::uint8_t, 32> client_random{};
    std::array<std::uint8_t, 32> server_random{};
    bool have_client_random = false;
    bool have_server_random = false;
};

// Wyciąga random z ClientHello/ServerHello w rekordach DTLS. Randomy są
// potrzebne do eksportera RFC 5705; czytamy je z kabli, nie z prywatnych
// struktur mbedTLS.
void capture_hello_randoms(std::span<const std::uint8_t> datagram, DtlsClientImpl& impl) {
    // Callback mbedTLS jest zrodlem prawdy — nie nadpisujemy go danymi
    // z kabla (moga przyjsc retransmisje/nowe ServerHello).
    if (impl.have_callback_master) return;
    std::size_t offset = 0;
    while (offset + 13 <= datagram.size()) {
        const std::size_t record_len = (static_cast<std::size_t>(datagram[offset + 11]) << 8) |
                                       datagram[offset + 12];
        if (record_len == 0 || offset + 13 + record_len > datagram.size()) break;
        const std::uint8_t* hs = datagram.data() + offset + 13;
        // Naglowek handshake (12 B) + wersja (2 B) + random (32 B).
        if (record_len >= 46 && (hs[0] == 1 || hs[0] == 2)) {
            // DTLS handshake: typ(1) len(3) seq(2) frag_off(3) frag_len(3),
            // potem wersja(2) i 32 B randomu.
            const std::uint8_t* random = hs + 12 + 2;
            auto& target = hs[0] == 1 ? impl.client_random : impl.server_random;
            auto& have = hs[0] == 1 ? impl.have_client_random : impl.have_server_random;
            std::copy_n(random, 32, target.begin());
            KLOG("crypto", "DTLS hello type=" << static_cast<unsigned>(hs[0])
                 << " random=" << bytes::to_hex(target).substr(0, 24));
            have = true;
        }
        offset += 13 + record_len;
    }
}

// TLS 1.2 PRF (P_SHA256) zgodnie z RFC 5246: PRF(secret,label,seed).
bool tls12_prf_sha256(std::span<const std::uint8_t> secret, std::string_view label,
                      std::span<const std::uint8_t> seed, std::uint8_t* out,
                      std::size_t out_len) {
    std::vector<std::uint8_t> label_seed;
    label_seed.insert(label_seed.end(), label.begin(), label.end());
    label_seed.insert(label_seed.end(), seed.begin(), seed.end());
    mbedtls_md_context_t context{};
    mbedtls_md_init(&context);
    const auto* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (info == nullptr || mbedtls_md_setup(&context, info, 1) != 0 ||
        mbedtls_md_hmac_starts(&context, secret.data(), secret.size()) != 0) {
        mbedtls_md_free(&context);
        return false;
    }
    std::array<std::uint8_t, 32> a{};
    mbedtls_md_hmac_update(&context, label_seed.data(), label_seed.size());
    mbedtls_md_hmac_finish(&context, a.data());
    std::size_t produced = 0;
    while (produced < out_len) {
        // RFC 5246: P(1) = HMAC(secret, A(1) || label || seed) — najpierw
        // blk, potem A(i+1). Poprzednia wersja liczyla A(2) przed P(1) i
        // przez to KMI audio bylo przesuniete o jeden blok SHA-256.
        mbedtls_md_hmac_starts(&context, secret.data(), secret.size());
        mbedtls_md_hmac_update(&context, a.data(), a.size());
        mbedtls_md_hmac_update(&context, label_seed.data(), label_seed.size());
        std::array<std::uint8_t, 32> block{};
        mbedtls_md_hmac_finish(&context, block.data());
        const std::size_t count = std::min<std::size_t>(block.size(), out_len - produced);
        std::copy_n(block.begin(), count, out + produced);
        produced += count;
        if (produced < out_len) {
            mbedtls_md_hmac_starts(&context, secret.data(), secret.size());
            mbedtls_md_hmac_update(&context, a.data(), a.size());
            mbedtls_md_hmac_finish(&context, a.data());
        }
    }
    mbedtls_md_free(&context);
    return true;
}

int dtls_prf_selftest() {
    std::array<std::uint8_t, 48> secret{};
    std::array<std::uint8_t, 64> seed{};
    for (std::size_t i = 0; i < secret.size(); ++i) secret[i] = static_cast<std::uint8_t>(i);
    for (std::size_t i = 0; i < seed.size(); ++i) seed[i] = static_cast<std::uint8_t>(0xa0 + i);
    std::vector<std::uint8_t> ours(96, 0), reference(96, 0);
    if (!tls12_prf_sha256(secret, "EXTRACTOR-dtls_srtp", seed, ours.data(), ours.size())) return 1;
    if (mbedtls_ssl_tls_prf(MBEDTLS_SSL_TLS_PRF_SHA256, secret.data(), secret.size(),
                            "EXTRACTOR-dtls_srtp", seed.data(), seed.size(),
                            reference.data(), reference.size()) != 0) return 1;
    return ours == reference ? 0 : 1;
}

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
    capture_hello_randoms(bytes, *impl);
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
                               const unsigned char server_random[32], mbedtls_tls_prf_types) {
    if (type != MBEDTLS_SSL_KEY_EXPORT_TLS12_MASTER_SECRET) return;
    auto* impl = static_cast<DtlsClientImpl*>(context);
    // Dokladnie jak w dzialajacym kliencie C11 (kn_dtls.c): wartosci
    // eksportera pochodza z callbacku mbedTLS, nie z parsowania kabla.
    if (secret_len == 48) {
        std::copy_n(secret, 48, impl->callback_master.begin());
        impl->have_callback_master = true;
    }
    std::copy_n(client_random, 32, impl->client_random.begin());
    std::copy_n(server_random, 32, impl->server_random.begin());
    impl->have_client_random = true;
    impl->have_server_random = true;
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
    // Serwer audio uzywa AEAD_AES_256_GCM (0x0008), tak jak w kliencie Rust.
    // mbedTLS 3.6 zna tylko 0x0001/0x0002/0x0005/0x0006, wiec listę
    // ustawiamy bezposrednio (mamy MBEDTLS_ALLOW_PRIVATE_ACCESS).
    static const mbedtls_ssl_srtp_profile profiles_gcm[] = {
        static_cast<mbedtls_ssl_srtp_profile>(0x0008),
        MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80,
        MBEDTLS_TLS_SRTP_UNSET};
    static const mbedtls_ssl_srtp_profile profiles_old[] = {
        MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80,
        MBEDTLS_TLS_SRTP_UNSET};
    if (std::getenv("KOBUZ_DTLS_GCM_PROFILE") != nullptr) {
        impl.config.MBEDTLS_PRIVATE(dtls_srtp_profile_list) = profiles_gcm;
        impl.config.MBEDTLS_PRIVATE(dtls_srtp_profile_list_len) = 2;
        KLOG("crypto", "DTLS use_srtp: oferuje 0x0008 (AEAD_AES_256_GCM) pierwszy");
    } else {
        result = mbedtls_ssl_conf_dtls_srtp_protection_profiles(&impl.config,
                                                                 profiles_old);
    }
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
            impl.srtp_profile = static_cast<std::uint16_t>(
                srtp_info.MBEDTLS_PRIVATE(chosen_dtls_srtp_profile));
            std::snprintf(profile_hex, sizeof(profile_hex), "%04x",
                          static_cast<unsigned>(impl.srtp_profile));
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
    capture_hello_randoms(datagram, *impl_);
    // Krotkie rekordy (alert, CCS) logujemy w calosci - pozwala to
    // rozszyfrowac alert kluczem z kobuz_debug/dtls_keys.txt.
    KLOG("dtls", "RECORD RX len=" << datagram.size()
         << " head=" << bytes::to_hex(datagram.subspan(
                0, std::min<std::size_t>(datagram.size(), datagram.size() < 128 ? 64 : 16))));
    std::lock_guard<std::mutex> lock(impl_->queue_mutex);
    impl_->rx_queue.emplace_back(datagram.begin(), datagram.end());
}

// RFC 5764 §4.2: KMI = [client_key | server_key | client_salt | server_salt].
// Dlugosc zalezy od profilu SRTP (klucz 16/32 B, salt 12/14 B).
std::size_t kmi_length(std::uint16_t profile) {
    switch (profile) {
        case 0x0001: case 0x0002: return 2 * 16 + 2 * 14;  // AES128_CM_HMAC_SHA1
        case 0x0003: case 0x0004: return 2 * 32 + 2 * 14;  // AES256_CM_HMAC_SHA1
        case 0x0005: return 2 * 16 + 2 * 12;              // AEAD_AES_128_GCM
        case 0x0006: case 0x0008: return 2 * 32 + 2 * 12;  // AEAD_AES_256_GCM
        default: return 0;
    }
}

bool DtlsClient::export_extractor(std::size_t length, std::vector<std::uint8_t>& out,
                                  std::string& error) const {
    if (!connected_ || !impl_->ssl_ready) { error = "DTLS nie polaczony"; return false; }
    if (!impl_->have_client_random || !impl_->have_server_random) {
        error = "Brak randomow ClientHello/ServerHello";
        return false;
    }
    if (length == 0 || length > 255) { error = "Zla dlugosc KMI"; return false; }
    out.assign(length, 0);
    if (impl_->have_callback_master && !impl_->have_master_secret) {
        impl_->master_secret = impl_->callback_master;
        impl_->have_master_secret = true;
        KLOG("crypto", "DTLS exporter: master secret z callbacku mbedTLS");
    }
    if (!impl_->have_master_secret) {
        mbedtls_ssl_session session{};
        mbedtls_ssl_session_init(&session);
        const int result = mbedtls_ssl_get_session(&impl_->ssl, &session);
        if (result != 0) {
            error = "mbedtls_ssl_get_session: " + mbed_error(result);
            mbedtls_ssl_session_free(&session);
            return false;
        }
        std::copy(session.master, session.master + 48, impl_->master_secret.begin());
        impl_->have_master_secret = true;
        mbedtls_ssl_session_free(&session);
    }
    std::vector<std::uint8_t> seed;
    seed.reserve(64);
    seed.insert(seed.end(), impl_->client_random.begin(), impl_->client_random.end());
    seed.insert(seed.end(), impl_->server_random.begin(), impl_->server_random.end());
    const bool ok = tls12_prf_sha256(
        std::span<const std::uint8_t>(impl_->master_secret.data(), 48),
        "EXTRACTOR-dtls_srtp", seed, out.data(), out.size());
    // Kontrola: to samo wyliczenie API mbedTLS (tak robi dzialajacy C11).
    std::vector<std::uint8_t> reference(out.size(), 0);
    const int prf_result = mbedtls_ssl_tls_prf(
        MBEDTLS_SSL_TLS_PRF_SHA256, impl_->master_secret.data(), 48,
        "EXTRACTOR-dtls_srtp", seed.data(), seed.size(),
        reference.data(), reference.size());
    if (prf_result != 0 || reference != out) {
        KLOG("crypto", "UWAGA: wlasny PRF rozni sie od mbedtls_ssl_tls_prf (result="
             << prf_result << ")");
    }
    // Tylko odciski — surowy material kluczowy nie trafia do logow.
    if (ok) {
        std::array<std::uint8_t, 32> digest{};
        mbedtls_sha256(impl_->master_secret.data(), 48, digest.data(), 0);
        const std::string master_fp = bytes::to_hex(digest).substr(0, 16);
        mbedtls_sha256(out.data(), out.size(), digest.data(), 0);
        const std::string kmi_fp = bytes::to_hex(digest).substr(0, 16);
        KLOG("crypto", "DTLS exporter len=" << length << " master_sha=" << master_fp
             << " kmi_sha=" << kmi_fp
             << " client_random=" << bytes::to_hex(impl_->client_random).substr(0, 16)
             << " server_random=" << bytes::to_hex(impl_->server_random).substr(0, 16));
        // Lokalny zrzut do analizy offline (katalog kobuz_debug juz trzyma
        // keylog z master secretem). Nic z tego nie trafia do logow sieci.
        std::ofstream randoms("kobuz_debug/dtls_randoms.bin", std::ios::binary);
        if (randoms) {
            randoms.write(reinterpret_cast<const char*>(impl_->client_random.data()), 32);
            randoms.write(reinterpret_cast<const char*>(impl_->server_random.data()), 32);
        }
        std::ofstream kmi_file(length == 88 ? "kobuz_debug/audio_kmi_gcm.bin"
                                            : "kobuz_debug/audio_kmi.bin", std::ios::binary);
        if (kmi_file) {
            kmi_file.write(reinterpret_cast<const char*>(out.data()),
                           static_cast<std::streamsize>(out.size()));
        }
    }
    if (!ok) { error = "TLS 1.2 PRF nie udal sie"; return false; }
    return true;
}

bool DtlsClient::export_dtls_srtp(std::vector<std::uint8_t>& out, std::uint16_t& profile,
                                  std::string& error) const {
    const std::size_t length = kmi_length(impl_->srtp_profile);
    if (length == 0) { error = "Nieznany profil SRTP"; return false; }
    profile = impl_->srtp_profile;
    return export_extractor(length, out, error);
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
