#include "media/audio_srtp.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>

#include <mbedtls/cipher.h>
#include <mbedtls/gcm.h>
#include <mbedtls/md.h>
#include <mbedtls/sha256.h>

#include "common/bytes.h"
#include "common/debug_log.h"

namespace kobuz::media {
namespace {

// RFC 3711 §4.3.1: AES-ECB(master_key, master_salt z xorem labelu na
// pozycji 7 || 16-bit round). Ta sama regula co w srtp.cpp dla wideo.
std::vector<std::uint8_t> derive(std::span<const std::uint8_t> master_key,
                                 std::span<const std::uint8_t> master_salt,
                                 std::uint8_t label, std::size_t out_length) {
    std::vector<std::uint8_t> output(out_length, 0);
    std::array<std::uint8_t, 16> input{};
    std::copy(master_salt.begin(), master_salt.end(), input.begin());
    input[7] ^= label;

    mbedtls_cipher_context_t context{};
    mbedtls_cipher_init(&context);
    const auto* info = master_key.size() == 32
                           ? mbedtls_cipher_info_from_type(MBEDTLS_CIPHER_AES_256_ECB)
                           : mbedtls_cipher_info_from_type(MBEDTLS_CIPHER_AES_128_ECB);
    if (info == nullptr || mbedtls_cipher_setup(&context, info) != 0 ||
        mbedtls_cipher_setkey(&context, master_key.data(),
                              static_cast<int>(master_key.size() * 8),
                              MBEDTLS_ENCRYPT) != 0) {
        mbedtls_cipher_free(&context);
        return {};
    }
    std::uint16_t round = 0;
    for (std::size_t produced = 0; produced < out_length; produced += 16, ++round) {
        input[14] = static_cast<std::uint8_t>(round >> 8);
        input[15] = static_cast<std::uint8_t>(round & 0xff);
        std::array<std::uint8_t, 16> block{};
        std::size_t written = 0;
        if (mbedtls_cipher_update(&context, input.data(), input.size(),
                                  block.data(), &written) != 0 || written != 16) {
            output.assign(out_length, 0);
            break;
        }
        const std::size_t count = std::min<std::size_t>(16, out_length - produced);
        std::copy_n(block.begin(), count, output.begin() + static_cast<std::ptrdiff_t>(produced));
    }
    mbedtls_cipher_free(&context);
    return output;
}

// RFC 3711 §4.1.1: IV = (salt*2^16) XOR (SSRC*2^64) XOR (i*2^16),
// gdzie i = ROC||SEQ (48 bitow). W 16 bajtach: salt 0..13, SSRC 4..7,
// ROC 8..11, SEQ 12..13, dwa ostatnie bajty zerowe.
std::array<std::uint8_t, 16> cm_iv(std::span<const std::uint8_t> salt,
                                   std::uint32_t ssrc, std::uint32_t roc,
                                   std::uint16_t sequence) {
    std::array<std::uint8_t, 16> iv{};
    std::copy(salt.begin(), salt.end(), iv.begin());
    const std::array<std::uint8_t, 4> ssrc_bytes{
        static_cast<std::uint8_t>(ssrc >> 24), static_cast<std::uint8_t>(ssrc >> 16),
        static_cast<std::uint8_t>(ssrc >> 8), static_cast<std::uint8_t>(ssrc)};
    const std::array<std::uint8_t, 4> roc_bytes{
        static_cast<std::uint8_t>(roc >> 24), static_cast<std::uint8_t>(roc >> 16),
        static_cast<std::uint8_t>(roc >> 8), static_cast<std::uint8_t>(roc)};
    for (std::size_t i = 0; i < 4; ++i) {
        iv[4 + i] ^= ssrc_bytes[i];
        iv[8 + i] ^= roc_bytes[i];
    }
    iv[12] ^= static_cast<std::uint8_t>(sequence >> 8);
    iv[13] ^= static_cast<std::uint8_t>(sequence & 0xff);
    return iv;
}

// RFC 7714 §8.1: GCM IV = salt XOR (0x0000 || SSRC || ROC || seq).
std::array<std::uint8_t, 12> gcm_iv(std::span<const std::uint8_t> salt,
                                    std::uint32_t ssrc, std::uint32_t roc,
                                    std::uint16_t sequence) {
    std::array<std::uint8_t, 12> iv{};
    std::copy(salt.begin(), salt.end(), iv.begin());
    const std::array<std::uint8_t, 4> parts[] = {
        {static_cast<std::uint8_t>(ssrc >> 24), static_cast<std::uint8_t>(ssrc >> 16),
         static_cast<std::uint8_t>(ssrc >> 8), static_cast<std::uint8_t>(ssrc)},
        {static_cast<std::uint8_t>(roc >> 24), static_cast<std::uint8_t>(roc >> 16),
         static_cast<std::uint8_t>(roc >> 8), static_cast<std::uint8_t>(roc)}};
    for (std::size_t i = 0; i < 4; ++i) {
        iv[2 + i] ^= parts[0][i];
        iv[6 + i] ^= parts[1][i];
    }
    iv[10] ^= static_cast<std::uint8_t>(sequence >> 8);
    iv[11] ^= static_cast<std::uint8_t>(sequence & 0xff);
    return iv;
}

int constant_time_compare(const std::uint8_t* a, const std::uint8_t* b, std::size_t n) {
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < n; ++i) difference |= static_cast<std::uint8_t>(a[i] ^ b[i]);
    return difference;
}

}  // namespace

