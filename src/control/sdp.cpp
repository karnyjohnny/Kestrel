#include "control/sdp.h"

#include <charconv>
#include <sstream>

namespace kobuz::sdp {
namespace {

std::string key_of(std::string_view line) {
    // linia ma postac `a=klucz:wartosc`; klucz moze zawierac [0], '.', '-'.
    const std::size_t start = line.substr(0, 2) == "a=" ? 2 : 0;
    const std::size_t colon = line.find(':', start);
    if (colon == std::string_view::npos) return std::string(line.substr(start));
    return std::string(line.substr(start, colon - start));
}

std::string value_of(std::string_view line) {
    const std::size_t start = line.substr(0, 2) == "a=" ? 2 : 0;
    const std::size_t colon = line.find(':', start);
    if (colon == std::string_view::npos) return {};
    // Wartosci w DESCRIBE maja czasem spacje po dwukropku.
    std::size_t first = colon + 1;
    while (first < line.size() && (line[first] == ' ' || line[first] == '\t')) ++first;
    std::size_t last = line.size();
    while (last > first && (line[last - 1] == ' ' || line[last - 1] == '\t' ||
                            line[last - 1] == '\r')) {
        --last;
    }
    return std::string(line.substr(first, last - first));
}

}  // namespace

void Attributes::add_line(std::string_view line) {
    if (line.substr(0, 2) != "a=") return;
    auto key = key_of(line);
    if (key.empty()) return;
    values_[std::move(key)] = value_of(line);
}

std::optional<std::string_view> Attributes::get(std::string_view key) const noexcept {
    const auto it = values_.find(std::string(key));
    if (it == values_.end()) return std::nullopt;
    return std::string_view(it->second);
}

std::uint32_t Attributes::get_uint(std::string_view key, std::uint32_t fallback) const noexcept {
    const auto value = get(key);
    if (!value) return fallback;
    std::uint32_t result = 0;
    const auto [end, error] = std::from_chars(value->data(), value->data() + value->size(), result);
    return error == std::errc{} && end == value->data() + value->size() ? result : fallback;
}

bool Attributes::get_bool(std::string_view key, bool fallback) const noexcept {
    const auto value = get(key);
    if (!value) return fallback;
    if (*value == "1" || *value == "true") return true;
    if (*value == "0" || *value == "false") return false;
    return fallback;
}

std::string build_announce(const AnnounceInput& i) {
    std::ostringstream s;
    s << "v=0\r\n"
         "o=unknown 0 14 IN IPv4 127.0.0.1\r\n"
         "s=NVIDIA Streaming Client\r\n";
    s << "a=x-nv-video[0].clientViewportWd:" << i.width << "\r\n";
    s << "a=x-nv-video[0].clientViewportHt:" << i.height << "\r\n";
    s << "a=x-nv-video[0].maxCodecProfile:3\r\n";
    s << "a=x-nv-video[0].maxCodecLevel:51\r\n";
    s << "a=x-nv-video[0].maxH264Profile:3\r\n";
    s << "a=x-nv-video[0].maxH264Level:51\r\n";
    s << "a=x-nv-video[0].updateSplitEncodeStateDynamically:1\r\n";
    s << "a=x-nv-video[0].packetSize:" << i.packet_size << "\r\n";
    s << "a=x-nv-video[0].enableRtpNack:" << (i.enable_nack ? 1 : 0) << "\r\n";
    s << "a=x-nv-video[0].framePacing.mode:" << static_cast<unsigned>(i.frame_pacing_mode) << "\r\n";
    s << "a=x-nv-video[0].maxNumReferenceFrames:0\r\n";
    s << "a=x-nv-video[0].prefilterParams.prefilterMode:0\r\n";
    s << "a=x-nv-video[0].prefilterParams.prefilterModel:4\r\n";
    s << "a=x-nv-video[0].prefilterParams.denoiseLevel:0\r\n";
    s << "a=x-nv-video[0].prefilterParams.sharpnessLevel:0\r\n";
    s << "a=x-nv-video[0].encoderCscMode:2\r\n";
    s << "a=x-nv-video[0].encoderHdrCscMode:4\r\n";
    s << "a=x-nv-video[0].maxFPS:" << i.fps << "\r\n";
    s << "a=x-nv-video[0].initialBitrateKbps:" << i.bitrate_kbps << "\r\n";
    s << "a=x-nv-video[0].initialPeakBitrateKbps:" << i.bitrate_kbps << "\r\n";
    s << "a=x-nv-vqos[0].bitStreamFormat:0\r\n"
         "a=x-nv-vqos[0].drc.enable:0\r\n"
         "a=x-nv-vqos[0].dfc.adjustResAndFps:0\r\n";
    s << "a=x-nv-vqos[0].bw.maximumBitrateKbps:" << i.bitrate_kbps << "\r\n";
    s << "a=x-nv-vqos[0].dynamicStreamingMode:0\r\n";
    s << "a=x-nv-ri.enablePartiallyReliableTransferHid:-1\r\n";
    s << "a=x-nv-bwe.useOwdCongestionControl:1\r\n";
    s << "a=x-nv-runtime.audioSrtp:0\r\n"
         "a=x-nv-runtime.micSrtp:0\r\n"
         "a=x-nv-runtime.mouseCursorCapture:3\r\n"
         "a=x-nv-runtime.mimicRemoteCursor:0\r\n"
         "a=x-nv-runtime.videoSrtp:1\r\n";
    s << "a=x-nv-runtime.encryptionKey:" << i.encryption_key_hex << "\r\n";
    s << "a=x-nv-runtime.encryptionKeyId:" << i.encryption_key_id << "\r\n";
    s << "a=x-nv-general.clientPorts.video:0\r\n"
         "a=x-nv-general.clientPorts.audio:0\r\n"
         "a=x-nv-general.clientPorts.mic:0\r\n"
         "a=x-nv-general.clientPorts.control:0\r\n"
         "a=x-nv-general.clientPorts.bundle:0\r\n"
         "a=x-nv-general.clientPorts.session:0\r\n";
    s << "a=x-nv-general.clientPorts.useReserved:1\r\n"
         "a=x-nv-general.clientPorts.fallbackDynamic:1\r\n";
    s << "a=x-nv-general.clientPorts.localAddress:" << i.local_address << "\r\n";
    s << "a=x-nv-general.nativeRtcOnBundlePort:1\r\n"
         "a=x-nv-general.rtcVideoOnNativeBundle:0\r\n"
         "a=x-nv-general.rtcAudioOnNativeBundle:1\r\n"
         "a=x-nv-general.rtcDataChannelOnNativeBundle:1\r\n"
         "a=x-nv-general.enableUnifiedSocket:0\r\n"
         "a=x-nv-general.rtcpOnSctp:1\r\n";
    s << "a=x-nv-general.clientPorts.useReserved:1\r\n"
         "a=x-nv-general.clientPorts.fallbackDynamic:1\r\n";
    s << "a=x-nv-general.clientBundlePort:" << i.client_bundle_port << "\r\n";
    s << "a=x-nv-general.iceUserNameFragmentV2:" << i.ice_ufrag << "\r\n";
    s << "a=x-nv-general.icePasswordV2:" << i.ice_password << "\r\n";
    s << "a=x-nv-general.dtlsFingerprintV2:" << i.dtls_fingerprint << "\r\n";
    s << "a=ice-options:trickle\r\n";
    s << "a=ice-ufrag:" << i.ice_ufrag << "\r\n";
    s << "a=ice-pwd:" << i.ice_password << "\r\n";
    s << "a=fingerprint:sha-256 " << i.dtls_fingerprint << "\r\n";
    s << "a=setup:actpass\r\n";
    s << "a=candidate:1 1 udp 2122260223 " << i.local_address << ' '
      << i.client_bundle_port << " typ host\r\n";
    s << "a=x-nv-general.rtcMicOnNativeBundle:" << (i.mic_on_bundle ? 1 : 0) << "\r\n";
    s << "a=x-nv-mic.micSsrcConfig.senderSsrc:1\r\n";
    s << "a=x-nv-video[0].bitDepth:" << static_cast<unsigned>(i.bit_depth) << "\r\n";
    s << "a=x-nv-video[0].chromaFormat:" << static_cast<unsigned>(i.chroma_format) << "\r\n";
    s << "t=0 0\r\n"
         "m=video 5004\r\n"
         "c=IN IP4 0.0.0.0\r\n"
         "i=DeviceString, DeviceName\r\n";
    return s.str();
}

}  // namespace kobuz::sdp
