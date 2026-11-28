#include "net/sctp_client.h"

#include "common/debug_log.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <vector>

#include <usrsctp.h>

namespace kobuz::net {

namespace {

SctpClient* g_active = nullptr;  // conn_output nie ma kontekstu uzytkownika
std::mutex g_output_mutex;       // usrsctp timer thread moze pisac rownolegle

struct Channel {
    std::uint16_t sid;
    const char* label;
    std::uint8_t type;      // DCEP channel type + flags
    std::uint32_t rel_param;
    bool ordered;
};

// Profil z docs/SCTP.md (NVST_CHANNEL_PROFILE, wszystkie 8 kanalow).
constexpr Channel kChannels[] = {
    {0, "control_channel_reliable", 0x00, 0, true},
    {2, "custom_message_on_sctp_private_reliable", 0x00, 0, true},
    {4, "custom_message_on_sctp_private_partially_reliable", 0x01, 2, true},
    {6, "control_channel_partially_reliable", 0x82, 300, false},
    {8, "control_channel_unreliable", 0x81, 0, false},
    {10, "input_channel_partially_reliable", 0x82, 300, false},
    {12, "cursor_channel", 0x00, 0, true},
    {14, "rtcp_on_sctp_private", 0x00, 0, true},
};

void append_u16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}
void append_u32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    for (int i = 3; i >= 0; --i) out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

std::vector<std::uint8_t> dcep_open(const Channel& channel) {
    std::vector<std::uint8_t> out;
    const std::size_t label_length = std::strlen(channel.label);
    out.reserve(12 + label_length);
    out.push_back(0x03);  // DATA_CHANNEL_OPEN
    out.push_back(channel.type);
    append_u16(out, 0);  // priority
    append_u32(out, channel.rel_param);
    append_u16(out, static_cast<std::uint16_t>(label_length));
    append_u16(out, 0);  // protocol length
    out.insert(out.end(), channel.label, channel.label + label_length);
    return out;
}

}  // namespace

struct SctpClientImpl {
    DtlsClient* dtls = nullptr;
    SctpClient::OnMessage on_message;
    struct socket* socket = nullptr;
    bool up = false;
    std::string last_error;
    std::deque<std::vector<std::uint8_t>> tx_queue;
    std::mutex tx_mutex;

    // usrsctp moze wywolac conn_output ze swojego watku timerow. mbedTLS
    // wymaga jednego watku - wiec tylko kolejkujemy, a poll() oproznia
    // kolejke na watku glownym (dokladnie jak C11 docs/SCTP.md §4).
    bool write_dtls(void* buffer, std::size_t length) {
        if (dtls == nullptr) return false;
        const auto* bytes = static_cast<const std::uint8_t*>(buffer);
        {
            std::lock_guard<std::mutex> lock(tx_mutex);
            tx_queue.emplace_back(bytes, bytes + length);
        }
        return true;
    }

    bool flush_tx() {
        for (;;) {
            std::vector<std::uint8_t> packet;
            {
                std::lock_guard<std::mutex> lock(tx_mutex);
                if (tx_queue.empty()) return true;
                packet = std::move(tx_queue.front());
                tx_queue.pop_front();
            }
            KLOG("recovery", "SCTP DTLS OUT bytes=" << packet.size()
                 << " first=" << (packet.empty() ? 0u : static_cast<unsigned>(packet[0])));
            if (std::getenv("KOBUZ_SCTP_DEBUG") != nullptr) {
                std::fprintf(stderr, "[sctp] INIT HEX ");
                for (std::size_t i = 0; i < std::min<std::size_t>(packet.size(), 80); ++i) {
                    std::fprintf(stderr, "%02x,", static_cast<unsigned>(packet[i]));
                }
                std::fprintf(stderr, "\n");
            }
            if (!dtls->write_app(packet, last_error)) return false;
        }
    }
};

int conn_output(void*, void* buffer, std::size_t length, std::uint8_t, std::uint8_t) {
    if (g_active == nullptr || g_active->impl_ == nullptr) return -1;
    std::lock_guard<std::mutex> lock(g_output_mutex);
    return g_active->impl_->write_dtls(buffer, length) ? 0 : -1;
}

SctpClient::SctpClient() : impl_(std::make_unique<SctpClientImpl>()) {}

SctpClient::~SctpClient() {
    if (g_active == this) g_active = nullptr;
    if (impl_ && impl_->socket) usrsctp_close(impl_->socket);
}