AudioSrtpReceiver::AudioSrtpReceiver() {
    cipher_ = new mbedtls_gcm_context{};
    mbedtls_gcm_init(static_cast<mbedtls_gcm_context*>(cipher_));
    hmac_ = new mbedtls_md_context_t{};
    mbedtls_md_init(static_cast<mbedtls_md_context_t*>(hmac_));
}

AudioSrtpReceiver::~AudioSrtpReceiver() {
    if (cipher_) {
        mbedtls_gcm_free(static_cast<mbedtls_gcm_context*>(cipher_));
        delete static_cast<mbedtls_gcm_context*>(cipher_);
    }
    if (hmac_) {
        mbedtls_md_free(static_cast<mbedtls_md_context_t*>(hmac_));
        delete static_cast<mbedtls_md_context_t*>(hmac_);
    }
}

bool AudioSrtpReceiver::set_material(std::span<const std::uint8_t> kmi,
                                     std::uint16_t profile, bool client_active,
                                     std::string& error, std::size_t tag_override,
                                     std::size_t mki_length) {
    std::size_t key_length = 0, salt_length = 0, auth_tag = 0;
    switch (profile) {
        case 0x0001: case 0x0002:
            key_length = 16; salt_length = 14; auth_tag = profile == 0x0001 ? 10 : 4;
            mode_ = Mode::AesCmSha1; break;
        case 0x0003: case 0x0004:
            key_length = 32; salt_length = 14; auth_tag = profile == 0x0003 ? 10 : 4;
            mode_ = Mode::AesCmSha1; break;
        case 0x0006:
            key_length = 32; salt_length = 12; auth_tag = 16;
            mode_ = Mode::AesGcm; break;
        case 0x0005:
            key_length = 16; salt_length = 12; auth_tag = 16;
            mode_ = Mode::AesGcm; break;
        default:
            error = "Nieobslugiwany profil SRTP: " + std::to_string(profile);
            mode_ = Mode::None;
            return false;
    }
    if (kmi.size() != 2 * key_length + 2 * salt_length) {
        error = "Zla dlugosc KMI: " + std::to_string(kmi.size());
        mode_ = Mode::None;
        return false;
    }
    // KMI = [client_key | server_key | client_salt | server_salt].
    // Odbior uzywa polowki nadawcy (server), gdy klient jest DTLS active.
    // KMI = [client_key(K) | server_key(K) | client_salt(S) | server_salt(S)].
    // Klient aktywny -> polowka serwera: klucz K, salt 2K+S.
    const std::size_t half = client_active ? key_length : 0;
    const std::size_t salt_half = client_active ? 2 * key_length + salt_length
                                                : 2 * key_length;
    const auto master_key = kmi.subspan(half, key_length);
    const auto master_salt = kmi.subspan(salt_half, salt_length);

    cipher_key_length_ = key_length;
    cipher_key_ = derive(master_key, master_salt, 0x00, key_length);
    session_salt_ = derive(master_key, master_salt, 0x02, salt_length);
    tag_length_ = tag_override != 0 ? tag_override : auth_tag;
    mki_length_ = mki_length;
    if (mode_ == Mode::AesCmSha1) {
        auth_key_ = derive(master_key, master_salt, 0x01, 20);
    }
    if (cipher_key_.empty() || session_salt_.empty() ||
        std::all_of(cipher_key_.begin(), cipher_key_.end(),
                    [](std::uint8_t b) { return b == 0; })) {
        error = "Wyprowadzenie kluczy SRTP nie udalo sie";
        mode_ = Mode::None;
        return false;
    }
    auto* gcm = static_cast<mbedtls_gcm_context*>(cipher_);
    mbedtls_gcm_free(gcm);
    mbedtls_gcm_init(gcm);
    if (mode_ == Mode::AesGcm &&
        mbedtls_gcm_setkey(gcm, MBEDTLS_CIPHER_ID_AES, cipher_key_.data(),
                           static_cast<int>(key_length * 8)) != 0) {
        error = "mbedtls_gcm_setkey nie udal sie";
        mode_ = Mode::None;
        return false;
    }
    auto* md = static_cast<mbedtls_md_context_t*>(hmac_);
    mbedtls_md_free(md);
    mbedtls_md_init(md);
    have_sequence_ = false;
    highest_extended_ = 0;
    rollover_counter_ = 0;
    if (std::getenv("KOBUZ_AUDIO_DUMP") != nullptr) {
        std::ofstream dump("kobuz_debug/audio_session_key.bin", std::ios::binary);
        if (dump) {
            dump.write(reinterpret_cast<const char*>(cipher_key_.data()),
                       static_cast<std::streamsize>(cipher_key_.size()));
            dump.write(reinterpret_cast<const char*>(session_salt_.data()),
                       static_cast<std::streamsize>(session_salt_.size()));
        }
    }
    KLOG("audio", "SRTP gotowy profile=0x" << std::hex << profile << std::dec
         << " klucz=" << key_length << " B salt=" << salt_length << " B tag=" << tag_length_);
    return true;
}

