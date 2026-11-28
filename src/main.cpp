// kobuz — natywny klient NVST (port koncepcyjny OpenNOW na C++20/Win32).
// Obecnie M1: narzedzia i konfiguracja. Kolejne kamienie milowe dodaja
// sygnalizacje, transport, media i wejscie.
#include "common/bytes.h"
#include "common/debug_log.h"
#include "common/json.h"
#include "control/rtsp.h"
#include "control/sdp.h"
#include "input/nvst_input.h"
#include "input/raw_input_win.h"
#include "media/audio_player.h"
#include "media/audio_rx.h"
#include "media/audio_srtp.h"
#include "media/d3d11_player.h"
#include "media/h264_decoder.h"
#include "media/srtp.h"
#include "media/video_rx.h"
#include "media/wire.h"
#include "net/dtls_client.h"
#include "net/sctp_client.h"
#include "net/stun.h"
#include "net/udp_socket.h"
#include "selftest.h"
#include "session/config.h"
#include "session/handoff.h"

extern "C" {
#include <mbedtls/md.h>
#include <mbedtls/ssl.h>
}

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <deque>
#include <fstream>
#include <functional>
#include <sstream>
#include <iostream>
#include <iterator>
#include <ranges>
#include <random>
#include <string>
#include <thread>
#include <string_view>
#include <vector>