bool SctpClient::start(DtlsClient& dtls, OnMessage on_message, std::string& error) {
    KLOG("recovery", "SCTP start begin");
    impl_->dtls = &dtls;
    impl_->on_message = std::move(on_message);
    g_active = this;

    static bool initialized = false;
    if (!initialized) {
        usrsctp_init(0, conn_output, nullptr);
        usrsctp_sysctl_set_sctp_rto_initial_default(3000);
        usrsctp_sysctl_set_sctp_rto_min_default(1000);
        usrsctp_sysctl_set_sctp_rto_max_default(60000);
        // Dzialajacy klient (str0m) wysyla INIT ~40 B. Domyślny usrsctp
        // dodaje opcje PR-SCTP/AUTH/ASCONF/RECONFIG/NRSACK/PKTDROP/ECN,
        // przez co nasz INIT mail 104 B i rig na niego nie odpowiadal.
        // PR-SCTP zostawiamy wlaczony - profil DCEP uzywa kanalow
        // partially-reliable/unordered i referencyjny klient go oferuje.
        usrsctp_sysctl_set_sctp_auth_enable(0);
        usrsctp_sysctl_set_sctp_asconf_enable(0);
        usrsctp_sysctl_set_sctp_auto_asconf(0);
        usrsctp_sysctl_set_sctp_reconfig_enable(0);
        usrsctp_sysctl_set_sctp_nrsack_enable(0);
        usrsctp_sysctl_set_sctp_pktdrop_enable(0);
        usrsctp_sysctl_set_sctp_ecn_enable(0);
        initialized = true;
        KLOG("recovery", "SCTP timing: global init done");
    }
    usrsctp_register_address(this);
    KLOG("recovery", "SCTP timing: register_address done");

    impl_->socket = usrsctp_socket(AF_CONN, SOCK_STREAM, IPPROTO_SCTP,
                                   nullptr, nullptr, 0, nullptr);
    if (!impl_->socket) {
        error = "usrsctp_socket failed";
        return false;
    }
    KLOG("recovery", "SCTP timing: socket done");
    usrsctp_set_non_blocking(impl_->socket, 1);
    const int receive_info = 1;  // zwykly int, NIE SCTP_EVENT
    (void)usrsctp_setsockopt(impl_->socket, IPPROTO_SCTP, SCTP_RECVRCVINFO,
                             &receive_info, sizeof(receive_info));
    // Subskrypcja ASSOC_CHANGE jest potrzebna, zeby recvv zwrocil COMM_UP.
    // Bez niej connected_ nigdy nie zostaje ustawione (kn_sctp.c:430-435).
    struct sctp_event assoc_event{};
    assoc_event.se_assoc_id = SCTP_ALL_ASSOC;
    assoc_event.se_type = SCTP_ASSOC_CHANGE;
    assoc_event.se_on = 1;
    (void)usrsctp_setsockopt(impl_->socket, IPPROTO_SCTP, SCTP_EVENT,
                             &assoc_event, sizeof(assoc_event));
    int buffer_size = 1024 * 1024;
    (void)usrsctp_setsockopt(impl_->socket, SOL_SOCKET, SO_RCVBUF, &buffer_size,
                             sizeof(buffer_size));
    (void)usrsctp_setsockopt(impl_->socket, SOL_SOCKET, SO_SNDBUF, &buffer_size,
                             sizeof(buffer_size));
    struct sctp_initmsg init{};
    init.sinit_num_ostreams = 65535;
    init.sinit_max_instreams = 65535;
    init.sinit_max_attempts = 65535;
    init.sinit_max_init_timeo = 60;
    (void)usrsctp_setsockopt(impl_->socket, IPPROTO_SCTP, SCTP_INITMSG,
                             &init, sizeof(init));

    KLOG("recovery", "SCTP timing: sockopts done");
    sockaddr_conn local{};
    local.sconn_family = AF_CONN;
    local.sconn_port = htons(5000);
    local.sconn_addr = this;
    if (usrsctp_bind(impl_->socket, reinterpret_cast<sockaddr*>(&local),
                     sizeof(local)) != 0) {
        error = "usrsctp_bind failed";
        return false;
    }
    KLOG("recovery", "SCTP timing: bind done");
    sockaddr_conn remote = local;
    remote.sconn_port = htons(5000);
    if (usrsctp_connect(impl_->socket, reinterpret_cast<sockaddr*>(&remote),
                        sizeof(remote)) != 0) {
        if (errno != EINPROGRESS && errno != EWOULDBLOCK && errno != EINTR) {
            error = "usrsctp_connect failed";
            return false;
        }
    }
    KLOG("recovery", "SCTP start done (INIT zakolejkowany przez usrsctp)");
    return true;
}

