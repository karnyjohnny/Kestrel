// Enkoder wejścia NVST — port z N3350Now/vendor/opennow-streamer/transport/src/nvst_input.rs.
// Ramki 0x0206 wysyłane przez SCTP; format i wektory golden z testów Rust.
#pragma once

#include <cstdint>
#include <vector>

namespace kobuz::input {

enum class Route { ControlReliable, ControlPartial };

struct EncodedInput {
    Route route = Route::ControlReliable;
    std::vector<std::uint8_t> bytes;
    bool meaningful = false;
};

std::uint64_t now_us();

EncodedInput mouse_relative(std::int16_t dx, std::int16_t dy, std::uint64_t timestamp_us);
EncodedInput mouse_button(std::uint8_t button, bool down, std::uint64_t timestamp_us);
EncodedInput mouse_wheel(std::int16_t dx, std::int16_t dy, std::uint64_t timestamp_us);
EncodedInput key(std::uint16_t virtual_key, std::uint16_t modifiers, bool down,
                 std::uint64_t timestamp_us);

// 8 komunikatów aktywacji wysyłanych po PLAY na kanale reliable.
std::vector<std::vector<std::uint8_t>> activation_chain(std::uint64_t timestamp_us);
std::vector<std::uint8_t> control_keepalive(std::uint32_t stream_value);
// VK 0x7C (F13) down+up — anti-AFK z klienta referencyjnego.
std::vector<std::vector<std::uint8_t>> anti_afk_pulse(std::uint64_t timestamp_us);

}  // namespace kobuz::input
