#include "media/h264_decoder.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
}

// FFmpeg 9.x: avcodec_get_hw_config(codec, int) - nie uzywamy starego void**.
namespace kobuz::media {

struct H264Decoder::Impl {
    const AVCodec* codec = nullptr;
    AVCodecContext* context = nullptr;
    AVCodecParserContext* parser = nullptr;
    AVFrame* frame = nullptr;
    AVPacket* packet = nullptr;
};

H264Decoder::H264Decoder() : impl_(std::make_unique<Impl>()) {}

H264Decoder::~H264Decoder() {
    if (!impl_) return;
    if (impl_->packet) av_packet_free(&impl_->packet);
    if (impl_->frame) av_frame_free(&impl_->frame);
    if (impl_->parser) av_parser_close(impl_->parser);
    if (impl_->context) avcodec_free_context(&impl_->context);
}

bool H264Decoder::open(std::string& error) {
    impl_->codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!impl_->codec) {
        error = "Brak dekodera H.264 w libavcodec";
        return false;
    }
    impl_->context = avcodec_alloc_context3(impl_->codec);
    impl_->frame = av_frame_alloc();
    impl_->packet = av_packet_alloc();
    if (!impl_->context || !impl_->frame || !impl_->packet) {
        error = "Nie udalo sie alokowac kontekstu dekodera";
        return false;
    }
    // Synthesized/GFN stream jest 8-bit 4:2:0 (z logow: bitDepth=8, chroma 0).
    impl_->context->thread_count = 2;
    const int result = avcodec_open2(impl_->context, impl_->codec, nullptr);
    if (result < 0) {
        char buffer[AV_ERROR_MAX_STRING_SIZE]{};
        av_strerror(result, buffer, sizeof(buffer));
        error = std::string("avcodec_open2: ") + buffer;
        return false;
    }
    impl_->parser = av_parser_init(AV_CODEC_ID_H264);
    if (!impl_->parser) {
        error = "Brak parsera H.264";
        return false;
    }
    return true;
}

static void collect_frames(AVCodecContext* context, AVFrame* frame, DecodeStats& stats) {
    for (;;) {
        const int result = avcodec_receive_frame(context, frame);
        if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) return;
        if (result < 0) return;
        ++stats.frames;
        stats.width = frame->width;
        stats.height = frame->height;
        stats.pixel_format = frame->format;
        av_frame_unref(frame);
    }
}

bool H264Decoder::push(std::span<const std::uint8_t> annex_b, DecodeStats& stats,
                       std::string& error) {
    std::uint8_t* packet_data = nullptr;
    int packet_size = 0;
    const int used = av_parser_parse2(
        impl_->parser, impl_->context, &packet_data, &packet_size,
        annex_b.data(), static_cast<int>(annex_b.size()),
        AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
    if (used < 0) {
        error = "av_parser_parse2 zwrocil blad";
        return false;
    }
    if (packet_size > 0 && packet_data != nullptr) {
        const int result = av_new_packet(impl_->packet, packet_size);
        if (result < 0) {
            error = "av_new_packet nie udal sie";
            return false;
        }
        std::memcpy(impl_->packet->data, packet_data, static_cast<std::size_t>(packet_size));
        ++stats.packets;
        if (avcodec_send_packet(impl_->context, impl_->packet) == 0) {
            collect_frames(impl_->context, impl_->frame, stats);
        }
        av_packet_unref(impl_->packet);
    }
    return true;
}

void H264Decoder::flush(DecodeStats& stats) {
    // Opróżnij parser (może trzymać ostatni access unit).
    std::uint8_t* packet_data = nullptr;
    int packet_size = 0;
    av_parser_parse2(impl_->parser, impl_->context, &packet_data, &packet_size,
                     nullptr, 0, AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
    if (packet_size > 0 && packet_data) {
        if (av_new_packet(impl_->packet, packet_size) == 0) {
            std::memcpy(impl_->packet->data, packet_data,
                        static_cast<std::size_t>(packet_size));
            ++stats.packets;
            if (avcodec_send_packet(impl_->context, impl_->packet) == 0) {
                collect_frames(impl_->context, impl_->frame, stats);
            }
            av_packet_unref(impl_->packet);
        }
    }
    avcodec_send_packet(impl_->context, nullptr);
    collect_frames(impl_->context, impl_->frame, stats);
}

bool decode_file(const std::string& path, DecodeStats& stats, std::string& error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        error = "Nie mozna otworzyc pliku: " + path;
        return false;
    }
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(file)),
                                          std::istreambuf_iterator<char>());
    if (bytes.empty()) {
        error = "Plik jest pusty";
        return false;
    }
    H264Decoder decoder;
    if (!decoder.open(error)) return false;
    // Plik z --stream to konkatenacja Access Unit (kazdy zaczyna sie od
    // kodu startowego 00 00 00 01). Pchniecie 7 MB jako jednego pakietu
    // dekodowalo tylko pierwsza klatke - dzielimy na AU.
    std::size_t start = 0;
    for (std::size_t i = 0; i + 4 < bytes.size(); ++i) {
        if (bytes[i] == 0 && bytes[i + 1] == 0 && bytes[i + 2] == 0 &&
            bytes[i + 3] == 1 && i > start) {
            if (!decoder.push(std::span<const std::uint8_t>(bytes).subspan(start, i - start),
                              stats, error)) return false;
            start = i;
        }
    }
    if (!decoder.push(std::span<const std::uint8_t>(bytes).subspan(start), stats, error)) {
        return false;
    }
    decoder.flush(stats);
    return stats.frames > 0;
}

std::string pixel_format_name(int format) {
    const char* name = av_get_pix_fmt_name(static_cast<AVPixelFormat>(format));
    return name == nullptr ? "nieznany" : name;
}

}  // namespace kobuz::media