bool SctpClient::send(std::uint16_t sid, std::uint32_t ppid,
                      std::span<const std::uint8_t> data, bool unordered,
                      std::uint32_t lifetime_ms) {
    if (!impl_->socket || !connected_) return false;
    if (lifetime_ms > 0) {
        // PR-SCTP TTL 300 ms — kanał SID 6 jest negocjowany jako
        // MaxPacketLifetime(300), więc wysyłanie bez tego parametru nie
        // odpowiada profilowi ustalonemu w DCEP.
        struct sctp_sendv_spa spa{};
        spa.sendv_flags = SCTP_SEND_SNDINFO_VALID | SCTP_SEND_PRINFO_VALID;
        spa.sendv_sndinfo.snd_sid = sid;
        spa.sendv_sndinfo.snd_ppid = htonl(ppid);
        if (unordered) spa.sendv_sndinfo.snd_flags |= SCTP_UNORDERED;
        spa.sendv_prinfo.pr_policy = SCTP_PR_SCTP_TTL;
        spa.sendv_prinfo.pr_value = lifetime_ms;
        return usrsctp_sendv(impl_->socket, data.data(), data.size(), nullptr, 0,
                             &spa, sizeof(spa), SCTP_SENDV_SPA, 0) >= 0;
    }
    struct sctp_sndinfo info{};
    info.snd_sid = sid;
    info.snd_ppid = htonl(ppid);  // usrsctp oczekuje network order
    if (unordered) info.snd_flags |= SCTP_UNORDERED;
    return usrsctp_sendv(impl_->socket, data.data(), data.size(), nullptr, 0,
                         &info, sizeof(info), SCTP_SENDV_SNDINFO, 0) >= 0;
}

void SctpClient::inject(std::span<const std::uint8_t> data) {
    if (data.empty()) return;
    usrsctp_conninput(this, const_cast<std::uint8_t*>(data.data()), data.size(), 0);
}

void SctpClient::poll() {
    if (!impl_->socket) return;
    if (!impl_->flush_tx()) return;
    std::array<std::uint8_t, 16384> buffer{};
    sockaddr_in from{};
    socklen_t from_length = sizeof(from);
    struct sctp_rcvinfo info{};
    socklen_t info_length = sizeof(info);
    unsigned int info_type = 0;
    int message_flags = 0;
    for (;;) {
        info_length = sizeof(info);  // usrsctp wymaga wstepnego ustawienia
        const int received = usrsctp_recvv(
            impl_->socket, buffer.data(), buffer.size(),
            reinterpret_cast<sockaddr*>(&from), &from_length,
            &info, &info_length, &info_type, &message_flags);
        if (received <= 0) break;
        if (std::getenv("KOBUZ_SCTP_DEBUG") != nullptr) {
            std::fprintf(stderr, "[sctp] recvv n=%d flags=%x infotype=%u\n",
                         received, message_flags, info_type);
        }
        if (message_flags & MSG_NOTIFICATION) {
            const auto* notification =
                reinterpret_cast<const union sctp_notification*>(buffer.data());
            if (notification->sn_header.sn_type == SCTP_ASSOC_CHANGE &&
                notification->sn_assoc_change.sac_state == SCTP_COMM_UP && !impl_->up) {
                impl_->up = true;
                connected_ = true;
                for (const auto& channel : kChannels) {
                    const auto message = dcep_open(channel);
                    struct sctp_sndinfo send_info{};
                    send_info.snd_sid = channel.sid;
                    // C11 z PLAY 200: DCEP=50, STRING=51, BINARY=53
                    // (kn_sctp.h:68-73). 51 to nie DCEP.
                    send_info.snd_ppid = htonl(50);
                    send_info.snd_flags = channel.ordered ? 0 : SCTP_UNORDERED;
                    (void)usrsctp_sendv(impl_->socket, message.data(), message.size(),
                                        nullptr, 0, &send_info, sizeof(send_info),
                                        SCTP_SENDV_SNDINFO, 0);
                }
            }
            continue;
        }
        if (impl_->on_message) {
            const auto payload = std::span<const std::uint8_t>(
                buffer.data(), static_cast<std::size_t>(received));
            impl_->on_message(info.rcv_sid, ntohl(info.rcv_ppid), payload);
        }
    }
}

}  // namespace kobuz::net
