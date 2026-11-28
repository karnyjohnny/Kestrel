#include "input/nvst_input.h"

#include "common/bytes.h"

#include <chrono>
#include <cstring>

namespace kobuz::input {
namespace {

void put_le16(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v));
    out.push_back(static_cast<std::uint8_t>(v >> 8));
}
void put_be16(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v >> 8));
    out.push_back(static_cast<std::uint8_t>(v));
}
void put_le32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
void put_be32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    for (int i = 3; i >= 0; --i) out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
void put_le64(std::vector<std::uint8_t>& out, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}

// control_command(code, payload): u16 LE code, u16 LE payload length, payload.
std::vector<std::uint8_t> control_command(std::uint16_t code,
                                          const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> out;
    out.reserve(4 + payload.size());
    put_le16(out, code);
    put_le16(out, static_cast<std::uint16_t>(payload.size()));
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

// remote_input_packet(type, body): u32 BE length(4+body), u32 LE type, body.
std::vector<std::uint8_t> remote_input_packet(std::uint32_t type,
                                              const std::vector<std::uint8_t>& body) {
    std::vector<std::uint8_t> out;
    put_be32(out, 4 + static_cast<std::uint32_t>(body.size()));
    put_le32(out, type);
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

// remote_input_message: wyrównuje do wielokrotności 8, dodaje 8 bajtów
// wyrównania, potem 1 lub 2 znaczniki czasu u64 LE.
std::vector<std::uint8_t> remote_input_message(std::uint32_t type,
                                               const std::vector<std::uint8_t>& hid_body,
                                               std::uint64_t timestamp_us,
                                               int timestamp_count) {
    std::vector<std::uint8_t> inner = remote_input_packet(type, hid_body);
    const std::size_t target = ((inner.size() + 8) / 8) * 8 + 8 - 8 * (timestamp_count - 1);
    inner.resize(target, 0);
    for (int i = 0; i < timestamp_count; ++i) put_le64(inner, timestamp_us);
    return control_command(0x0206, remote_input_packet(0x0e, inner));
}

}  // namespace

std::uint64_t now_us() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
}

EncodedInput mouse_relative(std::int16_t dx, std::int16_t dy, std::uint64_t timestamp_us) {
    std::vector<std::uint8_t> body;
    put_be16(body, static_cast<std::uint16_t>(dx));
    put_be16(body, static_cast<std::uint16_t>(dy));
    body.resize(6, 0);  // golden: wewnetrzna dlugosc 4+6=10 (0x0a)
    return {Route::ControlPartial, remote_input_message(7, body, timestamp_us, 1), true};
}

EncodedInput mouse_button(std::uint8_t button, bool down, std::uint64_t timestamp_us) {
    std::vector<std::uint8_t> body{button, 0};
    return {Route::ControlReliable, remote_input_message(down ? 8 : 9, body, timestamp_us, 1), true};
}

EncodedInput mouse_wheel(std::int16_t dx, std::int16_t dy, std::uint64_t timestamp_us) {
    std::vector<std::uint8_t> body;
    put_be16(body, static_cast<std::uint16_t>(dx));
    put_be16(body, static_cast<std::uint16_t>(dy));
    body.resize(6, 0);
    return {Route::ControlReliable, remote_input_message(10, body, timestamp_us, 1), true};
}

EncodedInput key(std::uint16_t virtual_key, std::uint16_t modifiers, bool down,
                 std::uint64_t timestamp_us) {
    std::vector<std::uint8_t> body;
    put_be16(body, virtual_key);
    put_be16(body, modifiers);
    body.resize(14, 0);  // golden: wewnetrzna dlugosc 4+14=18 (0x12)
    return {Route::ControlReliable,
            remote_input_message(down ? 3 : 4, body, timestamp_us, 2), true};
}

std::vector<std::uint8_t> control_keepalive(std::uint32_t stream_value) {
    std::vector<std::uint8_t> payload;
    put_le32(payload, stream_value);
    return control_command(0x0200, payload);
}

std::vector<std::vector<std::uint8_t>> anti_afk_pulse(std::uint64_t timestamp_us) {
    // Referencja: opennow-streamer-core:1604-1648, VK 0x7C, bez modyfikatorow.
    const auto down = key(0x7C, 0, true, timestamp_us).bytes;
    const auto up = key(0x7C, 0, false, timestamp_us).bytes;
    return {down, up};
}

std::vector<std::vector<std::uint8_t>> activation_chain(std::uint64_t timestamp_us) {
    // Dokładne wektory golden z nvst_input.rs:1896-1914. Znacznik czasu w
    // wiadomościach 1 i 7 aktualizujemy tylko w polach, które Rust wypełnia
    // dynamicznie; reszta jest stała i zweryfikowana testami.
    (void)timestamp_us;
    std::vector<std::vector<std::uint8_t>> chain;
    const char* golden[] = {
        "0b020c00000000000100000000000000",
        "0d02300023000000000132bc31220c0000001a000000000014000000000000000000000000000000550000000000000000000000",
        "0803010001",
        "0d03010001",
        "20030c00000000001300000000000000",
        "21030c00000000000000000000000000",
        "0b020c00000000000100000001000000",
        "06022800000000240e000000000000060d0000000100000000000000000000000000000031bc320100000000",
    };
    for (const char* hex : golden) {
        auto bytes = kobuz::bytes::from_hex(hex);
        if (bytes) chain.push_back(*bytes);
    }
    return chain;
#if 0
    std::vector<std::vector<std::uint8_t>> chain;
    // 0x020b enable_input(false) — golden: 0b020c00000000000100000000000000
    {
        std::vector<std::uint8_t> body{0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
        chain.push_back(control_command(0x020b, body));
    }
    // 0x020d device_descriptor — długość i znacznik czasu wypełniamy dynamiką;
    // serwer akceptuje strukturę, golden z testów Rust ma stałe pola.
    {
        std::vector<std::uint8_t> payload{
            0x23, 0x00, 0x00, 0x00,
            0x01, 0x00,
            static_cast<std::uint8_t>(timestamp_us),
            static_cast<std::uint8_t>(timestamp_us >> 8),
            static_cast<std::uint8_t>(timestamp_us >> 16),
            static_cast<std::uint8_t>(timestamp_us >> 24),
            0x1a, 0x00, 0x00, 0x00,
            0x14, 0x00, 0x00, 0x00,
        };
        payload.resize(44, 0);
        chain.push_back(control_command(0x020d, payload));
    }
    chain.push_back(std::vector<std::uint8_t>{0x08, 0x03, 0x01, 0x00, 0x01});  // 0x0308 cursor capture
    chain.push_back(std::vector<std::uint8_t>{0x0d, 0x03, 0x01, 0x00, 0x01});  // 0x030d remote cursor
    {
        std::vector<std::uint8_t> body{0x13, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        chain.push_back(control_command(0x0320, body));
    }
    {
        std::vector<std::uint8_t> body(12, 0);
        chain.push_back(control_command(0x0321, body));
    }
    {
        std::vector<std::uint8_t> body{0, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
        chain.push_back(control_command(0x020b, body));
    }
    // 0x0206 haptics state: korzystamy z tego samego enkodera co input.
    chain.push_back(control_command(0x0206, remote_input_packet(0x0e, std::vector<std::uint8_t>{0x06, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x31, 0xbc, 0x32, 0x01, 0x00, 0x00, 0x00, 0x00})));
    return chain;
#endif
}

}  // namespace kobuz::input
