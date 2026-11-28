#include "input/raw_input_win.h"

#include <cstdlib>
#include <cstring>

namespace kobuz::input {
namespace {

RawInputSource* g_source = nullptr;

LRESULT CALLBACK raw_wnd_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message != WM_INPUT || g_source == nullptr) {
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
    auto emit = [](RawEvent::Kind kind, std::int32_t a, std::int32_t b, std::int32_t down) {
        RawEvent event;
        event.kind = kind;
        event.a = a;
        event.b = b;
        event.down = down;
        g_source->push_raw(event);
    };
    UINT size = 0;
    GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT,
                    nullptr, &size, sizeof(RAWINPUTHEADER));
    if (size == 0 || size > 4096) return 0;
    std::vector<unsigned char> buffer(size);
    if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT,
                        buffer.data(), &size, sizeof(RAWINPUTHEADER)) != size) {
        return 0;
    }
    auto* raw = reinterpret_cast<RAWINPUT*>(buffer.data());
    if (raw->header.dwType == RIM_TYPEMOUSE) {
        const auto& mouse = raw->data.mouse;
        if ((mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0) {
            emit(RawEvent::Kind::MouseMove, mouse.lLastX, mouse.lLastY, 0);
        }
        const USHORT flags = mouse.usButtonFlags;
        struct ButtonMap { USHORT down, up; std::uint8_t index; };
        static const ButtonMap buttons[] = {
            {RI_MOUSE_LEFT_BUTTON_DOWN,   RI_MOUSE_LEFT_BUTTON_UP,   1},
            {RI_MOUSE_MIDDLE_BUTTON_DOWN, RI_MOUSE_MIDDLE_BUTTON_UP, 2},
            {RI_MOUSE_RIGHT_BUTTON_DOWN,  RI_MOUSE_RIGHT_BUTTON_UP,  3},
            {RI_MOUSE_BUTTON_4_DOWN,      RI_MOUSE_BUTTON_4_UP,      4},
            {RI_MOUSE_BUTTON_5_DOWN,      RI_MOUSE_BUTTON_5_UP,      5},
        };
        for (const auto& button : buttons) {
            if (flags & button.down) emit(RawEvent::Kind::MouseButton, button.index, 0, 1);
            if (flags & button.up)   emit(RawEvent::Kind::MouseButton, button.index, 0, 0);
        }
        if (flags & RI_MOUSE_WHEEL) {
            emit(RawEvent::Kind::MouseWheel, 0,
                 static_cast<std::int16_t>(mouse.usButtonData), 0);
        }
        if (flags & RI_MOUSE_HWHEEL) {
            emit(RawEvent::Kind::MouseWheel,
                 static_cast<std::int16_t>(mouse.usButtonData), 0, 0);
        }
    } else if (raw->header.dwType == RIM_TYPEKEYBOARD) {
        const auto& keyboard = raw->data.keyboard;
        const bool e0 = (keyboard.Flags & 0x02) != 0;
        UINT vk = keyboard.VKey;
        switch (keyboard.MakeCode) {
            case 0x1d: vk = e0 ? VK_RCONTROL : VK_LCONTROL; break;
            case 0x2a: vk = VK_LSHIFT; break;
            case 0x36: vk = VK_RSHIFT; break;
            case 0x38: vk = e0 ? VK_RMENU : VK_LMENU; break;
            case 0x5b: vk = VK_LWIN; break;
            case 0x5c: vk = VK_RWIN; break;
            default: break;
        }
        const bool down = (keyboard.Flags & 0x01) == 0;
        // Raw Input auto-repeat: ignorujemy powtórzenia trzymanego klawisza.
        static bool pressed[256] = {};
        if (vk < 256 && pressed[vk] == down) return 0;
        if (vk < 256) pressed[vk] = down;
        if (vk != 0) emit(RawEvent::Kind::Key, static_cast<std::int32_t>(vk), 0, down ? 1 : 0);
    }
    return 0;
}

}  // namespace

bool RawInputSource::start(HWND stream_window) {
    stream_window_ = stream_window;
    stopping_.store(false);
    timing_enabled_ = std::getenv("KOBUZ_INPUT_TIMING") != nullptr;
    g_source = this;
    worker_ = std::thread([this]() {
        const bool priority_opt_out =
            std::getenv("KOBUZ_THREAD_PRIORITY") != nullptr &&
            std::strcmp(std::getenv("KOBUZ_THREAD_PRIORITY"), "0") == 0;
        if (!priority_opt_out) {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        }
        WNDCLASSW wc{};
        wc.lpfnWndProc = raw_wnd_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"KobuzRawInput";
        RegisterClassW(&wc);
        const HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"raw",
                                         0, 0, 0, 0, 0, HWND_MESSAGE,
                                         nullptr, wc.hInstance, nullptr);
        if (!hwnd) return;
        const RAWINPUTDEVICE devices[2] = {
            {0x01, 0x02, RIDEV_INPUTSINK, hwnd},  // mysz
            {0x01, 0x06, RIDEV_INPUTSINK, hwnd},  // klawiatura
        };
        RegisterRawInputDevices(devices, 2, sizeof(RAWINPUTDEVICE));
        MSG message;
        while (!stopping_.load()) {
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            Sleep(1);
        }
        DestroyWindow(hwnd);
    });
    return worker_.joinable();
}

void RawInputSource::push_raw(RawEvent event) {
    if (timing_enabled_) {
        LARGE_INTEGER timestamp{};
        QueryPerformanceCounter(&timestamp);
        event.qpc_ticks = static_cast<std::uint64_t>(timestamp.QuadPart);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (queue_.size() < 512) {
        queue_.push_back(event);
    } else if (timing_enabled_) {
        dropped_events_.fetch_add(1, std::memory_order_relaxed);
    }
}

std::vector<RawEvent> RawInputSource::poll(bool focused) {
    std::vector<RawEvent> out;
    if (!focused) {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.clear();  // nie wysyłamy inputu, gdy okno nie ma fokusu
        return out;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    while (!queue_.empty()) {
        out.push_back(queue_.front());
        queue_.pop_front();
    }
    return out;
}

void RawInputSource::stop() {
    stopping_.store(true);
    if (worker_.joinable()) worker_.join();
    if (g_source == this) g_source = nullptr;
}

RawInputSource::~RawInputSource() { stop(); }

}  // namespace kobuz::input
