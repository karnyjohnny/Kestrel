// Przechwytywanie prawdziwego inputu przez Raw Input (WM_INPUT), wzorzec
// z N3350Now/src/raw_input.rs. Osobny wątek z oknem message-only.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace kobuz::input {

struct RawEvent {
    enum class Kind { MouseMove, MouseButton, MouseWheel, Key };
    Kind kind = Kind::MouseMove;
    std::int32_t a = 0;   // MouseMove: dx, MouseButton: index, Key: VK
    std::int32_t b = 0;    // MouseMove: dy, MouseWheel: dy
    std::int32_t down = 0; // MouseButton/Key: 1=naciśnięcie
    std::uint64_t qpc_ticks = 0;
};

class RawInputSource {
public:
    RawInputSource() = default;
    ~RawInputSource();
    RawInputSource(const RawInputSource&) = delete;
    RawInputSource& operator=(const RawInputSource&) = delete;

    bool start(HWND stream_window);
    void stop();
    // Zwraca tylko zdarzenia, gdy okno strumienia ma fokus (RIDEV_INPUTSINK
    // dostarcza też zdarzenia z innych okien — musimy je odfiltrować).
    std::vector<RawEvent> poll(bool focused);
    void push_raw(RawEvent event);  // używane przez wndproc wątku
    std::uint64_t dropped_events() const noexcept {
        return dropped_events_.load(std::memory_order_relaxed);
    }

private:
    std::atomic<bool> stopping_{false};
    std::atomic<std::uint64_t> dropped_events_{0};
    std::thread worker_;
    std::mutex mutex_;
    std::deque<RawEvent> queue_;
    HWND stream_window_ = nullptr;
    bool timing_enabled_ = false;
};

}  // namespace kobuz::input
