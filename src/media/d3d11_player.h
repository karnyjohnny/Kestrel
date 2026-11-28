// Odgrywanie strumienia H.264 z dekodem D3D11VA i prezentacją w oknie
// borderless fullscreen. Kod wywodzi się z tests/n3350_h264_bench
// (wszystkie trzy backendy tam potwierdzone wizualnie).
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

struct AVFrame;

namespace kobuz::media {

class D3D11Player {
public:
    D3D11Player();
    ~D3D11Player();
    D3D11Player(const D3D11Player&) = delete;
    D3D11Player& operator=(const D3D11Player&) = delete;

    bool open(int width, int height, std::string& error);
    // Podajemy pełny Access Unit (tak jak z VideoReceiver).
    bool push(const std::uint8_t* au, std::size_t size, std::string& error);
    void drain();
    bool running() const;
    void* native_window() const;  // HWND dla Raw Input (fokus okna)

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace kobuz::media
