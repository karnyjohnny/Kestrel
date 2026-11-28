#include "media/srtp.h"

#include <algorithm>

#include <mbedtls/cipher.h>
#include <mbedtls/gcm.h>
#include <mbedtls/sha256.h>
#include <windows.h>
#include <bcrypt.h>

#include "common/bytes.h"

namespace kobuz::media {
namespace {

constexpr std::size_t kTagLength = 8;  // AEAD_AES_256_GCM_8

// RFC 3711: AES-CTR z IV = master_salt, iv[7] ^= label, strumien zer ->
// pierwszy blok keystreamu = AES-ECB(master_key, IV).
template <std::size_t N>
std::array<std::uint8_t, N> derive(const std::array<std::uint8_t, 32>& master_key,
                                  const std::array<std::uint8_t, 12>& master_salt,
                                  std::uint8_t label) {
    std::array<std::uint8_t, 16> iv{};
    std::copy(master_salt.begin(), master_salt.end(), iv.begin());
    iv[7] ^= label;

    std::array<std::uint8_t, N> output{};
    mbedtls_cipher_context_t context{};
    mbedtls_cipher_init(&context);
    const auto* info = mbedtls_cipher_info_from_type(MBEDTLS_CIPHER_AES_256_ECB);
    if (info == nullptr ||
        mbedtls_cipher_setup(&context, info) != 0 ||
        mbedtls_cipher_setkey(&context, master_key.data(), 256, MBEDTLS_ENCRYPT) != 0) {
        mbedtls_cipher_free(&context);
        return output;
    }
    // CTR: kolejne bloki keystreamu to AES(counter), counter rośnie o 1
    // w ostatnich 4 bajtach (big-endian). 32-bajtowy klucz wymaga 2 bloków.
    for (std::size_t produced = 0; produced < N; produced += 16) {
        std::array<std::uint8_t, 16> block{};
        std::size_t written = 0;
        const int result = mbedtls_cipher_update(&context, iv.data(), iv.size(),
                                                 block.data(), &written);
        if (result != 0 || written != 16) break;
        const std::size_t count = std::min<std::size_t>(16, N - produced);
        std::copy_n(block.begin(), count, output.begin() + static_cast<std::ptrdiff_t>(produced));
        for (std::size_t i = 16; i-- > 12;) {
            if (++iv[i] != 0) break;
        }
    }
    mbedtls_cipher_free(&context);
    return output;
}

std::array<std::uint8_t, 12> gcm_iv(const std::array<std::uint8_t, 12>& salt,
                                    std::uint32_t ssrc, std::uint32_t roc,
                                    std::uint16_t sequence) {
    std::array<std::uint8_t, 12> iv = salt;
    const std::array<std::uint8_t, 4> ssrc_bytes{
        static_cast<std::uint8_t>(ssrc >> 24), static_cast<std::uint8_t>(ssrc >> 16),
        static_cast<std::uint8_t>(ssrc >> 8), static_cast<std::uint8_t>(ssrc)};
    const std::array<std::uint8_t, 4> roc_bytes{
        static_cast<std::uint8_t>(roc >> 24), static_cast<std::uint8_t>(roc >> 16),
        static_cast<std::uint8_t>(roc >> 8), static_cast<std::uint8_t>(roc)};
    const std::array<std::uint8_t, 2> seq_bytes{
        static_cast<std::uint8_t>(sequence >> 8), static_cast<std::uint8_t>(sequence)};
    for (std::size_t i = 0; i < 4; ++i) {
        iv[2 + i] ^= ssrc_bytes[i];
        iv[6 + i] ^= roc_bytes[i];
    }
    iv[10] ^= seq_bytes[0];
    iv[11] ^= seq_bytes[1];
    return iv;
}

}  // namespace

SrtpReceiver::SrtpReceiver() {
    cipher_ = new mbedtls_gcm_context{};
    mbedtls_gcm_init(static_cast<mbedtls_gcm_context*>(cipher_));
}

SrtpReceiver::~SrtpReceiver() {
    if (cipher_) {
        mbedtls_gcm_free(static_cast<mbedtls_gcm_context*>(cipher_));
        delete static_cast<mbedtls_gcm_context*>(cipher_);
    }
}

bool SrtpReceiver::set_material(const SrtpMaterial& material) {
    encryption_key_ = derive<32>(material.master_key, material.master_salt, 0x00);
    session_salt_ = derive<12>(material.master_key, material.master_salt, 0x02);
    const bool all_zero = std::all_of(encryption_key_.begin(), encryption_key_.end(),
                                      [](std::uint8_t b) { return b == 0; });
    if (all_zero) return false;  // wyprowadzenie nie udalo sie - nie udawajemy gotowosci
    auto* gcm = static_cast<mbedtls_gcm_context*>(cipher_);
    mbedtls_gcm_free(gcm);
    mbedtls_gcm_init(gcm);
    if (mbedtls_gcm_setkey(gcm, MBEDTLS_CIPHER_ID_AES,
                           encryption_key_.data(), 256) != 0) {
        ready_ = false;
        return false;
    }
    ready_ = true;
    have_sequence_ = false;
    highest_sequence_ = 0;
    highest_extended_ = 0;
    rollover_counter_ = 0;
    return true;
}

std::optional<std::vector<std::uint8_t>> SrtpReceiver::unprotect(
    std::span<const std::uint8_t> datagram, bool verify_tag) {
    if (!ready_ || datagram.size() < 12 + kTagLength) {
        ++failed_;
        return std::nullopt;
    }
    const std::uint8_t first = datagram[0];
    if ((first >> 6) != 2) {
        ++failed_;
        return std::nullopt;
    }
    std::size_t offset = 12 + static_cast<std::size_t>(first & 0x0f) * 4;
    if ((first & 0x10) != 0) {
        if (datagram.size() < offset + 4) {
            ++failed_;
            return std::nullopt;
        }
        const std::size_t words = bytes::be16(datagram.data() + offset + 2);
        offset += 4 + words * 4;
    }
    if (datagram.size() <= offset + kTagLength) {
        ++failed_;
        return std::nullopt;
    }

    const std::uint16_t sequence = bytes::be16(datagram.data() + 2);
    const std::uint32_t ssrc = bytes::be32(datagram.data() + 8);

    // Rollover counter liczony na rozszerzonym numerze sekwencji (ROC<<16|seq).
    // Poprzednia wersja porównywała tylko 16-bit seq i po zawinięciu 65535->0
    // zwiększała ROC przy KAŻDYM pakiecie — stąd 356947 odrzuconych po 65515
    // uwierzytelnionych w teście 600 s.
    std::uint32_t extended = (rollover_counter_ << 16) | sequence;
    if (!have_sequence_) {
        highest_extended_ = extended;
        highest_sequence_ = sequence;
        have_sequence_ = true;
    } else if (extended >= highest_extended_) {
        highest_extended_ = extended;
        highest_sequence_ = sequence;
    } else {
        const std::uint32_t candidate = ((rollover_counter_ + 1) << 16) | sequence;
        if (candidate >= highest_extended_ && candidate - highest_extended_ < 32768) {
            ++rollover_counter_;
            extended = candidate;
            highest_extended_ = candidate;
            highest_sequence_ = sequence;
        }
        // W przeciwnym razie to stary/opóźniony pakiet — ROC bez zmian,
        // uwierzytelnianie i tak go odrzuci zgodnie z RFC 3711.
    }

    const auto iv = gcm_iv(session_salt_, ssrc, rollover_counter_, sequence);
    const std::size_t ciphertext_end = verify_tag ? datagram.size() - kTagLength : datagram.size();
    if (ciphertext_end <= offset) {
        ++failed_;
        return std::nullopt;
    }
    const std::size_t ciphertext_size = ciphertext_end - offset;
    std::vector<std::uint8_t> plaintext(datagram.begin(), datagram.begin() +
                                        static_cast<std::ptrdiff_t>(ciphertext_end));
    auto* gcm = static_cast<mbedtls_gcm_context*>(cipher_);
    int result = 0;
    if (verify_tag) {
        result = mbedtls_gcm_auth_decrypt(
            gcm, ciphertext_size, iv.data(), iv.size(),
            datagram.data(), offset,
            datagram.data() + ciphertext_end, kTagLength,
            datagram.data() + offset, plaintext.data() + offset);
    } else {
        // Tryb diagnostyczny: deszyfrujemy bez porownania tagu (zrzut CSV
        // zapisuje tylko pierwsze 256 B datagramu, wiec tagu nie ma).
        std::vector<std::uint8_t> decrypted(ciphertext_size + 16);
        std::size_t written = 0;
        result = mbedtls_gcm_starts(gcm, MBEDTLS_GCM_DECRYPT, iv.data(), iv.size());
        if (result == 0) result = mbedtls_gcm_update_ad(gcm, datagram.data(), offset);
        if (result == 0) {
            result = mbedtls_gcm_update(gcm, datagram.data() + offset, ciphertext_size,
                                        decrypted.data(), decrypted.size(), &written);
        }
        if (result == 0) {
            std::array<std::uint8_t, 16> unused_tag{};
            std::size_t final_written = 0;
            result = mbedtls_gcm_finish(gcm, nullptr, 0, &final_written,
                                        unused_tag.data(), unused_tag.size());
        }
        if (result == 0 && written == ciphertext_size) {
            std::copy(decrypted.begin(), decrypted.begin() +
                      static_cast<std::ptrdiff_t>(written), plaintext.begin() +
                      static_cast<std::ptrdiff_t>(offset));
        } else if (result == 0) {
            result = -1;
        }
    }
    if (result != 0) {
        ++failed_;
        return std::nullopt;
    }
    ++authenticated_;
    return plaintext;
}

std::string SrtpReceiver::key_fingerprint() const {
    std::array<std::uint8_t, 44> input{};
    std::copy(encryption_key_.begin(), encryption_key_.end(), input.begin());
    std::copy(session_salt_.begin(), session_salt_.end(), input.begin() + 32);
    std::array<std::uint8_t, 32> digest{};
    mbedtls_sha256(input.data(), input.size(), digest.data(), 0);
    return bytes::to_hex(digest);
}

std::string material_to_key_hex(const SrtpMaterial& material) {
    const auto hex = bytes::to_hex(material.master_key);
    std::string upper(hex);
    for (char& c : upper) {
        if (c >= 'a' && c <= 'f') c = static_cast<char>(c - 'a' + 'A');
    }
    return upper;
}

std::uint32_t material_key_id(const SrtpMaterial& material) {
    return bytes::be32(material.master_salt.data() + 8);
}

SrtpMaterial generate_material() {
    SrtpMaterial material{};
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr,
                                        material.master_key.data(),
                                        static_cast<ULONG>(material.master_key.size()),
                                        BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        return material;
    }
    std::array<std::uint8_t, 4> key_id{};
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, key_id.data(),
                                        static_cast<ULONG>(key_id.size()),
                                        BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        key_id = {0x12, 0x34, 0x56, 0x78};
    }
    std::copy(key_id.begin(), key_id.end(), material.master_salt.begin() + 8);
    return material;
}

bool hex_to_material(std::string_view key_hex, std::string_view salt_hex, SrtpMaterial& out) {
    auto key = bytes::from_hex(key_hex);
    auto salt = bytes::from_hex(salt_hex);
    if (!key || key->size() != out.master_key.size() || !salt ||
        salt->size() != out.master_salt.size()) {
        return false;
    }
    std::copy(key->begin(), key->end(), out.master_key.begin());
    std::copy(salt->begin(), salt->end(), out.master_salt.begin());
    return true;
}

}  // namespace kobuz::media
