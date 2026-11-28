#include "session/handoff.h"

#include <fstream>
#include <iterator>
#include <sstream>

#include "common/json.h"

namespace kobuz {
namespace {

const json::Value* child(const json::Value* parent, std::string_view key) {
    return parent ? parent->find(key) : nullptr;
}

std::string str(const json::Value* parent, std::string_view key, std::string fallback = {}) {
    const auto* value = child(parent, key);
    if (!value || value->text().empty()) return fallback;
    return std::string(value->text());
}

unsigned num(const json::Value* parent, std::string_view key, unsigned fallback = 0) {
    const auto* value = child(parent, key);
    return value ? static_cast<unsigned>(value->integer(fallback)) : fallback;
}

void merge(SessionConfig& c, const json::Value& root) {
    // Linia 1: dane CloudMatch (token jest celowo pomijany).
    if (const auto* id = root.find("session_id")) c.session_id = std::string(id->text());
    if (const auto* id = root.find("device_id")) c.device_id = std::string(id->text());
    if (const auto* ep = root.find("endpoint")) c.wss_endpoint = std::string(ep->text());
    if (const auto* endpoints = root.find("rtsps_endpoints")) {
        if (!endpoints->items().empty()) c.rtsps_endpoint = std::string(endpoints->items().front().text());
    }
    // Token GFNJWT jest celowo pomijany - nie trzymamy go w konfiguracji.

    // Linia 2: profil wynegocjowany i ustawienia uzytkownika.
    const auto* session = root.find("session");
    const auto* profile = child(session, "negotiatedStreamProfile");
    if (const auto* codec = child(profile, "codec")) c.codec = std::string(codec->text());
    if (const auto* quality = child(profile, "colorQuality")) c.color_quality = std::string(quality->text());
    c.fps = static_cast<std::uint16_t>(num(profile, "fps", c.fps));
    const std::string resolution = str(profile, "resolution");
    if (const auto x = resolution.find('x'); x != std::string::npos) {
        try {
            c.width = static_cast<std::uint16_t>(std::stoul(resolution.substr(0, x)));
            c.height = static_cast<std::uint16_t>(std::stoul(resolution.substr(x + 1)));
        } catch (...) {
            // Wartosci domyslne z logow pozostaja w mocy.
        }
    }
    const auto* settings = root.find("settings");
    const auto* bitrate = child(settings, "maxBitrateMbps");
    if (bitrate && bitrate->number(0.0) > 0.0) {
        c.max_bitrate_kbps = static_cast<std::uint32_t>(bitrate->number(0.0) * 1000);
    }
    if (const auto* server_ip = child(session, "serverIp")) {
        const std::string ip(server_ip->text());
        if (ip != "127.0.0.1") c.peer_ip = ip;  // 127.0.0.1 to tunel RTSPS, nie peer UDP
    }

    // Linie 3 i 4: konfiguracja NVST (nvstVideo).
    c.mjolnir_port = static_cast<std::uint16_t>(num(&root, "mjolnirUdpPort", c.mjolnir_port));
    c.bundle_port = static_cast<std::uint16_t>(num(&root, "clientUdpPort", c.bundle_port));
    c.peer_video_port = static_cast<std::uint16_t>(num(&root, "videoPeerPort", c.peer_video_port));
    c.peer_video_port_end = static_cast<std::uint16_t>(num(&root, "videoPeerPortEnd", c.peer_video_port_end));
    c.packet_size = num(&root, "packetSize", c.packet_size);
    c.hid_device_mask = static_cast<std::uint16_t>(num(&root, "hidDeviceMask", c.hid_device_mask));
    c.reorder_window_packets = num(&root, "reorderWindowPackets", c.reorder_window_packets);
    c.timeout_ms = num(&root, "timeoutMs", c.timeout_ms);
    c.startup_timeout_ms = num(&root, "startupTimeoutMs", c.startup_timeout_ms);
    if (const auto* ip = root.find("videoPeerIp")) c.peer_ip = std::string(ip->text());
    if (const auto* peer = root.find("bundlePeerIp")) {
        if (c.peer_ip.empty()) c.peer_ip = std::string(peer->text());
    }
    if (const auto* profile_name = root.find("srtpProfile")) {
        c.srtp_profile = std::string(profile_name->text());
    }
    if (const auto* key = root.find("srtpAesKeyHex")) {
        c.srtp_key_hex = std::string(key->text());
        c.has_srtp_key = !c.srtp_key_hex.empty();
    }
    if (const auto* ufrag = root.find("localIceUsernameFragment")) {
        c.ice_ufrag = std::string(ufrag->text());
    }
    if (const auto* password = root.find("localIcePassword")) {
        c.ice_password = std::string(password->text());
    }
    if (const auto* fingerprint = root.find("localDtlsFingerprint")) {
        c.local_dtls_fingerprint = std::string(fingerprint->text());
    }
    const auto* audio = root.find("audioTrack");
    c.audio_payload_type = static_cast<std::uint8_t>(num(audio, "payloadType", c.audio_payload_type));
    c.audio_clock_hz = num(audio, "clockRateHz", c.audio_clock_hz);
    c.audio_channels = static_cast<std::uint8_t>(num(audio, "channels", c.audio_channels));
}

}  // namespace

bool load_handoff(std::string_view path, SessionConfig& out, std::string& error) {
    std::ifstream file(std::string(path), std::ios::binary);
    if (!file) {
        error = "Nie mozna otworzyc handoffu: " + std::string(path);
        return false;
    }
    const std::string content((std::istreambuf_iterator<char>(file)),
                              std::istreambuf_iterator<char>());
    std::size_t pos = 0;
    std::size_t parsed = 0;
    while (pos < content.size()) {
        const std::string_view rest(content.data() + pos, content.size() - pos);
        if (rest.find_first_not_of(" \t\r\n") == std::string_view::npos) break;
        std::size_t consumed = 0;
        auto value = json::parse_one(rest, consumed, error);
        if (!value || consumed == 0) {
            if (error.empty()) error = "Nieznany blad JSON";
            error = "Dokument " + std::to_string(parsed + 1) + ": " + error;
            return false;
        }
        merge(out, *value);
        pos += consumed;
        ++parsed;
    }
    if (parsed == 0) {
        error = "Handoff nie zawiera zadnego obiektu JSON";
        return false;
    }
    if (out.session_id.empty()) {
        error = "Handoff nie zawiera session_id";
        return false;
    }
    return true;
}

}  // namespace kobuz