std::optional<std::vector<std::uint8_t>> AudioSrtpReceiver::unprotect(
    std::span<const std::uint8_t> datagram, bool verify_tag) {
    if (mode_ == Mode::None || datagram.size() < 12 + tag_length_ + mki_length_) {
        ++failed_;
        return std::nullopt;
    }
    if ((datagram[0] >> 6) != 2) {
        ++failed_;
        return std::nullopt;
    }
    std::size_t offset = 12 + static_cast<std::size_t>(datagram[0] & 0x0f) * 4;
    if ((datagram[0] & 0x10) != 0) {
        if (datagram.size() < offset + 4) { ++failed_; return std::nullopt; }
        const std::size_t words = bytes::be16(datagram.data() + offset + 2);
        offset += 4 + words * 4;
    }
    if (datagram.size() <= offset + tag_length_ + mki_length_) { ++failed_; return std::nullopt; }

    const std::uint16_t sequence = bytes::be16(datagram.data() + 2);
    const std::uint32_t ssrc = bytes::be32(datagram.data() + 8);
    std::uint32_t extended = (rollover_counter_ << 16) | sequence;
    if (!have_sequence_) {
        highest_extended_ = extended;
        have_sequence_ = true;
    } else if (extended >= highest_extended_) {
        highest_extended_ = extended;
    } else {
        const std::uint32_t candidate = ((rollover_counter_ + 1) << 16) | sequence;
        if (candidate >= highest_extended_ && candidate - highest_extended_ < 32768) {
            ++rollover_counter_;
            extended = candidate;
            highest_extended_ = candidate;
        } else {
            ++failed_;
            return std::nullopt;  // stary/opozniony pakiet
        }
    }

    const std::size_t ciphertext_end = datagram.size() - tag_length_ - mki_length_;
    const std::size_t ciphertext_size = ciphertext_end - offset;
    std::vector<std::uint8_t> plaintext(datagram.begin(),
                                        datagram.begin() + static_cast<std::ptrdiff_t>(ciphertext_end));

    if (mode_ == Mode::AesGcm) {
        const auto iv = gcm_iv(session_salt_, ssrc, rollover_counter_, sequence);
        auto* gcm = static_cast<mbedtls_gcm_context*>(cipher_);
        if (verify_tag) {
            if (mbedtls_gcm_auth_decrypt(gcm, ciphertext_size, iv.data(), iv.size(),
                                         datagram.data(), offset,
                                         datagram.data() + ciphertext_end + mki_length_, tag_length_,
                                         datagram.data() + offset,
                                         plaintext.data() + offset) != 0) {
                ++failed_;
                return std::nullopt;
            }
        } else {
            std::vector<std::uint8_t> decrypted(ciphertext_size + 16, 0);
            std::size_t written = 0, final_written = 0;
            int result = mbedtls_gcm_starts(gcm, MBEDTLS_GCM_DECRYPT, iv.data(), iv.size());
            if (result == 0) result = mbedtls_gcm_update_ad(gcm, datagram.data(), offset);
            if (result == 0) {
                result = mbedtls_gcm_update(gcm, datagram.data() + offset, ciphertext_size,
                                            decrypted.data(), decrypted.size(), &written);
            }
            std::array<std::uint8_t, 16> unused_tag{};
            if (result == 0) {
                result = mbedtls_gcm_finish(gcm, nullptr, 0, &final_written,
                                            unused_tag.data(), unused_tag.size());
            }
            if (result != 0 || written != ciphertext_size) { ++failed_; return std::nullopt; }
            std::copy_n(decrypted.begin(), ciphertext_size, plaintext.begin() + offset);
        }
    } else {
        const auto iv = cm_iv(session_salt_, ssrc, rollover_counter_, sequence);
        mbedtls_cipher_context_t context{};
        mbedtls_cipher_init(&context);
        const auto* info = cipher_key_length_ == 32
                               ? mbedtls_cipher_info_from_type(MBEDTLS_CIPHER_AES_256_CTR)
                               : mbedtls_cipher_info_from_type(MBEDTLS_CIPHER_AES_128_CTR);
        std::size_t written = 0;
        int result = info == nullptr ? -1 : mbedtls_cipher_setup(&context, info);
        if (result == 0) result = mbedtls_cipher_setkey(&context, cipher_key_.data(),
                                                        static_cast<int>(cipher_key_length_ * 8),
                                                        MBEDTLS_DECRYPT);
        if (result == 0) result = mbedtls_cipher_set_iv(&context, iv.data(), iv.size());
        if (result == 0) {
            result = mbedtls_cipher_update(&context, datagram.data() + offset,
                                           ciphertext_size, plaintext.data() + offset,
                                           &written);
        }
        mbedtls_cipher_free(&context);
        if (result != 0 || written != ciphertext_size) { ++failed_; return std::nullopt; }

        if (!verify_tag) {
            ++authenticated_;
            return plaintext;
        }
        // RFC 3711 §4.2: HMAC-SHA1(header || ciphertext || ROC), tag obciety
        // do 10 B (profil _80) lub 4 B (_32).
        // SRTP autoryzuje zaszyfrowany payload (encryption before auth) —
        // nie liczymy HMAC po deszyfracji.
        std::vector<std::uint8_t> mac_input(datagram.begin(),
                                            datagram.begin() + static_cast<std::ptrdiff_t>(ciphertext_end));
        const std::uint32_t roc = rollover_counter_;
        const std::array<std::uint8_t, 4> roc_bytes{
            static_cast<std::uint8_t>(roc >> 24), static_cast<std::uint8_t>(roc >> 16),
            static_cast<std::uint8_t>(roc >> 8), static_cast<std::uint8_t>(roc)};
        mac_input.insert(mac_input.end(), roc_bytes.begin(), roc_bytes.end());
        std::array<std::uint8_t, 20> digest{};
        const auto* md_info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
        if (md_info == nullptr ||
            mbedtls_md_hmac(md_info, auth_key_.data(), auth_key_.size(),
                            mac_input.data(), mac_input.size(), digest.data()) != 0 ||
            constant_time_compare(digest.data(),
                                  datagram.data() + ciphertext_end + mki_length_,
                                  tag_length_) != 0) {
            ++failed_;
            return std::nullopt;
        }
    }
    ++authenticated_;
    return plaintext;
}

