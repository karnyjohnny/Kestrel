// Odtwarzanie audio z bundle'u: Opus (FFmpeg) + WASAPI shared mode.
// Kolejka jest buforem jittera wedlug znacznikow RTP; pompa pracuje co
// 10 ms niezaleznie od przyjscia pakietu — inaczej WASAPI glodnieje i
// adaptacyjny pre-roll ucieka do 200 ms.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace kobuz::media {

struct AudioStats {
    std::uint64_t frames_received = 0;
    std::uint64_t frames_decoded = 0;
    std::uint64_t decode_errors = 0;
    std::uint64_t frames_dropped = 0;
    std::uint64_t underruns = 0;
    std::uint64_t render_calls = 0;
    int jitter_target_ms = 45;
    int preroll_ms = 80;
};

class AudioPlayer {
public:
    AudioPlayer();
    ~AudioPlayer();
    AudioPlayer(const AudioPlayer&) = delete;
    AudioPlayer& operator=(const AudioPlayer&) = delete;

    bool open(std::string& error);
    // Kolejka wedlug timestampu RTP (48 kHz). Wywolywane z watku sieci.
    void submit(std::uint32_t rtp_timestamp, std::vector<std::uint8_t> opus);
    void close();
    AudioStats stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace kobuz::media