namespace {

std::atomic<std::uint64_t> g_live_input_events{0};
bool g_free_tier_clock = false;  // --free-tier: zegar pozostałego czasu w overlayu

// Wątek utrzymujący input: keepalive 0x0200 / 3 s. Anti-AFK to F13 co 60 s
// i TYLKO przy otwartym overlayzie — nigdy ruch myszy ani kliknięcie.
class InputPump {
public:
    void start(kobuz::net::SctpClient* sctp, void* stream_window) {
        sctp_ = sctp;
        window_ = static_cast<HWND>(stream_window);
        timing_enabled_ = std::getenv("KOBUZ_INPUT_TIMING") != nullptr;
        raw_.start(window_);
        worker_ = std::thread([this]() {
            using namespace std::chrono;
            const char* priority_env = std::getenv("KOBUZ_THREAD_PRIORITY");
            const bool priority_opt_out =
                priority_env != nullptr && std::string(priority_env) == "0";
            if (!priority_opt_out) {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
            }
            const char* flush_env = std::getenv("KOBUZ_MOUSE_FLUSH_MS");
            int flush_ms = 4;
            if (flush_env != nullptr) {
                try {
                    flush_ms = std::clamp(std::stoi(flush_env), 1, 16);
                } catch (...) {
                    flush_ms = 4;
                }
            }
            LARGE_INTEGER qpc_frequency{};
            if (timing_enabled_) QueryPerformanceFrequency(&qpc_frequency);
            const auto qpc_now = []() {
                LARGE_INTEGER timestamp{};
                QueryPerformanceCounter(&timestamp);
                return static_cast<std::uint64_t>(timestamp.QuadPart);
            };
            const auto qpc_to_us = [&qpc_frequency](std::uint64_t ticks) {
                if (qpc_frequency.QuadPart <= 0) return std::uint64_t{0};
                return ticks * 1000000 / static_cast<std::uint64_t>(qpc_frequency.QuadPart);
            };
            const auto percentile = [](std::vector<std::uint64_t>& samples, std::size_t p) {
                if (samples.empty()) return std::uint64_t{0};
                std::sort(samples.begin(), samples.end());
                const std::size_t index = (samples.size() - 1) * p / 100;
                return samples[index];
            };
            auto keepalive = steady_clock::now() + seconds(3);
            auto jiggle = steady_clock::now() + seconds(60);
            std::uint16_t modifiers = 0;
            std::int32_t pending_dx = 0, pending_dy = 0;
            std::uint64_t first_pending_qpc = 0;
            bool was_focused = false;
            bool was_overlay = false;
            auto next_mouse_flush = steady_clock::now();
            auto next_timing_report = steady_clock::now() + seconds(1);
            std::vector<std::uint64_t> queue_latency_us;
            std::vector<std::uint64_t> input_to_send_us;
            std::vector<std::uint64_t> sctp_send_us;
            std::uint64_t queue_latency_us_max = 0;
            std::uint64_t input_to_send_us_max = 0;
            std::uint64_t sctp_send_us_max = 0;
            std::uint64_t mouse_events = 0;
            std::uint64_t mouse_packets = 0;
            std::uint64_t last_dropped_events = 0;
            // Koalescencja ruchu myszy: Raw Input potrafi wygenerować >200
            // zdarzeń/s. Wysyłanie każdego osobnym pakietem SCTP zatykało
            // kolejkę i serwer zamykał DTLS close_notify (~3306 zdarzeń).
            // 4 ms jest domyślnym kompromisem: ~250 paczek/s przy pełnym ruchu,
            // ale niższa opóźnionosc niż dawnych 8–10 ms.
            // KOBUZ_MOUSE_FLUSH_MS może zacieśnić zakres do 1–16 ms w diagnostyce.
            KLOG("input", "pump_start flush_ms=" << flush_ms
                 << " priority=" << (priority_opt_out ? "normal" : "above_normal"));
            auto flush_mouse = [&]() {
                if (!sctp_ || (pending_dx == 0 && pending_dy == 0)) return;
                std::int32_t dx = pending_dx, dy = pending_dy;
                pending_dx = pending_dy = 0;
                while (dx != 0 || dy != 0) {
                    const auto x = static_cast<std::int16_t>(
                        std::clamp<std::int32_t>(dx, -32768, 32767));
                    const auto y = static_cast<std::int16_t>(
                        std::clamp<std::int32_t>(dy, -32768, 32767));
                    const auto message = kobuz::input::mouse_relative(
                        x, y, kobuz::input::now_us());
                    const auto send_begin = timing_enabled_ ? qpc_now() : 0;
                    if (timing_enabled_ && first_pending_qpc != 0) {
                        const auto latency = qpc_to_us(send_begin - first_pending_qpc);
                        input_to_send_us.push_back(latency);
                        input_to_send_us_max = std::max(input_to_send_us_max, latency);
                    }
                    sctp_->send(6, 53, message.bytes, true, 300);  // PR-SCTP TTL
                    if (timing_enabled_) {
                        const auto latency = qpc_to_us(qpc_now() - send_begin);
                        sctp_send_us.push_back(latency);
                        sctp_send_us_max = std::max(sctp_send_us_max, latency);
                    }
                    if (timing_enabled_) ++mouse_packets;
                    dx -= x;
                    dy -= y;
                }
                first_pending_qpc = 0;
            };
            while (!stop_.load()) {
                const auto now = steady_clock::now();
                // Prawdziwy input: tylko gdy okno strumienia jest na fokusie.
                const HWND foreground = GetForegroundWindow();
                const bool focused = window_ != nullptr && foreground == window_;
                const bool overlay_now = overlay_.load();
                if (timing_enabled_ && focused != was_focused) {
                    DWORD foreground_pid = 0;
                    const DWORD foreground_tid =
                        foreground ? GetWindowThreadProcessId(foreground, &foreground_pid) : 0;
                    KLOG("input", "focus focused=" << focused
                         << " window=0x" << std::hex << reinterpret_cast<std::uintptr_t>(window_)
                         << " foreground=0x" << reinterpret_cast<std::uintptr_t>(foreground)
                         << std::dec << " foreground_pid=" << foreground_pid
                         << " foreground_tid=" << foreground_tid);
                }
                // Zmiana fokusu/overlayu: odrzucamy niezflushowaną deltę i
                // modyfikatory — inaczej po powrocie do okna leci stary, duży
                // ruch myszy i kursor „skacze".
                if ((!focused && was_focused) || (overlay_now && !was_overlay)) {
                    pending_dx = pending_dy = 0;
                    first_pending_qpc = 0;
                    modifiers = 0;
                }
                was_focused = focused;
                was_overlay = overlay_now;
                for (const auto& event : raw_.poll(focused)) {
                    // Ctrl+G przełącza overlay i NIE idzie do gry.
                    if (event.kind == kobuz::input::RawEvent::Kind::Key &&
                        event.a == 0x47 && (modifiers & 0x02) != 0 && event.down != 0) {
                        overlay_.store(!overlay_.load());
                        anti_afk_.store(overlay_.load());
                        continue;
                    }
                    if (overlay_.load()) continue;
                    ++g_live_input_events;
                    const auto stamp = kobuz::input::now_us();
                    if (event.kind == kobuz::input::RawEvent::Kind::MouseMove) {
                        if (timing_enabled_) {
                            ++mouse_events;
                            if (event.qpc_ticks != 0) {
                                const auto processed = qpc_now();
                                const auto latency = qpc_to_us(processed - event.qpc_ticks);
                                queue_latency_us.push_back(latency);
                                queue_latency_us_max = std::max(queue_latency_us_max, latency);
                                if (first_pending_qpc == 0) first_pending_qpc = event.qpc_ticks;
                            }
                        }
                        pending_dx += event.a;
                        pending_dy += event.b;
                    } else if (event.kind == kobuz::input::RawEvent::Kind::MouseButton) {
                        flush_mouse();
                        const auto message = kobuz::input::mouse_button(
                            static_cast<std::uint8_t>(event.a), event.down != 0, stamp);
                        sctp_->send(0, 53, message.bytes, false);
                    } else if (event.kind == kobuz::input::RawEvent::Kind::MouseWheel) {
                        flush_mouse();
                        const auto message = kobuz::input::mouse_wheel(
                            static_cast<std::int16_t>(event.a),
                            static_cast<std::int16_t>(event.b), stamp);
                        sctp_->send(0, 53, message.bytes, false);
                    } else {
                        flush_mouse();
                        const auto vk = static_cast<std::uint16_t>(event.a);
                        std::uint16_t bit = 0;
                        if (vk == VK_LSHIFT || vk == VK_RSHIFT) bit = 0x01;
                        else if (vk == VK_LCONTROL || vk == VK_RCONTROL) bit = 0x02;
                        else if (vk == VK_LMENU || vk == VK_RMENU) bit = 0x04;
                        else if (vk == VK_LWIN || vk == VK_RWIN) bit = 0x08;
                        if (bit != 0) {
                            if (event.down != 0) modifiers |= bit; else modifiers &= static_cast<std::uint16_t>(~bit);
                        }
                        const std::uint16_t mods = bit != 0 ? 0 : modifiers;
                        const auto message = kobuz::input::key(vk, mods, event.down != 0, stamp);
                        sctp_->send(0, 53, message.bytes, false);
                    }
                }
                if (now >= next_mouse_flush) {
                    flush_mouse();
                    next_mouse_flush = now + std::chrono::milliseconds(flush_ms);
                }
                if (now >= keepalive && sctp_) {
                    const auto message = kobuz::input::control_keepalive(0);
                    sctp_->send(0, 53, message, false);
                    keepalive = now + seconds(3);
                }
                // Anti-AFK to F13 (VK 0x7C), NIE ruch myszy — mysz klikala
                // graczowi w trakcie logowania. Wlaczony tylko przy overlayzie.
                if (anti_afk_.load() && now >= jiggle && sctp_) {
                    const auto pulse = kobuz::input::anti_afk_pulse(kobuz::input::now_us());
                    for (const auto& message : pulse) sctp_->send(0, 53, message, false);
                    jiggle = now + seconds(60);
                }
                if (timing_enabled_ && now >= next_timing_report) {
                    const auto dropped = raw_.dropped_events();
                    const auto queue_dropped = dropped - last_dropped_events;
                    last_dropped_events = dropped;
                    const auto q50 = percentile(queue_latency_us, 50);
                    const auto q95 = percentile(queue_latency_us, 95);
                    const auto q99 = percentile(queue_latency_us, 99);
                    const auto send50 = percentile(input_to_send_us, 50);
                    const auto send95 = percentile(input_to_send_us, 95);
                    const auto send99 = percentile(input_to_send_us, 99);
                    const auto sctp95 = percentile(sctp_send_us, 95);
                    KLOG("input", "timing focused=" << focused
                         << " mouse_events=" << mouse_events
                         << " mouse_packets=" << mouse_packets
                         << " queue_to_pump_us_n=" << queue_latency_us.size()
                         << " queue_to_pump_us_p50=" << q50
                         << " queue_to_pump_us_p95=" << q95
                         << " queue_to_pump_us_p99=" << q99
                         << " queue_to_pump_us_max=" << queue_latency_us_max
                         << " input_to_send_us_n=" << input_to_send_us.size()
                         << " input_to_send_us_p50=" << send50
                         << " input_to_send_us_p95=" << send95
                         << " input_to_send_us_p99=" << send99
                         << " input_to_send_us_max=" << input_to_send_us_max
                         << " sctp_send_us_p95=" << sctp95
                         << " sctp_send_us_max=" << sctp_send_us_max
                         << " queue_drops=" << queue_dropped);
                    queue_latency_us.clear();
                    input_to_send_us.clear();
                    sctp_send_us.clear();
                    queue_latency_us_max = 0;
                    input_to_send_us_max = 0;
                    sctp_send_us_max = 0;
                    mouse_events = 0;
                    mouse_packets = 0;
                    next_timing_report = now + seconds(1);
                }
                std::this_thread::sleep_for(milliseconds(2));
            }
        });
    }
    void set_overlay(bool open) {
        overlay_.store(open);
        anti_afk_.store(open);  // F13 tylko gdy input jest zatrzymany overlayem
    }
    bool overlay_open() const { return overlay_.load(); }
    ~InputPump() {
        stop_.store(true);
        raw_.stop();
        if (worker_.joinable()) worker_.join();
    }
private:
    std::atomic<bool> stop_{false};
    std::atomic<bool> overlay_{false};
    std::atomic<bool> anti_afk_{false};
    std::thread worker_;
    kobuz::net::SctpClient* sctp_ = nullptr;
    HWND window_ = nullptr;
    kobuz::input::RawInputSource raw_;
    bool timing_enabled_ = false;
};

void help() {
    std::cout << "kobuz 0.1 (M2 - sygnalizacja RTSPS)\n"
                 "Uzycie:\n"
                 "  kobuz --selftest            testy wire-formatow (bez sieci)\n"
                 "  kobuz --handoff PLIK       wczytaj handoff.json i pokaz parametry\n"
                 "  kobuz --signal-check PLIK  OPTIONS/DESCRIBE/SETUP/ANNOUNCE bez PLAY\n"
                 "  kobuz --srtp-check HANDOFF CSV VIDEOLOG  odszyfruj pakiet ze zrzutu\n"
                 "  kobuz --stream HANDOFF SEKUNDY PLIK.264  przechwyt wideo (bez renderera)\n"
                 "  kobuz --play HANDOFF SEKUNDY [--free-tier]  strumien + okno D3D11VA\n"
                  "         Ctrl+G w oknie: overlay z zegarem, RESUME (1) i EXIT (2)\n"
                  "  kobuz --decode-test PLIK.264            dekod offline (libavcodec)\n"
                  "  KOBUZ_INPUT_TIMING=1  opcjonalne pomiary QPC input/focus/video\n"
                 "  KOBUZ_MOUSE_FLUSH_MS=N  testowy flush myszy 1-16 ms (domyslnie 4)\n"
                 "  KOBUZ_THREAD_PRIORITY=0  wylacza podniesienie priorytetow watkow\n"
                 "  kobuz --help\n";
}

// `rtsps://host:322` -> host, port; sciezka WS to zawsze /rtsp.
bool split_endpoint(std::string_view url, std::string& host, std::uint16_t& port, bool& secure) {
    secure = url.substr(0, 7) != "rtsp://";  // rtsp:// sluzy tylko do testow lokalnych
    const std::size_t scheme = url.find("://");
    if (scheme == std::string_view::npos) return false;
    const std::size_t begin = scheme + 3;
    const std::size_t colon = url.find(':', begin);
    if (colon == std::string_view::npos) return false;
    host = std::string(url.substr(begin, colon - begin));
    std::size_t end = url.find('/', colon);
    if (end == std::string_view::npos) end = url.size();
    try {
        port = static_cast<std::uint16_t>(std::stoul(std::string(url.substr(colon + 1, end - colon - 1))));
    } catch (...) {
        return false;
    }
    return !host.empty() && port != 0;
}

// OpenNOW generuje 4-znakowy ufrag i 22-znakowe haslo ICE. Rig wydaje sie
// sprawdzac ksztalt (nasz 5-znakowy ufrag nie dostawal odpowiedzi STUN).
std::string random_ice_token(std::size_t length) {
    static constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    static std::mt19937 generator(std::random_device{}());
    std::uniform_int_distribution<std::size_t> pick(0, sizeof(alphabet) - 2);
    std::string result;
    result.reserve(length);
    for (std::size_t i = 0; i < length; ++i) result.push_back(alphabet[pick(generator)]);
    return result;
}

int stream_session(const char* handoff_path, int seconds, const char* out_path,
                   bool with_player = false) {
    kobuz::DebugLog debug("kobuz_debug");
    KLOG("lifecycle", "probe_start cmd=kobuz --stream seconds=" << seconds);
    kobuz::SessionConfig config;
    std::string error;
    if (!kobuz::load_handoff(handoff_path, config, error)) {
        std::cerr << "Blad handoffu: " << error << '\n';
        return 2;
    }
    std::string host;
    std::uint16_t port = 0;
    bool secure = true;
    if (!split_endpoint(config.rtsps_endpoint, host, port, secure)) {
        std::cerr << "Niepoprawny endpoint RTSPS: " << config.rtsps_endpoint << '\n';
        return 2;
    }

    // 1. Material SRTP: klucz idzie w ANNOUNCE, salt = 8*00 || keyId.
    const auto material = kobuz::media::generate_material();
    {
        std::ofstream material_file("kobuz_debug/announce_material.bin", std::ios::binary);
        if (material_file) {
            material_file.write(reinterpret_cast<const char*>(material.master_key.data()), 32);
            material_file.write(reinterpret_cast<const char*>(material.master_salt.data()), 12);
        }
    }
    const std::string key_hex = kobuz::media::material_to_key_hex(material);
    if (std::all_of(key_hex.begin(), key_hex.end(), [](char c) { return c == '0'; })) {
        std::cerr << "Nie udalo sie wygenerowac klucza SRTP\n";
        return 2;
    }
    kobuz::media::AudioPlayer audio_player;
    kobuz::media::AudioRx audio_rx;
    bool audio_ready = false;
    std::unique_ptr<kobuz::media::D3D11Player> player;
    if (with_player) {
        player = std::make_unique<kobuz::media::D3D11Player>();
        if (!player->open(config.width, config.height, error)) {
            std::cerr << "D3D11Player: " << error << '\n';
            return 4;
        }
        std::cout << "D3D11VA: okno fullscreen, dekod zero-copy\n";
    }
    kobuz::media::VideoReceiver video([out_path, &player](std::uint32_t frame_index,
                                                  std::span<const std::uint8_t> au) {
        if (player) {
            std::string render_error;
            if (!player->push(au.data(), au.size(), render_error)) {
                std::cerr << "D3D11VA: " << render_error << '\n';
            }
        } else {
            static std::ofstream file;
            if (!file.is_open()) file.open(out_path, std::ios::binary);
            if (file) {
                file.write(reinterpret_cast<const char*>(au.data()),
                           static_cast<std::streamsize>(au.size()));
                file.flush();
            }
        }
        std::cout << "AU #" << frame_index << " " << au.size() << " B\n";
    });
    if (!video.set_material(material)) {
        std::cerr << "Nie udalo sie ustawic materialu SRTP\n";
        return 2;
    }
    std::cout << "Wygenerowano material SRTP (keyId=" << kobuz::media::material_key_id(material)
              << "), klucz nie jest logowany\n";

    // Tozsamosc DTLS musiistnieć przed ANNOUNCE - serwer pinuje nas po odcisku.
    kobuz::net::DtlsClient dtls;
    dtls.set_keylog("kobuz_debug/dtls_keys.txt");
    std::string local_fingerprint;
    if (!dtls.generate_identity(local_fingerprint, error)) {
        std::cerr << "Certyfik DTLS: " << error << '\n';
        return 2;
    }
    std::cout << "DTLS fingerprint: " << local_fingerprint << '\n';
    KLOG("crypto", "local_identity fp_len=" << local_fingerprint.size());

    // 2. Rezerwacja obu portow PRZED ANNOUNCE - tak jak w logach sondy.
    kobuz::net::UdpSocket video_socket;
    kobuz::net::UdpSocket bundle_socket;
    if (!video_socket.reserve(config.mjolnir_port, error) ||
        !bundle_socket.reserve(config.bundle_port, error)) {
        std::cerr << "Rezerwacja UDP: " << error << '\n';
        return 3;
    }
    std::cout << "UDP zarezerwowane: " << config.mjolnir_port << " (video), "
              << config.bundle_port << " (bundle)\n";

    // 3. Sygnalizacja.
    kobuz::control::RtspClient rtsp(config.session_id);
    if (!rtsp.connect(host, port, "/rtsp", error, secure)) {
        std::cerr << "WSS: " << error << '\n';
        return 3;
    }
    auto options = rtsp.options(config.rtsps_endpoint, error);
    auto describe = rtsp.describe(config.rtsps_endpoint, error);
    auto setup = rtsp.setup(config.rtsps_endpoint, "video/0/0",
                            config.mjolnir_port, config.bundle_port, error);
    KLOG("signaling", "OPTIONS status=" << options.status << " DESCRIBE status="
         << describe.status << " sdp_bytes=" << describe.body.size()
         << " SETUP status=" << setup.status);
    if (options.status != 200 || describe.status != 200 || setup.status != 200) {
        std::cerr << "Negocjacja nie udana: OPTIONS=" << options.status
                  << " DESCRIBE=" << describe.status << " SETUP=" << setup.status
                  << (error.empty() ? "" : " (" + error + ")") << '\n';
        return 4;
    }

    std::string peer_ip = config.peer_ip;
    std::uint16_t peer_port = config.peer_video_port;
    const std::string transport = setup.header("Transport");
    const std::size_t source = transport.find("source=");
    if (source != std::string::npos) {
        std::string ip = transport.substr(source + 7);
        const std::size_t end = ip.find_first_of("; ");
        if (end != std::string::npos) ip.resize(end);
        if (!ip.empty()) peer_ip = ip;
    }
    const std::size_t server_port = transport.find("X-GS-ServerPort=");
    if (server_port != std::string::npos) {
        try {
            peer_port = static_cast<std::uint16_t>(
                std::stoul(transport.substr(server_port + 16)));
        } catch (...) { /* zostaje wartosc z konfiguracji */ }
    }
    if (peer_ip.empty()) {
        std::cerr << "Nie wyznaczono peer IP z SETUP (Transport: " << transport << ")\n";
        return 4;
    }
    // Adres peerow sprawdzamy juz teraz; wysylania STUN na tej nodze nie
    // wymagano w logach sondy (pierwszy datagram mjolnir to od razu RTP).
    const auto peer = kobuz::net::endpoint(peer_ip, peer_port, error);
    (void)peer;
    std::cout << "Peer wideo: " << peer_ip << ':' << peer_port << '\n';

    kobuz::sdp::AnnounceInput announce;
    announce.width = config.width;
    announce.height = config.height;
    announce.fps = config.fps;
    announce.bitrate_kbps = config.max_bitrate_kbps;
    announce.packet_size = static_cast<std::uint32_t>(config.packet_size);
    announce.local_address = config.local_address;
    announce.client_bundle_port = config.bundle_port;
    announce.ice_ufrag = random_ice_token(4);
    announce.ice_password = random_ice_token(22);
    announce.dtls_fingerprint = local_fingerprint;
    announce.encryption_key_hex = key_hex;
    announce.encryption_key_id = kobuz::media::material_key_id(material);
    // ANNOUNCE najpierw: dopiero po nim rig zaczyna odpowiadac na NATT
    // (zmierzone w captures/kobuz_kat.pcapng: odpowiedzi ok. 1,5 s pozniej).
    const auto announced = rtsp.announce(config.rtsps_endpoint,
                                         kobuz::sdp::build_announce(announce), error);
    if (announced.status != 200) {
        std::cerr << "ANNOUNCE: " << announced.status << ' ' << error << '\n';
        return 4;
    }

    // 3b. STUN/NATT na obu nogach - ciagly pump z czytaniem odpowiedzi.
    // 3b. STUN/NATT na bundle: bramka wymagana przed PLAY (dane z live probe
    // poprzedniego projektu: 7-8/16 odpowiedzi, potem DTLS 1.2).
    kobuz::sdp::Attributes describe_attrs;
    std::istringstream sdp_stream(describe.body);
    std::string sdp_line;
    while (std::getline(sdp_stream, sdp_line, '\n')) describe_attrs.add_line(sdp_line);
    const auto remote_ufrag_attr = describe_attrs.get("x-nv-general.iceUserNameFragmentV2");
    const auto remote_ufrag_v1 = describe_attrs.get("x-nv-general.iceUsernameFragment");
    const auto remote_password_attr = describe_attrs.get("x-nv-general.icePasswordV2");
    const auto bundle_port_attr = describe_attrs.get("x-nv-general.serverBundlePort");
    const auto bundle_peer = kobuz::net::endpoint(peer_ip, config.peer_bundle_port, error);
    int video_ok = 0;
    int bundle_ok = 0;
    bool saw_inbound_stun = false;  // bramka ClientHello (nvst.rs:8196)
    std::function<void()> pump_tick = [] {};
    // Wlasne odczytywanie gniazda bundle PO handshake. pump_tick() jest
    // przekazywany tylko do dtls.handshake() - pozniej nikt juz nie czyta
    // UDP, wiec INIT_ACK/COOKIE_ACK od serwera zostawaly w buforze systemu,
    // a dtls.read_app() widzial pusta kolejke.
    std::function<void()> drain_bundle = [] {};
    // Udany bieg C11 (karnynow run 16) utrzymywal NATT + USE-CANDIDATE rowniez
    // po dtls_ready (takt 100 ms). Probujemy nastepnego seatu bez tego nie
    // dostawal odpowiedzi SCTP, wiec wysylamy keepalive tez po handshake.
    std::function<void()> keepalive_tick = [] {};
    int keepalive_counter = 0;
    // rng MUSI zyc poza blokiem if - keepalive_tick przechowuje lame
    // fresh_transaction, ktora ma do niego referencje. Use-after-free
    // objawial sie crashem 0xC0000005 przy pierwszym keepalive po handshake.
    std::mt19937 rng(std::random_device{}());
    // To samo zastrzezenie co dla rng: pump_tick/drain_bundle zyja dluzniej
    // niz blok if ponizej, wiec route_bundle MUSI byc zdefiniowany poza nim.
    std::function<void(const std::vector<std::uint8_t>&)> route_bundle =
        [](const std::vector<std::uint8_t>&) {};
    // Te deque sa uzywane przez pump_tick/drain_bundle po wyjsciu z bloku if.
    std::deque<std::array<std::uint8_t, 12>> recent_video_ids;
    std::deque<std::array<std::uint8_t, 12>> recent_bundle_ids;
    auto matches = [](const std::deque<std::array<std::uint8_t, 12>>& ids,
                      const std::vector<std::uint8_t>& data) {
        for (const auto& id : ids) {
            std::string ignored;
            if (kobuz::net::parse_binding_success(data, id, ignored)) return true;
        }
        return false;
    };
    if (remote_password_attr && (remote_ufrag_attr || remote_ufrag_v1)) {
        // C11 z PLAY 200: V1 ma pierwszenstwo przed V2 przy tworzeniu
        // bundle username (kn_rtsp.c:933-958), a wideo dostaje wprost
        // x-nv-ping-payload z SETUP (knvstd_main.c:11172-11174).
        const std::string base = remote_ufrag_v1 && !remote_ufrag_v1->empty()
            ? std::string(*remote_ufrag_v1) : std::string(*remote_ufrag_attr);
        const std::string bundle_suffix =
            bundle_port_attr ? std::string(*bundle_port_attr) : std::string("47999");
        const std::string bundle_ufrag = base + bundle_suffix;
        std::string video_ufrag = rtsp.ping_payload();
        if (video_ufrag.empty()) video_ufrag = "PING";
        const std::string password(*remote_password_attr);
        const kobuz::net::StunCredentials video_creds{
            announce.ice_ufrag, announce.ice_password, video_ufrag, password};
        const kobuz::net::StunCredentials bundle_creds{
            announce.ice_ufrag, announce.ice_password, bundle_ufrag, password};
        std::cout << "STUN video ufrag: " << video_ufrag << ", bundle ufrag: "
                  << bundle_ufrag << '\n';
        // Debug: dokladnie which credentials jechaly do STUN (lokalny plik,
        // gitignored). Porownanie z telemetria dzialajacego probe rozstrzygnie,
        // czy MESSAGE-INTEGRITY jest liczone wlasciwym haslem.
        KLOG("transport", "ICE creds V1=" << (remote_ufrag_v1 ? *remote_ufrag_v1 : "<brak>")
             << " V2=" << (remote_ufrag_attr ? *remote_ufrag_attr : "<brak>")
             << " serverBundlePort=" << (bundle_port_attr ? *bundle_port_attr : "<brak>")
             << " pingPayload=" << rtsp.ping_payload()
             << " remotePwd=" << password
             << " localUfrag=" << announce.ice_ufrag
             << " localPwd=" << announce.ice_password);

        auto fresh_transaction = [&rng]() {
            std::array<std::uint8_t, 12> id{};
            for (auto& byte : id) byte = static_cast<std::uint8_t>(rng() & 0xff);
            return id;
        };
        // Odpowiedz STUN potrafi przyjsc 30-50 ms po zadaniu, wiec ID z
        // biezacego 20 ms tyku to za malo - trzymamy ostatnie ~6 s (300 ID).
        // RTP audio (v=2) wspoldzieli port z DTLS/STUN. Wysylamy go do
        // demuxu tylko wtedy, gdy DTLS juz wyprowadzil klucze SRTP.
        route_bundle = [&](const std::vector<std::uint8_t>& bytes) {
            if (audio_ready && !bytes.empty() && (bytes[0] >> 6) == 2) {
                audio_rx.push(bytes);
            }
        };
        // Wzorzec z captures/probe_handshake.pcapng (zmierzony timeline):
        //   t=0.445 NatOnly, t=0.467 IceCheck (prio 6efffeff, losowy tie),
        //   t=2.249 USE-CANDIDATE i ClientHello w tej samej milisekundzie.
        // Poprzednia wersja czekala na Binding Success przed nominacja i przez
        // to nigdy nie wysylala USE-CANDIDATE (video 0, bundle 0 odpowiedzi).
        std::uint64_t tie_breaker = 0;
        for (int i = 0; i < 8; ++i) tie_breaker = (tie_breaker << 8) | (rng() & 0xffu);
        constexpr std::uint64_t ice_priority = 0x6efffeffull;
        bool nominated_once = false;
        int tick = 0;
        // Jeden tik pumpy: 3x STUN + NATT / 20 ms, swiezy TID. Funkcja jest
        // przekazywana rowniez do handshake DTLS, zeby pump trwal bez przerwy.
        pump_tick = [&, fresh_transaction, matches, video_creds, bundle_creds,
                     tie_breaker]() mutable {
            ++tick;
            for (int burst = 0; burst < 3; ++burst) {
                const auto tx_video = fresh_transaction();
                const auto tx_bundle = fresh_transaction();
                recent_video_ids.push_back(tx_video);
                recent_bundle_ids.push_back(tx_bundle);
                if (recent_video_ids.size() > 300) recent_video_ids.pop_front();
                if (recent_bundle_ids.size() > 300) recent_bundle_ids.pop_front();
                (void)video_socket.send_to(peer,
                    kobuz::net::build_binding_request(video_creds, tx_video,
                        0x6e0001ffu, kobuz::net::StunMode::NatOnly, tie_breaker), error);
                (void)bundle_socket.send_to(bundle_peer,
                    kobuz::net::build_binding_request(bundle_creds, tx_bundle,
                        0x6e0001ffu, kobuz::net::StunMode::NatOnly, tie_breaker), error);
            }
            // IceCheck: kilka pierwszych tikow, rowniez na nodze bundle.
            if (tick <= 3) {
                (void)bundle_socket.send_to(bundle_peer,
                    kobuz::net::build_binding_request(bundle_creds, fresh_transaction(),
                        ice_priority, kobuz::net::StunMode::IceCheck, tie_breaker), error);
            }
            for (int drain = 0; drain < 6; ++drain) {
                if (auto datagram = video_socket.receive(error)) {
                    if (matches(recent_video_ids, datagram->bytes)) ++video_ok;
                }
                if (auto datagram = bundle_socket.receive(error)) {
                    const auto& bytes = datagram->bytes;
                    // Demux: DTLS (20..63) do mbedTLS, STUN (cookie 0x2112a442)
                    // do naszego parsera. Wczesniej DTLS byl tu odrzucany.
                    if (!bytes.empty() && bytes[0] >= 20 && bytes[0] <= 63) {
                        dtls.inject_datagram(bytes);
                    } else if (bytes.size() >= 8 &&
                               kobuz::bytes::be32(bytes.data() + 4) == 0x2112a442u) {
                        saw_inbound_stun = true;  // rowniez check od riga
                        KLOG("transport", "STUN RX type=0x"
                             << std::hex << static_cast<unsigned>(bytes[0]) << static_cast<unsigned>(bytes[1])
                             << std::dec << " len=" << bytes.size());
                        if (matches(recent_bundle_ids, bytes)) ++bundle_ok;
                    } else {
                        route_bundle(bytes);
                    }
                }
            }
            // Nominacja nie jest juz uzalezniona od odpowiedzi - rig moze nie
            // odpowiadac na nasze checki, a mimo to wymagac USE-CANDIDATE przed
            // wyslaniem SCTP INIT (timeline z probe).
            if (tick >= 5 && tick % 5 == 0) {
                if (!nominated_once) {
                    nominated_once = true;
                    std::cout << "ICE: wysylam USE-CANDIDATE (bez warunku na odpowiedz)\n";
                }
                (void)bundle_socket.send_to(bundle_peer,
                    kobuz::net::build_binding_request(bundle_creds, fresh_transaction(),
                        ice_priority, kobuz::net::StunMode::Nominated, tie_breaker), error);
            }
        };
        drain_bundle = [&]() {
            std::string drain_error;
            for (int i = 0; i < 16; ++i) {
                auto datagram = bundle_socket.receive(drain_error);
                if (!datagram) break;
                const auto& bytes = datagram->bytes;
                if (!bytes.empty() && bytes[0] >= 20 && bytes[0] <= 63) {
                    dtls.inject_datagram(bytes);
                } else {
                    route_bundle(bytes);
                }
            }
        };
        keepalive_tick = [&, video_creds, bundle_creds, tie_breaker, fresh_transaction]() {
            (void)video_socket.send_to(peer,
                kobuz::net::build_binding_request(video_creds, fresh_transaction(),
                    0x6e0001ffu, kobuz::net::StunMode::NatOnly, tie_breaker), error);
            (void)bundle_socket.send_to(bundle_peer,
                kobuz::net::build_binding_request(bundle_creds, fresh_transaction(),
                    ice_priority, kobuz::net::StunMode::Nominated, tie_breaker), error);
        };
        for (int attempt = 0; attempt < 100; ++attempt) {
            pump_tick();
            if (video_ok > 0 && bundle_ok > 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        // RTSP.md: ClientHello jest gated na REAL inbound STUN. Jesli po
        // pierwszych 5 s nic nie przyszlo, pompujemy dalej zamiast
        // wysylac 17 retransmisji do riga, ktory nas jeszcze nie widzi.
        for (int extra = 0; extra < 50 && !saw_inbound_stun; ++extra) {
            pump_tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        std::cout << "NATT video " << video_ok << ", bundle " << bundle_ok
                  << " odpowiedzi, inbound_stun=" << saw_inbound_stun << '\n';
        KLOG("transport", "NATT video_ok=" << video_ok << " bundle_ok=" << bundle_ok
             << " inbound_stun=" << saw_inbound_stun
             << " video_ufrag_len=" << video_ufrag.size()
             << " bundle_ufrag_len=" << bundle_ufrag.size());
    } else {
        std::cout << "STUN: brak credentials w DESCRIBE, pomijam\n";
    }

    // 3c. DTLS nad bundle - bramka PLAY wymagana rowniez przez SCTP/DCEP.
    const auto remote_fingerprint_attr =
        describe_attrs.get("x-nv-general.dtlsFingerprintV2");
    const std::string remote_fingerprint = remote_fingerprint_attr
        ? std::string(*remote_fingerprint_attr) : std::string{};
    KLOG("crypto", "DTLS handshake start");
    if (!dtls.handshake(bundle_socket, bundle_peer, remote_fingerprint, error, pump_tick)) {
        KLOG("crypto", "DTLS handshake FAIL error=" << error);
        std::cerr << "DTLS: " << error << '\n';
        return 4;
    }
    std::cout << "DTLS 1.2 handshake OK\n";
    KLOG("crypto", "DTLS handshake OK");

    // Audio w bundle'u kluczuje sie eksporterem DTLS-SRTP (RFC 5705),
    // nie kluczem z handoffu (ten jest tylko do wideo Mjolnir).
    std::vector<std::uint8_t> kmi;
    std::uint16_t dtls_profile = 0;
    if (!dtls.export_dtls_srtp(kmi, dtls_profile, error)) {
        std::cerr << "DTLS-SRTP exporter: " << error << '\n';
        return 4;
    }
    std::cout << "DTLS-SRTP: KMI " << kmi.size() << " B, profil 0x"
              << std::hex << dtls_profile << std::dec << '\n';
    std::vector<std::uint8_t> kmi_gcm;
    std::string gcm_error;
    if (!dtls.export_extractor(88, kmi_gcm, gcm_error)) {
        std::cerr << "DTLS exporter (88 B): " << gcm_error << '\n';
        kmi_gcm.clear();
    }
    const bool dump_audio = std::getenv("KOBUZ_AUDIO_DUMP") != nullptr;
    if (dump_audio) {
        audio_rx.configure_dump_only();
        audio_ready = true;
        std::cout << "Audio: tryb dump-only (KOBUZ_AUDIO_DUMP)\n";
    } else if (!audio_player.open(error)) {
        std::cerr << "Audio (WASAPI): " << error << " — ciagam bez dzwieku\n";
    } else if (!audio_rx.configure(kmi, dtls_profile, true, audio_player, error, kmi_gcm)) {
        std::cerr << "Audio SRTP: " << error << " — ciagam bez dzwieku\n";
    } else {
        std::string announce_error;
        if (!audio_rx.add_announce_material(material, announce_error)) {
            std::cerr << "Audio SRTP (announce): " << announce_error << '\n';
        }
        audio_ready = true;
        std::cout << "Audio: RED/Opus/WASAPI gotowe\n";
    }

    // 3d. SCTP nad DTLS: 8 kanałów DCEP. Dokumenty (SCTP.md run 16) pokazują,
    // że bez COMM_UP rig odmawia PLAY (400).
    kobuz::net::SctpClient sctp;
    if (!sctp.start(dtls, [](std::uint16_t sid, std::uint32_t ppid,
                             std::span<const std::uint8_t> data) {
            std::cout << "SCTP msg sid=" << sid << " ppid=" << ppid
                      << " bytes=" << data.size() << '\n';
        }, error)) {
        std::cerr << "SCTP: " << error << '\n';
        return 4;
    }
    sctp.poll();  // natychmiastowy flush INIT (bez czekania na 2-ms sleep)
    // Oczekiwanie na COMM_UP zgodnie z D-t5 (max 2500 ms).
    // Rust: Event::Connected -> start_sctp + TransportReady("sctp") natychmiast.
    // Czekamy tylko krotki settle, nie na COMM_UP (ktory moze przyjsc pozniej).
    const auto sctp_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
    while (!sctp.connected() && std::chrono::steady_clock::now() < sctp_deadline) {
        // Krytyczne: bez tego INIT_ACK zostaje w buforze UDP i SCTP nigdy
        // nie przechodzi w COMM_UP.
        drain_bundle();
        if (++keepalive_counter % 50 == 0) keepalive_tick();
        if (auto app = dtls.read_app(error)) sctp.inject(*app);
        // poll() rowniez oproznia kolejke TX (INIT) - musi byc w kazdej
        // iteracji, nie tylko gdy przyszly dane RX.
        sctp.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    drain_bundle();
    if (auto app = dtls.read_app(error)) sctp.inject(*app);
    sctp.poll();
    std::cout << "SCTP " << (sctp.connected() ? "UP (8 kanałów DCEP)" : "nie ustanowiony") << '\n';
    KLOG("recovery", "SCTP connected=" << sctp.connected());

    kobuz::control::RtspResponse play;
    for (int attempt = 1; attempt <= 4; ++attempt) {
        play = rtsp.play(config.rtsps_endpoint, error);
        KLOG("signaling", "PLAY attempt=" << attempt << " status=" << play.status
             << " reason=" << play.reason);
        std::cout << "PLAY proba " << attempt << ": " << play.status << ' ' << play.reason << '\n';
        if (play.status == 200) break;
        // Nie czekamy w ciemno - SCTP moze dostac COMM_UP dopiero po
        // INIT_ACK/COOKIE_ACK, ktore musimy wyczytac z gniazda bundle.
        for (int wait = 0; wait < 100 && play.status != 200; ++wait) {
            drain_bundle();
            auto app = dtls.read_app(error);
            if (app) { sctp.inject(*app); sctp.poll(); }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    if (play.status != 200) {
        std::cerr << "PLAY nie udany: " << play.status << ' ' << error << '\n';
        return 4;
    }
    std::cout << "PLAY 200 — odbieram wideo\n";

    // Aktywacja inputu (8 komunikatow na SID 0, PPID 53) i anti-AFK.
    const auto activation = kobuz::input::activation_chain(kobuz::input::now_us());
    for (const auto& message : activation) {
        sctp.send(0, 53, message, false);
    }
    sctp.poll();
    InputPump input_pump;
    input_pump.start(&sctp, player ? player->native_window() : nullptr);
    std::cout << "Input: aktywacja, Raw Input (live), anti-AFK F13 tylko w overlayzie\n";

    // 4. Petla odbioru. Zadnego logowania kazdego pakietu.
    const auto start = std::chrono::steady_clock::now();
    auto next_report = start + std::chrono::seconds(1);
    std::uint64_t last_packets = 0;
    std::uint64_t last_frames = 0;
    std::uint64_t video_bytes_window = 0;
    auto last_video_report = start;
    const bool input_timing_enabled = std::getenv("KOBUZ_INPUT_TIMING") != nullptr;
    bool overlay_was_open = false;
    auto first_frame = std::chrono::steady_clock::time_point{};
    auto next_overlay = std::chrono::steady_clock::now();
    bool exit_from_overlay = false;
    const char* priority_env = std::getenv("KOBUZ_THREAD_PRIORITY");
    const bool main_priority_opt_out =
        priority_env != nullptr && std::string(priority_env) == "0";
    if (!main_priority_opt_out) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    }
    KLOG("lifecycle", "receive_thread_priority="
         << (main_priority_opt_out ? "normal" : "above_normal"));
    while (std::chrono::steady_clock::now() - start < std::chrono::seconds(seconds)
           && !exit_from_overlay) {
        auto datagram = video_socket.receive(error);
        if (datagram) {
            if (input_timing_enabled) video_bytes_window += datagram->bytes.size();
            video.push(datagram->bytes);
        }
        else std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (video.frames() > 0 && first_frame.time_since_epoch().count() == 0) {
            first_frame = std::chrono::steady_clock::now();
        }
        if (player) {
            const bool overlay_open = input_pump.overlay_open();
            if (overlay_open != overlay_was_open) {
                // W overlayu oddajemy kursor graczowi; po zamknięciu znów go chowamy.
                ShowCursor(overlay_open ? TRUE : FALSE);
                if (!overlay_open && player->native_window()) {
                    RECT rect{};
                    GetWindowRect(static_cast<HWND>(player->native_window()), &rect);
                    ClipCursor(&rect);
                } else {
                    ClipCursor(nullptr);
                }
                overlay_was_open = overlay_open;
            }
            if (overlay_open && std::chrono::steady_clock::now() >= next_overlay) {
                next_overlay = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
                const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::steady_clock::now() - first_frame).count();
                char clock_text[96];
                if (g_free_tier_clock) {
                    const long long remaining = 3600 - elapsed;
                    std::snprintf(clock_text, sizeof(clock_text),
                                  "czas gry %02lld:%02lld:%02lld | free tier pozostalo %02lld:%02lld:%02lld",
                                  elapsed / 3600, (elapsed / 60) % 60, elapsed % 60,
                                  remaining / 3600, (remaining / 60) % 60, remaining % 60);
                } else {
                    std::snprintf(clock_text, sizeof(clock_text), "czas od pierwszej klatki %02lld:%02lld:%02lld",
                                  elapsed / 3600, (elapsed / 60) % 60, elapsed % 60);
                }
                player->render_overlay({
                    "kobuz — GeForce NOW",
                    clock_text,
                    "[1] RESUME    [2] EXIT",
                    "Ctrl+G — wroc do gry (anti-AFK F13 wlaczony)",
                });
                if (GetAsyncKeyState('1') & 0x8000) input_pump.set_overlay(false);
                if (GetAsyncKeyState('2') & 0x8000) exit_from_overlay = true;
            }
        }
        // Bundle: dane SCTP niosą feedback/aktywację inputu; bez nich
        // serwer zatrzymuje wideo po początkowym burstcie.
        drain_bundle();
        if (++keepalive_counter % 50 == 0) keepalive_tick();
        auto bundle_data = dtls.read_app(error);
        if (bundle_data) {
            KLOG("recovery", "SCTP APP RX bytes=" << bundle_data->size()
                 << " first=" << (bundle_data->empty() ? 0u
                                  : static_cast<unsigned>((*bundle_data)[0])));
            sctp.inject(*bundle_data);
        }
        // poll() zawsze — wątek inputu może mieć pakiety w kolejce TX nawet
        // gdy z bundle nie przyszła żadna nowa klatka.
        sctp.poll();
        if (std::chrono::steady_clock::now() >= next_report) {
            const auto report_time = std::chrono::steady_clock::now();
            next_report += std::chrono::seconds(1);
            std::cout << "stats packets=" << video.packets() << " auth=" << video.authenticated()
                      << " rejected=" << video.rejected() << " frames=" << video.frames()
                      << " live_input=" << g_live_input_events.load()
                      << " (+" << (video.packets() - last_packets) << "/s)\n";
            if (audio_ready) {
                const auto audio_rx_stats = audio_rx.stats();
                const auto audio_stats = audio_player.stats();
                std::cout << "audio rtp=" << audio_rx_stats.rtp_packets
                          << " red=" << audio_rx_stats.red_packets
                          << " opus=" << audio_rx_stats.opus_frames
                          << " srtp=" << audio_rx_stats.srtp_authenticated
                          << "/" << audio_rx_stats.srtp_failed
                          << " decoded=" << audio_stats.frames_decoded
                          << " decerr=" << audio_stats.decode_errors
                          << " drop=" << audio_stats.frames_dropped
                          << " preroll=" << audio_stats.preroll_ms << " ms"
                          << " jitter=" << audio_stats.jitter_target_ms << " ms"
                          << " underruns=" << audio_stats.underruns << '\n';
            }
            if (input_timing_enabled) {
                const double elapsed_ms = std::chrono::duration<double, std::milli>(
                    report_time - last_video_report).count();
                const double rx_kbps = elapsed_ms > 0
                    ? static_cast<double>(video_bytes_window) * 8.0 / elapsed_ms : 0.0;
                const double frames_per_second = elapsed_ms > 0
                    ? static_cast<double>(video.frames() - last_frames) * 1000.0 / elapsed_ms : 0.0;
                const HWND foreground = GetForegroundWindow();
                KLOG("video", "focus_stats focused="
                     << (player && foreground == static_cast<HWND>(player->native_window()))
                     << " foreground=0x" << std::hex
                     << reinterpret_cast<std::uintptr_t>(foreground) << std::dec
                     << " rx_kbps=" << rx_kbps
                     << " frames_per_second=" << frames_per_second
                     << " packets=" << video.packets()
                     << " authenticated=" << video.authenticated()
                     << " rejected=" << video.rejected());
                video_bytes_window = 0;
                last_frames = video.frames();
                last_video_report = report_time;
            }
            last_packets = video.packets();
        }
    }
    if (!main_priority_opt_out) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
    }
    if (player) player->drain();
    std::cout << "Podsumowanie: " << video.packets() << " pakietow, "
              << video.authenticated() << " uwierzytelnionych, " << video.frames()
              << " access unit, " << video.rejected() << " odrzuconych\n";
    if (audio_ready) {
        const auto rx = audio_rx.stats();
        const auto stats = audio_player.stats();
        std::cout << "Podsumowanie audio: RTP=" << rx.rtp_packets
                  << " RED=" << rx.red_packets << " Opus=" << rx.opus_frames
                  << " SRTP ok=" << rx.srtp_authenticated << " bad=" << rx.srtp_failed
                  << " dekodowane=" << stats.frames_decoded
                  << " decerr=" << stats.decode_errors
                  << " drop=" << stats.frames_dropped
                  << " underruns=" << stats.underruns << '\n';
    }
    audio_player.close();
    std::string teardown_error;
    (void)rtsp.teardown(config.rtsps_endpoint, teardown_error);
    return 0;
}

int srtp_check(const char* handoff_path, const char* udp_csv, const char* video_log) {
    std::ifstream handoff(handoff_path, std::ios::binary);
    std::string json_text((std::istreambuf_iterator<char>(handoff)),
                          std::istreambuf_iterator<char>());
    std::size_t pos = 0;
    std::string key_hex;
    std::string salt_hex;
    while (pos < json_text.size()) {
        std::size_t consumed = 0;
        std::string error;
        auto value = kobuz::json::parse_one(std::string_view(json_text).substr(pos), consumed, error);
        if (!value || consumed == 0) break;
        pos += consumed;
        for (const auto& [name, child] : value->members()) {
            if (name == "srtpAesKeyHex") key_hex = std::string(child.text());
            if (name == "srtpSaltHex") salt_hex = std::string(child.text());
        }
    }
    kobuz::media::SrtpMaterial material;
    if (!kobuz::media::hex_to_material(key_hex, salt_hex, material)) {
        std::cerr << "Brak klucza/soli SRTP w handoffie\n";
        return 2;
    }

    std::ifstream csv(udp_csv, std::ios::binary);
    std::string line;
    std::vector<std::uint8_t> datagram;
    while (std::getline(csv, line)) {
        if (line.find(",mjolnir,UDP,") == std::string::npos) continue;
        const std::size_t last_comma = line.rfind(',');
        if (last_comma == std::string::npos) break;
        auto decoded = kobuz::bytes::from_hex(std::string_view(line).substr(last_comma + 1));
        if (decoded) datagram = std::move(*decoded);
        break;
    }
    if (datagram.empty()) {
        std::cerr << "Brak datagramu mjolnir w CSV\n";
        return 2;
    }

    kobuz::media::SrtpReceiver receiver;
    if (!receiver.set_material(material)) {
        std::cerr << "Nie udalo sie ustawic klucza SRTP\n";
        return 3;
    }
    auto plaintext = receiver.unprotect(datagram, false);  // CSV ma tylko 256 B, tagu nie ma
    if (!plaintext) {
        std::cerr << "fingerprint: " << receiver.key_fingerprint() << '\n';
        std::cerr << "Odszyfrowanie nie powiodlo sie (bledy: " << receiver.failed_packets() << ")\n";
        return 4;
    }
    const auto rtp = kobuz::wire::parse_rtp(*plaintext);
    if (!rtp) {
        std::cerr << "RTP po odszyfrowaniu jest niepoprawny\n";
        return 4;
    }
    std::cout << "fingerprint: " << receiver.key_fingerprint() << '\n';
    std::cout << "SRTP OK: " << datagram.size() << " B -> " << plaintext->size() << " B, PT="
              << static_cast<int>(rtp->payload_type) << " seq=" << rtp->sequence
              << " ts=" << rtp->timestamp << " ssrc=0x" << std::hex << rtp->ssrc << std::dec << '\n';
    const std::size_t preview = std::min<std::size_t>(24, rtp->payload.size());
    std::cout << "payload[0.." << preview << "]: "
              << kobuz::bytes::to_hex(rtp->payload.first(preview)) << '\n';

    // Porownanie z logiem sondy: 05_video... zapisuje ten sam prefix plaintextu.
    std::ifstream video(video_log, std::ios::binary);
    std::string video_line;
    std::string expected_hex;
    while (std::getline(video, video_line)) {
        if (video_line.find("srtp_unprotect_ok") == std::string::npos) continue;
        const std::size_t marker = video_line.find("plaintext_hex=");
        if (marker != std::string::npos) {
            expected_hex = video_line.substr(marker + 14);
            auto comma = expected_hex.find(',');
            if (comma != std::string::npos) expected_hex.resize(comma);
        }
        break;
    }
    auto expected = kobuz::bytes::from_hex(expected_hex);
    if (!expected || expected->empty()) {
        std::cerr << "Brak plaintextu w logu wideo\n";
        return 4;
    }
    const std::size_t compare = std::min<std::size_t>(16, std::min(expected->size(), rtp->payload.size()));
    const bool matches = std::equal(expected->begin(), expected->begin() +
                                    static_cast<std::ptrdiff_t>(compare), rtp->payload.begin());
    std::cout << "porownanie z 05_video (" << compare << " B): "
              << (matches ? "ZGADZA SIE" : "ROZNI SIĘ") << '\n';
    return matches ? 0 : 4;
}

// Test wektorowy: odtwarza zapytanie STUN z wlasnego zrzutu (09 + 04).
int stun_kat(int argc, char* argv[]) {
    const char* handoff_path = argv[2];
    const char* hex = argv[3];
    std::ifstream file(handoff_path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::string local_ufrag, local_password, remote_ufrag, remote_password;
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t consumed = 0;
        std::string error;
        auto value = kobuz::json::parse_one(std::string_view(text).substr(pos), consumed, error);
        if (!value || consumed == 0) break;
        pos += consumed;
        for (const auto& [name, child] : value->members()) {
            if (name == "localIceUsernameFragment") local_ufrag = std::string(child.text());
            if (name == "localIcePassword") local_password = std::string(child.text());
            if (name == "remoteIceUsernameFragment") remote_ufrag = std::string(child.text());
            if (name == "remoteIcePassword") remote_password = std::string(child.text());
        }
    }
    auto wire = kobuz::bytes::from_hex(hex);
    if (!wire || wire->size() < 20) {
        std::cerr << "Zly hex pakietu\n";
        return 2;
    }
    // Opcjonalnie: tryb (nat/icecheck/nominated), priorytet i tie-breaker
    // jako hex - pozwala zweryfikowac rowniez faze ICE, nie tylko NATT.
    std::string mode = argc > 4 ? argv[4] : "nat";
    std::uint64_t priority = 0x6e0001ffu;
    if (argc > 5) {
        auto parsed = kobuz::bytes::from_hex(argv[5]);
        if (parsed && parsed->size() == 4) {
            priority = (std::uint64_t((*parsed)[0]) << 24) |
                       (std::uint64_t((*parsed)[1]) << 16) |
                       (std::uint64_t((*parsed)[2]) << 8) | (*parsed)[3];
        }
    }
    std::uint64_t tie_breaker = 0x4242424242424242ull;
    if (argc > 6) {
        auto parsed = kobuz::bytes::from_hex(argv[6]);
        if (parsed && parsed->size() == 8) {
            tie_breaker = 0;
            for (const auto byte : *parsed) tie_breaker = (tie_breaker << 8) | byte;
        }
    }
    const auto stun_mode = mode == "icecheck" ? kobuz::net::StunMode::IceCheck
                           : mode == "nominated" ? kobuz::net::StunMode::Nominated
                                                 : kobuz::net::StunMode::NatOnly;
    std::array<std::uint8_t, 12> transaction{};
    std::copy(wire->begin() + 8, wire->begin() + 20, transaction.begin());
    kobuz::net::StunCredentials credentials{local_ufrag, local_password,
                                            remote_ufrag, remote_password};
    const auto built = kobuz::net::build_binding_request(
        credentials, transaction, priority, stun_mode, tie_breaker);
    std::cout << "expected " << wire->size() << " B, built " << built.size() << " B\n";
    std::cout << "expected: " << kobuz::bytes::to_hex(*wire) << '\n';
    std::cout << "built:    " << kobuz::bytes::to_hex(built) << '\n';
    std::cout << (built == *wire ? "KAT: ZGODNY" : "KAT: ROZNI SIĘ") << '\n';
    return built == *wire ? 0 : 4;
}

int signal_check(const char* path) {
    kobuz::SessionConfig config;
    std::string error;
    if (!kobuz::load_handoff(path, config, error)) {
        std::cerr << "Blad handoffu: " << error << '\n';
        return 2;
    }
    std::string host;
    std::uint16_t port = 0;
    bool secure = true;
    if (!split_endpoint(config.rtsps_endpoint, host, port, secure)) {
        std::cerr << "Niepoprawny endpoint RTSPS: " << config.rtsps_endpoint << '\n';
        return 2;
    }

    kobuz::control::RtspClient rtsp(config.session_id);
    if (!rtsp.connect(host, port, "/rtsp", error, secure)) {
        std::cerr << "Polaczenie WS: " << error << '\n';
        return 3;
    }
    std::cout << "WS polaczony: " << host << ':' << port << "/rtsp\n";

    auto show = [](std::string_view name, const kobuz::control::RtspResponse& response,
                   std::string& err) {
        if (!err.empty()) {
            std::cerr << name << ": " << err << '\n';
            return false;
        }
        std::cout << name << ": HTTP " << response.status << ' ' << response.reason << '\n';
        return response.status == 200;
    };

    auto options = rtsp.options(config.rtsps_endpoint, error);
    if (!show("OPTIONS", options, error)) return 4;
    auto describe = rtsp.describe(config.rtsps_endpoint, error);
    if (!show("DESCRIBE", describe, error)) return 4;
    std::cout << "DESCRIBE SDP: " << describe.body.size() << " bajtow\n";

    auto setup = rtsp.setup(config.rtsps_endpoint, "video/0/0", error);
    if (!show("SETUP", setup, error)) return 4;
    std::cout << "Session: " << rtsp.session_header() << '\n';

    kobuz::sdp::AnnounceInput announce;
    announce.width = config.width;
    announce.height = config.height;
    announce.fps = config.fps;
    announce.bitrate_kbps = config.max_bitrate_kbps;
    announce.packet_size = static_cast<std::uint32_t>(config.packet_size);
    announce.local_address = config.local_address;
    announce.client_bundle_port = config.bundle_port;
    announce.ice_ufrag = config.ice_ufrag;
    announce.ice_password = config.ice_password;
    announce.dtls_fingerprint = config.local_dtls_fingerprint;
    announce.encryption_key_hex = config.srtp_key_hex;
    const std::string sdp = kobuz::sdp::build_announce(announce);

    auto announced = rtsp.announce(config.rtsps_endpoint, sdp, error);
    if (!show("ANNOUNCE", announced, error)) return 4;
    std::cout << "PLAY nie wysłano (gra nie zostala uruchomiona)\n";
    return 0;
}

}  // namespace

// Analiza offline zrzutu z kobuz_debug/: probuje roznych wariantow
// wyprowadzenia kluczy na tych samych pakietach RTP.
int audio_probe(const char* dump_path, const char* kmi_path,
                const char* kmi_gcm_path = nullptr) {
    std::ifstream kmi_file(kmi_path, std::ios::binary);
    const std::vector<std::uint8_t> kmi((std::istreambuf_iterator<char>(kmi_file)),
                                        std::istreambuf_iterator<char>());
    if (kmi.empty()) {
        std::cerr << "Brak KMI: " << kmi_path << '\n';
        return 2;
    }
    std::ifstream dump(dump_path, std::ios::binary);
    std::vector<std::vector<std::uint8_t>> packets;
    while (dump) {
        std::uint16_t length = 0;
        dump.read(reinterpret_cast<char*>(&length), sizeof(length));
        if (!dump || length == 0) break;
        std::vector<std::uint8_t> packet(length);
        dump.read(reinterpret_cast<char*>(packet.data()), length);
        if (!dump) break;
        packets.push_back(std::move(packet));
    }
    std::cout << "audio-probe: " << packets.size() << " pakietow, KMI " << kmi.size() << " B\n";
    {
        std::ifstream key_log("kobuz_debug/dtls_keys.txt");
        std::ifstream random_file("kobuz_debug/dtls_randoms.bin", std::ios::binary);
        if (key_log && random_file) {
            std::string line;
            std::getline(key_log, line);
            std::istringstream fields(line);
            std::string tag, client_hex, master_hex;
            fields >> tag >> client_hex >> master_hex;
            const auto master = kobuz::bytes::from_hex(master_hex);
            const std::string randoms((std::istreambuf_iterator<char>(random_file)),
                                      std::istreambuf_iterator<char>());
            if (master && master->size() == 48 && randoms.size() >= 64) {
                std::vector<std::uint8_t> reference(kmi.size(), 0);
                const int result = mbedtls_ssl_tls_prf(
                    MBEDTLS_SSL_TLS_PRF_SHA256, master->data(), 48,
                    "EXTRACTOR-dtls_srtp",
                    reinterpret_cast<const unsigned char*>(randoms.data()), 64,
                    reference.data(), reference.size());
                // Nasz PRF (ten sam co w eksporterze) — porownanie z API mbedTLS.
                std::vector<std::uint8_t> own(kmi.size(), 0);
                std::vector<std::uint8_t> label_seed;
                label_seed.insert(label_seed.end(), {'E','X','T','R','A','C','T','O','R','-','d','t','l','s','_','s','r','t','p'});
                label_seed.insert(label_seed.end(), randoms.begin(), randoms.begin() + 64);
                mbedtls_md_context_t md{};
                mbedtls_md_init(&md);
                mbedtls_md_setup(&md, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);
                mbedtls_md_hmac_starts(&md, master->data(), master->size());
                mbedtls_md_hmac_update(&md, label_seed.data(), label_seed.size());
                std::array<unsigned char, 32> a{};
                mbedtls_md_hmac_finish(&md, a.data());
                std::size_t made = 0;
                while (made < own.size()) {
                    mbedtls_md_hmac_starts(&md, master->data(), master->size());
                    mbedtls_md_hmac_update(&md, a.data(), a.size());
                    mbedtls_md_hmac_update(&md, label_seed.data(), label_seed.size());
                    std::array<unsigned char, 32> block{};
                    mbedtls_md_hmac_finish(&md, block.data());
                    const auto n = std::min<std::size_t>(block.size(), own.size() - made);
                    std::copy_n(block.begin(), n, own.begin() + made);
                    made += n;
                    if (made < own.size()) {
                        mbedtls_md_hmac_starts(&md, master->data(), master->size());
                        mbedtls_md_hmac_update(&md, a.data(), a.size());
                        mbedtls_md_hmac_finish(&md, a.data());
                    }
                }
                mbedtls_md_free(&md);
                std::cout << "PRF wlasny vs mbedTLS: " << (own == reference ? "ZGODNE" : "ROZNI SIĘ")
                          << " mbed=" << kobuz::bytes::to_hex(reference).substr(0, 16)
                          << " wlasny=" << kobuz::bytes::to_hex(own).substr(0, 16) << '\n';
            }
        }
    }
    if (!packets.empty()) {
        const auto& first = packets.front();
        std::cout << "pierwszy: pt=" << (first[1] & 0x7f)
                  << " seq=" << kobuz::bytes::be16(first.data() + 2)
                  << " ts=" << kobuz::bytes::be32(first.data() + 4)
                  << " ssrc=" << kobuz::bytes::be32(first.data() + 8)
                  << " len=" << first.size() << '\n';
    }
    std::ifstream gcm_file(kmi_gcm_path ? kmi_gcm_path
                                         : "kobuz_debug/audio_kmi_gcm.bin",
                           std::ios::binary);
    const std::vector<std::uint8_t> kmi_gcm((std::istreambuf_iterator<char>(gcm_file)),
                                            std::istreambuf_iterator<char>());
    for (std::size_t i = 0; i < packets.size(); ++i) {
        const auto& p = packets[i];
        std::cout << "  #" << i << " pt=" << (p[1] & 0x7f)
                  << " seq=" << kobuz::bytes::be16(p.data() + 2)
                  << " ts=" << kobuz::bytes::be32(p.data() + 4)
                  << " len=" << p.size() << " first=" << std::hex
                  << static_cast<unsigned>(p[12]) << std::dec << '\n';
    }
    struct Variant {
        const std::vector<std::uint8_t>* kmi;
        std::uint16_t profile;
        std::size_t tag;
        const char* name;
    };
    std::vector<Variant> variants;
    for (auto profile : {0x0001, 0x0002}) {
        variants.push_back({&kmi, profile, 0, "DTLS/CM"});
    }
    std::vector<std::uint8_t> kmi_gcm128;
    if (kmi.size() >= 56) {
        kmi_gcm128.assign(kmi.begin(), kmi.begin() + 56);
    }
    if (kmi_gcm.size() == 88) {
        for (auto profile : {0x0005, 0x0006}) {
            for (auto tag : {std::size_t{16}, std::size_t{8}}) {
                variants.push_back({&kmi_gcm, profile, tag,
                                    tag == 16 ? "DTLS/GCM16" : "DTLS/GCM8"});
            }
        }
    }
    if (kmi_gcm128.size() == 56) {
        for (auto tag : {std::size_t{16}, std::size_t{8}}) {
            variants.push_back({&kmi_gcm128, 0x0005, tag,
                                tag == 16 ? "DTLS/GCM128-16" : "DTLS/GCM128-8"});
        }
    }
    for (const auto& variant : variants) {
        for (bool active : {true, false}) {
            kobuz::media::AudioSrtpReceiver receiver;
            std::string error;
            if (!receiver.set_material(*variant.kmi, variant.profile, active, error,
                                       variant.tag)) continue;
            if (variant.profile == 0x0006 && active) {
                std::ofstream key_file("kobuz_debug/probe_gcm_key.bin", std::ios::binary);
                if (key_file) {
                    const auto& key = receiver.cipher_key();
                    const auto& salt = receiver.session_salt();
                    key_file.write(reinterpret_cast<const char*>(key.data()),
                                   static_cast<std::streamsize>(key.size()));
                    key_file.write(reinterpret_cast<const char*>(salt.data()),
                                   static_cast<std::streamsize>(salt.size()));
                }
            }
            if (variant.profile == 0x0001 || variant.profile == 0x0002) {
                for (std::uint32_t ssrc = 0; ssrc < 8; ++ssrc) {
                    for (std::uint32_t roc = 0; roc < 3; ++roc) {
                        auto probe = packets.front();
                        probe[8] = static_cast<std::uint8_t>(ssrc >> 24);
                        probe[9] = static_cast<std::uint8_t>(ssrc >> 16);
                        probe[10] = static_cast<std::uint8_t>(ssrc >> 8);
                        probe[11] = static_cast<std::uint8_t>(ssrc);
                        kobuz::media::AudioSrtpReceiver candidate;
                        std::string ignored;
                        if (!candidate.set_material(*variant.kmi, variant.profile,
                                                    active, ignored, variant.tag)) continue;
                        candidate.set_initial_roc(roc);
                        auto plain = candidate.unprotect(probe, false);
                        if (plain && plain->size() > 12 &&
                            ((*plain)[12] == 0x6f || (*plain)[12] == 0xef)) {
                            std::cout << "  TRAFIONO ssrc=" << ssrc << " roc=" << roc
                                      << " first=" << std::hex
                                      << static_cast<unsigned>((*plain)[12]) << std::dec << '\n';
                        }
                    }
                }
            }
            auto noauth = receiver.unprotect(packets.front(), false);
            std::uint64_t ok = 0;
            for (const auto& packet : packets) {
                if (receiver.unprotect(packet)) ++ok;
            }
            std::cout << variant.name << " profil=0x" << std::hex << variant.profile
                      << std::dec << (active ? " server-half" : " client-half")
                      << " ok=" << ok << "/" << packets.size();
            if (noauth && noauth->size() > 13) {
                std::cout << " plain12=" << std::hex
                          << static_cast<unsigned>((*noauth)[12]) << std::dec;
            }
            std::cout << '\n';
        }
    }
    {
        kobuz::media::AudioSrtpReceiver receiver;
        std::string ignored;
        if (receiver.set_material(kmi, 0x0001, true, ignored)) {
            for (std::uint32_t ssrc = 0; ssrc <= 0xffff; ++ssrc) {
                auto first = receiver.probe_first_byte(packets.front(), ssrc, 0);
                if (!first || (*first != 0xef && *first != 0x6f)) continue;
                bool all = true;
                for (const auto& packet : packets) {
                    auto byte = receiver.probe_first_byte(packet, ssrc, 0);
                    if (!byte || (*byte != 0xef && *byte != 0x6f)) { all = false; break; }
                }
                if (all) std::cout << "IV-SSRC-HIT ssrc=" << ssrc << '\n';
            }
        }
    }
    if (kmi_gcm.size() == 88) {
        std::vector<std::uint8_t> cm_from_88(60);
        std::copy_n(kmi_gcm.begin() + 32, 16, cm_from_88.begin());
        std::copy_n(kmi_gcm.begin() + 32, 16, cm_from_88.begin() + 16);
        std::copy_n(kmi_gcm.begin() + 76, 14, cm_from_88.begin() + 32);
        std::copy_n(kmi_gcm.begin() + 76, 14, cm_from_88.begin() + 46);
        kobuz::media::AudioSrtpReceiver receiver;
        std::string ignored;
        if (receiver.set_material(cm_from_88, 0x0001, true, ignored)) {
            bool valid = true;
            for (const auto& packet : packets) {
                auto plain = receiver.unprotect(packet, false);
                if (!plain || plain->size() <= 12 ||
                    ((*plain)[12] != 0x6f && (*plain)[12] != 0xef)) {
                    valid = false;
                    break;
                }
            }
            if (valid) std::cout << "CM-FROM-88-HIT\n";
        }
    }
    for (std::size_t key_offset : {std::size_t{0}, std::size_t{16}}) {
        for (std::size_t salt_offset : {std::size_t{32}, std::size_t{44}}) {
            if (key_offset + 32 > kmi.size() || salt_offset + 14 > kmi.size()) continue;
            std::vector<std::uint8_t> rearranged(92);
            std::copy_n(kmi.begin() + key_offset, 32, rearranged.begin());
            std::copy_n(kmi.begin() + key_offset, 32, rearranged.begin() + 32);
            std::copy_n(kmi.begin() + salt_offset, 14, rearranged.begin() + 64);
            std::copy_n(kmi.begin() + salt_offset, 14, rearranged.begin() + 78);
            kobuz::media::AudioSrtpReceiver receiver;
            std::string ignored;
            if (!receiver.set_material(rearranged, 0x0003, true, ignored)) continue;
            bool valid = true;
            for (const auto& packet : packets) {
                auto plain = receiver.unprotect(packet, false);
                if (!plain || plain->size() <= 12 ||
                    ((*plain)[12] != 0x6f && (*plain)[12] != 0xef)) {
                    valid = false;
                    break;
                }
            }
            if (valid) std::cout << "AES256-CM-HIT key=" << key_offset
                                 << " salt=" << salt_offset << '\n';
        }
    }
    {
        std::vector<std::uint8_t> announce_for_slice;
        {
            std::ifstream file("kobuz_debug/announce_material.bin", std::ios::binary);
            announce_for_slice.assign(std::istreambuf_iterator<char>(file),
                                      std::istreambuf_iterator<char>());
        }
        std::vector<const std::vector<std::uint8_t>*> sources{&kmi, &kmi_gcm};
        if (announce_for_slice.size() == 44) sources.push_back(&announce_for_slice);
        bool found = false;
        for (const auto* source : sources) {
            if (source->size() < 44 || found) continue;
            for (std::size_t key_off = 0; key_off + 32 <= source->size() && !found; ++key_off) {
                for (std::size_t salt_off = 0; salt_off + 12 <= source->size() && !found; ++salt_off) {
                    std::vector<std::uint8_t> arranged(88);
                    std::copy_n(source->begin() + key_off, 32, arranged.begin());
                    std::copy_n(source->begin() + key_off, 32, arranged.begin() + 32);
                    std::copy_n(source->begin() + salt_off, 12, arranged.begin() + 64);
                    std::copy_n(source->begin() + salt_off, 12, arranged.begin() + 76);
                    kobuz::media::AudioSrtpReceiver receiver;
                    std::string ignored;
                    if (!receiver.set_material(arranged, 0x0006, true, ignored)) continue;
                    bool all = true;
                    for (const auto& packet : packets) {
                        auto plain = receiver.unprotect(packet, false);
                        if (!plain || plain->size() <= 12 ||
                            ((*plain)[12] != 0x6f && (*plain)[12] != 0xef)) {
                            all = false;
                            break;
                        }
                    }
                    if (!all) continue;
                    std::uint64_t ok = 0;
                    receiver.set_initial_roc(0);
                    for (const auto& packet : packets) {
                        if (receiver.unprotect(packet)) ++ok;
                    }
                    if (ok == packets.size()) {
                        std::cout << "SLICE-HIT src=" << source->size()
                                  << " key=" << key_off << " salt=" << salt_off
                                  << " ok=" << ok << "/" << packets.size() << '\n';
                        found = true;
                    }
                }
            }
        }
    }
    {
        kobuz::media::AudioSrtpReceiver receiver;
        std::string ignored;
        if (receiver.set_material(kmi_gcm.empty() ? kmi : kmi_gcm, 0x0006, true, ignored)) {
            for (std::uint32_t ssrc = 0; ssrc <= 0xffff; ++ssrc) {
                bool all = true;
                for (const auto& packet : packets) {
                    auto copy = packet;
                    copy[8] = static_cast<std::uint8_t>(ssrc >> 24);
                    copy[9] = static_cast<std::uint8_t>(ssrc >> 16);
                    copy[10] = static_cast<std::uint8_t>(ssrc >> 8);
                    copy[11] = static_cast<std::uint8_t>(ssrc);
                    auto plain = receiver.unprotect(copy, false);
                    if (!plain || plain->size() <= 12 ||
                        ((*plain)[12] != 0x6f && (*plain)[12] != 0xef)) {
                        all = false;
                        break;
                    }
                }
                if (all) {
                    std::cout << "GCM-SSRC-HIT ssrc=" << ssrc << '\n';
                    break;
                }
            }
        }
    }
    for (std::size_t key_off = 0; key_off + 16 <= (kmi.size() > kmi_gcm.size() ? kmi.size() : kmi_gcm.size()); ++key_off) {
        for (std::size_t salt_off = 0; salt_off + 14 <= (kmi.size() > kmi_gcm.size() ? kmi.size() : kmi_gcm.size()); ++salt_off) {
            for (auto tag : {std::size_t{10}, std::size_t{4}}) {
                std::vector<std::uint8_t> arranged(60);
                std::copy_n(kmi.begin() + key_off, 16, arranged.begin());
                std::copy_n(kmi.begin() + key_off, 16, arranged.begin() + 16);
                std::copy_n(kmi.begin() + salt_off, 14, arranged.begin() + 32);
                std::copy_n(kmi.begin() + salt_off, 14, arranged.begin() + 46);
                kobuz::media::AudioSrtpReceiver receiver;
                std::string ignored;
                if (!receiver.set_material(arranged, 0x0001, true, ignored, tag)) continue;
                std::uint64_t ok = 0;
                for (const auto& packet : packets) {
                    if (receiver.unprotect(packet)) ++ok;
                }
                if (ok == packets.size()) {
                    std::cout << "CM-SLICE-HIT key=" << key_off << " salt=" << salt_off
                              << " tag=" << tag << '\n';
                }
            }
        }
    }
    for (std::uint32_t roc = 0; roc <= 4; ++roc) {
        kobuz::media::AudioSrtpReceiver receiver;
        std::string ignored;
        if (!receiver.set_material(kmi_gcm.empty() ? kmi : kmi_gcm, 0x0006, true, ignored)) continue;
        receiver.set_initial_roc(roc);
        std::uint64_t ok = 0;
        for (const auto& packet : packets) {
            if (receiver.unprotect(packet)) ++ok;
        }
        if (ok != 0) {
            std::cout << "GCM-ROC-HIT roc=" << roc << " ok=" << ok << "/"
                      << packets.size() << '\n';
        }
    }
    for (std::uint8_t key_label = 0; key_label < 8; ++key_label) {
        for (std::uint8_t salt_label = 0; salt_label < 8; ++salt_label) {
            std::vector<std::uint8_t> rearranged(60, 0);
            // Ustawiamy salt tak, zeby derive(label=0x00) dalo to samo co
            // derive(label=key_label) na oryginalnym salcie.
            const std::uint8_t key = 16, salt_len = 14;
            auto master_key = std::vector<std::uint8_t>(kmi.begin() + 16, kmi.begin() + 32);
            auto master_salt = std::vector<std::uint8_t>(kmi.begin() + 44, kmi.begin() + 58);
            std::copy(master_key.begin(), master_key.end(), rearranged.begin());
            std::copy(master_key.begin(), master_key.end(), rearranged.begin() + 16);
            master_salt[7] ^= key_label;
            std::copy(master_salt.begin(), master_salt.end(), rearranged.begin() + 32);
            master_salt[7] ^= key_label ^ salt_label;
            std::copy(master_salt.begin(), master_salt.end(), rearranged.begin() + 46);
            kobuz::media::AudioSrtpReceiver receiver;
            std::string ignored;
            if (!receiver.set_material(rearranged, 0x0001, true, ignored)) continue;
            bool valid = true;
            std::string firsts;
            for (const auto& packet : packets) {
                auto plain = receiver.unprotect(packet, false);
                if (!plain || plain->size() <= 12) { valid = false; break; }
                const unsigned b = static_cast<unsigned>((*plain)[12]);
                firsts += ' ' + std::to_string(b);
                if (b != 0x6f && b != 0xef) valid = false;
            }
            if (valid) {
                std::cout << "KDF-LABELS key=" << static_cast<unsigned>(key_label)
                          << " salt=" << static_cast<unsigned>(salt_label)
                          << " firsts:" << firsts << '\n';
            }
        }
    }
    for (std::size_t key_offset : {std::size_t{0}, std::size_t{16}, std::size_t{30}, std::size_t{44}}) {
        for (std::size_t salt_offset : {std::size_t{0}, std::size_t{16}, std::size_t{30},
                                        std::size_t{44}}) {
            if (key_offset + 16 > kmi.size() || salt_offset + 14 > kmi.size()) continue;
            std::vector<std::uint8_t> rearranged(60);
            std::copy_n(kmi.begin() + key_offset, 16, rearranged.begin());
            std::copy_n(kmi.begin() + key_offset, 16, rearranged.begin() + 16);
            std::copy_n(kmi.begin() + salt_offset, 14, rearranged.begin() + 32);
            std::copy_n(kmi.begin() + salt_offset, 14, rearranged.begin() + 46);
            kobuz::media::AudioSrtpReceiver receiver;
            std::string ignored;
            if (!receiver.set_material(rearranged, 0x0001, true, ignored)) continue;
            std::string firsts;
            bool valid = true;
            for (const auto& packet : packets) {
                auto plain = receiver.unprotect(packet, false);
                if (!plain || plain->size() <= 12) { valid = false; break; }
                const unsigned b = static_cast<unsigned>((*plain)[12]);
                firsts += ' ' + std::to_string(b);
                if (b != 0x6f && b != 0xef) valid = false;
            }
            if (valid) {
                std::cout << "KMI-LAYOUT key=" << key_offset << " salt=" << salt_offset
                          << " firsts:" << firsts << '\n';
            }
        }
    }
    {
        kobuz::media::AudioSrtpReceiver receiver;
        std::string ignored;
        if (receiver.set_material(kmi, 0x0001, true, ignored)) {
            std::cout << "ssrc=5 first bytes:";
            for (const auto& packet : packets) {
                auto copy = packet;
                copy[8] = 0; copy[9] = 0; copy[10] = 0; copy[11] = 5;
                auto plain = receiver.unprotect(copy, false);
                std::cout << ' ' << (plain && plain->size() > 12
                                         ? std::to_string(static_cast<unsigned>((*plain)[12]))
                                         : std::string("--"));
            }
            std::cout << '\n';
        }
    }
    for (std::uint32_t ssrc = 0; ssrc < 32; ++ssrc) {
        for (auto profile : {0x0001, 0x0002}) {
            for (auto tag : {std::size_t{0}, std::size_t{4}, std::size_t{8}, std::size_t{10}}) {
                for (std::size_t mki = 0; mki <= 16; ++mki) {
                    kobuz::media::AudioSrtpReceiver receiver;
                    std::string ignored;
                    if (!receiver.set_material(kmi, profile, true, ignored, tag, mki)) continue;
                    std::uint64_t ok = 0;
                    for (const auto& packet : packets) {
                        auto copy = packet;
                        copy[8] = static_cast<std::uint8_t>(ssrc >> 24);
                        copy[9] = static_cast<std::uint8_t>(ssrc >> 16);
                        copy[10] = static_cast<std::uint8_t>(ssrc >> 8);
                        copy[11] = static_cast<std::uint8_t>(ssrc);
                        if (receiver.unprotect(copy)) ++ok;
                    }
                    if (ok != 0) {
                        std::cout << "SSRC-OVERRIDE ssrc=" << ssrc << " profil=0x"
                                  << std::hex << profile << std::dec << " tag=" << tag
                                  << " mki=" << mki << " ok=" << ok << "/"
                                  << packets.size() << '\n';
                    }
                }
            }
        }
    }
    std::ifstream material_file("kobuz_debug/announce_material.bin", std::ios::binary);
    std::vector<std::uint8_t> material_bytes((std::istreambuf_iterator<char>(material_file)),
                                              std::istreambuf_iterator<char>());
    if (material_bytes.size() == 44) {
        kobuz::media::SrtpMaterial material{};
        std::copy_n(material_bytes.begin(), 32, material.master_key.begin());
        std::copy_n(material_bytes.begin() + 32, 12, material.master_salt.begin());
        kobuz::media::SrtpReceiver announce;
        if (announce.set_material(material)) {
            std::uint64_t ok = 0;
            for (const auto& packet : packets) {
                if (announce.unprotect(packet)) ++ok;
            }
            std::cout << "ANNOUNCE/GCM8 ok=" << ok << "/" << packets.size() << '\n';
        }
        // Ten sam material jako pelny AEAD_AES_256_GCM (tag 16 B).
        std::vector<std::uint8_t> announce_kmi(88);
        std::copy_n(material_bytes.begin(), 32, announce_kmi.begin());
        std::copy_n(material_bytes.begin(), 32, announce_kmi.begin() + 32);
        std::copy_n(material_bytes.begin() + 32, 12, announce_kmi.begin() + 64);
        std::copy_n(material_bytes.begin() + 32, 12, announce_kmi.begin() + 76);
        for (bool active : {true, false}) {
            kobuz::media::AudioSrtpReceiver receiver;
            std::string ignored;
            if (!receiver.set_material(announce_kmi, 0x0006, active, ignored)) continue;
            std::uint64_t ok = 0;
            for (const auto& packet : packets) {
                if (receiver.unprotect(packet)) ++ok;
            }
            std::cout << "ANNOUNCE/GCM16" << (active ? " server" : " client")
                      << " ok=" << ok << "/" << packets.size() << '\n';
        }
    }
    return 0;
}

namespace {
LONG WINAPI crash_handler(EXCEPTION_POINTERS* pointers) {
    const auto* record = pointers ? pointers->ExceptionRecord : nullptr;
    const void* address = record ? record->ExceptionAddress : nullptr;
    HMODULE module = nullptr;
    if (address) {
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCSTR>(address), &module);
    }
    char module_name[MAX_PATH]{};
    if (module) GetModuleFileNameA(module, module_name, MAX_PATH);
    const auto base = reinterpret_cast<std::uintptr_t>(module);
    KLOG("lifecycle", "CRASH code=" << (record ? record->ExceptionCode : 0)
         << " addr=" << address << " module=" << module_name
         << " module_offset="
         << (address && module ? reinterpret_cast<std::uintptr_t>(address) - base : 0)
         << " tid=" << GetCurrentThreadId());
    void* frames[16]{};
    const USHORT frame_count = CaptureStackBackTrace(0, 16, frames, nullptr);
    for (USHORT i = 0; i < frame_count; ++i) {
        HMODULE frame_module = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCSTR>(frames[i]), &frame_module);
        char name[MAX_PATH]{};
        if (frame_module) GetModuleFileNameA(frame_module, name, MAX_PATH);
        KLOG("lifecycle", "CRASH frame " << i << " " << name << "+"
             << (reinterpret_cast<std::uintptr_t>(frames[i]) -
                 reinterpret_cast<std::uintptr_t>(frame_module)));
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
}  // namespace

int main(int argc, char** argv) {
    SetUnhandledExceptionFilter(crash_handler);
    if (argc < 2) {
        help();
        return 0;
    }
    const std::string_view command = argv[1];
    if (command == "--help" || command == "-h") {
        help();
        return 0;
    }
    if (command == "--selftest") {
        const int failed = kobuz::run_selftest();
        if (failed == 0) {
            std::cout << "selftest: OK\n";
            return 0;
        }
        std::cerr << "selftest: " << failed << " niepowodzen\n";
        return 1;
    }
    if (command == "--audio-probe") {
        if (argc < 4) {
            std::cerr << "Uzycie: kobuz --audio-probe DUMP.bin KMI.bin [KMI_GCM.bin]\n";
            return 2;
        }
        return audio_probe(argv[2], argv[3], argc >= 5 ? argv[4] : nullptr);
    }
    if (command == "--handoff") {
        if (argc < 3) {
            std::cerr << "Podaj sciezke do handoff.json\n";
            return 2;
        }
        kobuz::SessionConfig config;
        std::string error;
        if (!kobuz::load_handoff(argv[2], config, error)) {
            std::cerr << "Blad handoffu: " << error << '\n';
            return 2;
        }
        std::cout << kobuz::describe(config) << '\n';
        return 0;
    }
    if (command == "--decode-test") {
        if (argc < 3) {
            std::cerr << "Uzycie: kobuz --decode-test PLIK.264\n";
            return 2;
        }
        kobuz::media::DecodeStats stats;
        std::string decode_error;
        if (!kobuz::media::decode_file(argv[2], stats, decode_error)) {
            std::cerr << "Dekodowanie nie udane: " << decode_error << '\n';
            return 4;
        }
        std::cout << "DECODE OK: packets=" << stats.packets << " frames=" << stats.frames
                  << " " << stats.width << 'x' << stats.height << " pix_fmt="
                  << kobuz::media::pixel_format_name(stats.pixel_format) << '\n';
        return 0;
    }
    if (command == "--stun-kat") {
        if (argc < 4) {
            std::cerr << "Uzycie: kobuz --stun-kat HANDOFF HEX\n";
            return 2;
        }
        return stun_kat(argc, argv);
    }
    if (command == "--stream") {
        if (argc < 5) {
            std::cerr << "Uzycie: kobuz --stream HANDOFF SEKUNDY PLIK.264\n";
            return 2;
        }
        int seconds = 15;
        try { seconds = std::stoi(argv[3]); } catch (...) { /* domyslne 15 s */ }
        return stream_session(argv[2], seconds, argv[4]);
    }
    if (command == "--play") {
        if (argc < 4) {
            std::cerr << "Uzycie: kobuz --play HANDOFF SEKUNDY\n";
            return 2;
        }
        int seconds = 15;
        try { seconds = std::stoi(argv[3]); } catch (...) { /* domyslne 15 s */ }
        for (int i = 4; i < argc; ++i) {
            if (std::string_view(argv[i]) == "--free-tier") g_free_tier_clock = true;
        }
        return stream_session(argv[2], seconds, "captures/live_play.264", true);
    }
    if (command == "--srtp-check") {
        if (argc < 5) {
            std::cerr << "Uzycie: kobuz --srtp-check HANDOFF CSV VIDEOLOG\n";
            return 2;
        }
        return srtp_check(argv[2], argv[3], argv[4]);
    }
    if (command == "--signal-check") {
        if (argc < 3) {
            std::cerr << "Podaj sciezke do handoff.json\n";
            return 2;
        }
        return signal_check(argv[2]);
    }
    std::cerr << "Nieznana komenda: " << command << '\n';
    help();
    return 2;
}