int audio_srtp_selftest() {
    int failures = 0;
    const auto master_key = bytes::from_hex("E1F97A0D3E018BE0D64FA32C06DE4139");
    const auto master_salt = bytes::from_hex("0EC675AD498AFEEBB6960B3AABE6");
    if (!master_key || !master_salt) return 1;
    const auto expected_key = bytes::from_hex("C61E7A93744F39EE10734AFE3FF7A087");
    const auto expected_salt = bytes::from_hex("30CBBC08863D8C85D49DB34A9AE1");
    const auto expected_auth = bytes::from_hex("CEBE321F6FF7716B6FD4AB49AF256A156D38BAA4");
    if (!expected_key || !expected_salt || !expected_auth) return 1;
    const auto key = derive(*master_key, *master_salt, 0x00, 16);
    const auto salt = derive(*master_key, *master_salt, 0x02, 14);
    const auto auth = derive(*master_key, *master_salt, 0x01, 20);
    if (key != *expected_key) {
        std::cerr << "  RFC key: " << bytes::to_hex(key) << " != " << bytes::to_hex(*expected_key) << '\n';
        ++failures;
    }
    if (salt != *expected_salt) {
        std::cerr << "  RFC salt: " << bytes::to_hex(salt) << " != " << bytes::to_hex(*expected_salt) << '\n';
        ++failures;
    }
    if (auth != *expected_auth) {
        std::cerr << "  RFC auth: " << bytes::to_hex(auth) << " != " << bytes::to_hex(*expected_auth) << '\n';
        ++failures;
    }

    // Wektor AES-CM z B.2: salt juz przesuniety (F0F1..FD0000),
    // SSRC=0, ROC=0, seq=0 — pierwszy blok strumienia kluczowego.
    const auto shifted_salt = bytes::from_hex("F0F1F2F3F4F5F6F7F8F9FAFBFCFD0000");
    const auto expected_block = bytes::from_hex("E03EAD0935C95E80E166B16DD92B4EB4");
    if (!shifted_salt || !expected_block || shifted_salt->size() != 16) return failures + 1;
    mbedtls_cipher_context_t context{};
    mbedtls_cipher_init(&context);
    const auto* info = mbedtls_cipher_info_from_type(MBEDTLS_CIPHER_AES_128_ECB);
    const auto vector_key = bytes::from_hex("2B7E151628AED2A6ABF7158809CF4F3C");
    if (!vector_key || !info ||
        mbedtls_cipher_setup(&context, info) != 0 ||
        mbedtls_cipher_setkey(&context, vector_key->data(), 128, MBEDTLS_ENCRYPT) != 0) {
        ++failures;
    } else {
        std::array<std::uint8_t, 16> block{};
        std::size_t written = 0;
        if (mbedtls_cipher_update(&context, shifted_salt->data(), 16, block.data(),
                                  &written) != 0 ||
            std::vector<std::uint8_t>(block.begin(), block.end()) != *expected_block) {
            ++failures;
        }
    }
    mbedtls_cipher_free(&context);

    // RFC 7714 §16.2.2: AEAD_AES_256_GCM decryption wektor.
    const auto gcm_salt = bytes::from_hex("517569642070726f2071756f");
    const auto gcm_expected_iv = bytes::from_hex("51753c6580c2726f20718414");
    const auto gcm_key = bytes::from_hex(
        "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    const auto gcm_packet = bytes::from_hex(
        "8040f17b8041f8d35501a0b232b1de78a822fe12ef9f78fa332e33aa"
        "b18012389a58e2f3b50b2a0276ffae0f1ba63799b87b7aa3db36dfff"
        "d6b0f9bb7878d7a76c13");
    if (!gcm_salt || !gcm_expected_iv || !gcm_key || !gcm_packet ||
        gcm_salt->size() != 12) {
        return failures + 1;
    }
    const auto iv = gcm_iv(*gcm_salt, 0x5501a0b2, 0, 0xf17b);
    {
        std::string xored;
        for (std::size_t i = 0; i < iv.size(); ++i) {
            char text[4]{};
            std::snprintf(text, sizeof(text), "%02x", (*gcm_salt)[i] ^ iv[i]);
            xored += text;
        }
        std::cerr << "  RFC salt: " << bytes::to_hex(*gcm_salt)
                  << " xor=" << xored << " ivbytes=";
        for (auto b : iv) std::cerr << static_cast<unsigned>(b) << ' ';
        std::cerr << '\n';
    }
    if (std::vector<std::uint8_t>(iv.begin(), iv.end()) != *gcm_expected_iv) {
        std::cerr << "  RFC IV: " << bytes::to_hex(iv) << " != "
                  << bytes::to_hex(*gcm_expected_iv) << '\n';
        ++failures;
    }
    // Ostatnie 16 B to tag GCM; dane od 12 do size-16 to szyfrogram.
    std::vector<std::uint8_t> plain(gcm_packet->size() - 16, 0);
    mbedtls_gcm_context gcm{};
    mbedtls_gcm_init(&gcm);
    int result = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES,
                                    gcm_key->data(), 256);
    if (result == 0) {
        result = mbedtls_gcm_auth_decrypt(
            &gcm, gcm_packet->size() - 12 - 16, iv.data(), iv.size(),
            gcm_packet->data(), 12,
            gcm_packet->data() + gcm_packet->size() - 16, 16,
            gcm_packet->data() + 12, plain.data() + 12);
    }
    mbedtls_gcm_free(&gcm);
    if (result != 0) {
        std::cerr << "  RFC GCM auth_decrypt result=" << result << '\n';
        ++failures;
    }
    return failures;
}

