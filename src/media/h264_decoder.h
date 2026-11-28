// Minimalny dekoder H.264 (Annex B) na libavcodec z lokalnego buildu
// goldmont. Bez avformat: access unity wyciagamy av_parser_parse2.
#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>

namespace kobuz::media {

struct DecodeStats {
    std::uint64_t packets = 0;
    std::uint64_t frames = 0;
    int width = 0;
    int height = 0;
    int pixel_format = -1;
};

class H264Decoder {
public:
    H264Decoder();
    ~H264Decoder();
    H264Decoder(const H264Decoder&) = delete;
    H264Decoder& operator=(const H264Decoder&) = delete;

    bool open(std::string& error);
    // Puść surowy strumieň Annex B; zwraca false tylko przy bledzie dekodera.
    bool push(std::span<const std::uint8_t> annex_b, DecodeStats& stats, std::string& error);
    void flush(DecodeStats& stats);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Wygodny test offline: dekoduje caly plik .264 i zwraca statystyki.
bool decode_file(const std::string& path, DecodeStats& stats, std::string& error);

std::string pixel_format_name(int format);

}  // namespace kobuz::media