std::optional<std::uint8_t> AudioSrtpReceiver::probe_first_byte(
    std::span<const std::uint8_t> datagram, std::uint32_t ssrc,
    std::uint32_t roc) const {
    if (mode_ != Mode::AesCmSha1 || datagram.size() < 13) return std::nullopt;
    const std::uint16_t sequence = bytes::be16(datagram.data() + 2);
    const auto iv = cm_iv(session_salt_, ssrc, roc, sequence);
    mbedtls_cipher_context_t context{};
    mbedtls_cipher_init(&context);
    const auto* info = cipher_key_length_ == 32
                           ? mbedtls_cipher_info_from_type(MBEDTLS_CIPHER_AES_256_ECB)
                           : mbedtls_cipher_info_from_type(MBEDTLS_CIPHER_AES_128_ECB);
    if (!info || mbedtls_cipher_setup(&context, info) != 0 ||
        mbedtls_cipher_setkey(&context, cipher_key_.data(),
                              static_cast<int>(cipher_key_length_ * 8),
                              MBEDTLS_ENCRYPT) != 0) {
        mbedtls_cipher_free(&context);
        return std::nullopt;
    }
    std::array<std::uint8_t, 16> block{};
    std::size_t written = 0;
    const int result = mbedtls_cipher_update(&context, iv.data(), iv.size(),
                                             block.data(), &written);
    mbedtls_cipher_free(&context);
    if (result != 0 || written != 16) return std::nullopt;
    return static_cast<std::uint8_t>(datagram[12] ^ block[0]);
}

std::string AudioSrtpReceiver::key_fingerprint() const {
    std::vector<std::uint8_t> input = cipher_key_;
    input.insert(input.end(), session_salt_.begin(), session_salt_.end());
    std::array<std::uint8_t, 32> digest{};
    mbedtls_sha256(input.data(), input.size(), digest.data(), 0);
    return bytes::to_hex(digest);
}

}  // namespace kobuz::media
