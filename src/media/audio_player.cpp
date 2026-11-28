#include "media/audio_player.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

// GUIDy WASAPI musza byc zdefiniowane w tej jednostce — libuuid w w64devkit
// ich nie dostarcza.
#define INITGUID
#include <windows.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <audioclient.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
}

#include "common/debug_log.h"

namespace kobuz::media {
namespace {

constexpr int kSampleRate = 48000;
constexpr int kChannels = 2;
constexpr std::chrono::milliseconds kPumpTick{10};
constexpr std::size_t kMaxQueuedFrames = 80;
constexpr std::uint32_t kMaxQueuedSpan = 9600;  // 200 ms przy 48 kHz
constexpr int kInitialPrerollMs = 80;
constexpr int kMinPrerollMs = 60;
constexpr int kMaxPrerollMs = 80;
constexpr int kPrerollStepMs = 5;

struct EncodedFrame {
    std::uint32_t timestamp = 0;
    std::vector<std::uint8_t> opus;
};

std::string hr_error(const char* what, HRESULT hr) {
    char buffer[80]{};
    std::snprintf(buffer, sizeof(buffer), "%s hr=0x%08lx", what,
                  static_cast<unsigned long>(hr));
    return buffer;
}

}  // namespace

struct AudioPlayer::Impl {
    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* device = nullptr;
    IAudioClient* client = nullptr;
    IAudioRenderClient* render_client = nullptr;
    UINT32 buffer_frames = 0;
    WORD device_bits = 0;
    WORD device_channels = 0;
    WORD device_tag = 0;
    UINT16 device_block_align = 0;
    HANDLE mmcss_task = nullptr;

    const AVCodec* codec = nullptr;
    AVCodecContext* decoder = nullptr;
    AVPacket* packet = nullptr;
    AVFrame* frame = nullptr;

    std::mutex mutex;
    std::condition_variable cv;
    bool running = false;
    bool com_ready = false;
    std::thread thread;
    std::deque<EncodedFrame> encoded;
    std::deque<float> pcm;  // interleaved, 2 kanalow

    bool have_anchor = false;
    std::uint32_t base_timestamp = 0;
    std::chrono::steady_clock::time_point anchor_time{};
    int jitter_target_ms = 45;
    int late_burst = 0;

    bool started = false;
    int preroll_ms = kInitialPrerollMs;
    std::chrono::steady_clock::time_point stable_since{};
    std::chrono::steady_clock::time_point last_underrun{};
    AudioStats stats;

    std::chrono::steady_clock::time_point deadline(std::uint32_t timestamp) const {
        const auto samples = static_cast<std::int32_t>(timestamp - base_timestamp);
        return anchor_time + std::chrono::milliseconds(jitter_target_ms) +
               std::chrono::microseconds(samples * 1000000LL / kSampleRate);
    }

    bool init_wasapi(std::string& error) {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
            error = hr_error("CoInitializeEx", hr);
            return false;
        }
        com_ready = SUCCEEDED(hr);
        hr = CoCreateInstance(CLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL,
                              IID_IMMDeviceEnumerator,
                              reinterpret_cast<void**>(&enumerator));
        if (FAILED(hr)) { error = hr_error("CoCreateInstance(MMDeviceEnumerator)", hr); return false; }
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
        if (FAILED(hr)) { error = hr_error("GetDefaultAudioEndpoint", hr); return false; }
        hr = device->Activate(IID_IAudioClient, CLSCTX_ALL, nullptr,
                              reinterpret_cast<void**>(&client));
        if (FAILED(hr)) { error = hr_error("Activate(IAudioClient)", hr); return false; }
        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        format.nChannels = kChannels;
        format.nSamplesPerSec = kSampleRate;
        format.nAvgBytesPerSec = kSampleRate * kChannels * sizeof(float);
        format.nBlockAlign = kChannels * sizeof(float);
        format.wBitsPerSample = 32;
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                200000,  // 20 ms bufor urzadzenia
                                0, &format, nullptr);
        if (FAILED(hr)) { error = hr_error("IAudioClient::Initialize", hr); return false; }
        hr = client->GetBufferSize(&buffer_frames);
        if (FAILED(hr)) { error = hr_error("GetBufferSize", hr); return false; }
        WAVEFORMATEX* mix = nullptr;
        hr = client->GetMixFormat(&mix);
        if (SUCCEEDED(hr) && mix) {
            device_bits = mix->wBitsPerSample;
            device_channels = mix->nChannels;
            device_tag = mix->wFormatTag;
            device_block_align = mix->nBlockAlign;
            KLOG("audio", "WASAPI mix: tag=" << device_tag << " bits=" << device_bits
                 << " channels=" << device_channels << " blockAlign=" << device_block_align);
            CoTaskMemFree(mix);
        }
        hr = client->GetService(IID_IAudioRenderClient,
                                reinterpret_cast<void**>(&render_client));
        if (FAILED(hr)) { error = hr_error("GetService(IAudioRenderClient)", hr); return false; }
        return true;
    }

    bool init_opus(std::string& error) {
        codec = avcodec_find_decoder(AV_CODEC_ID_OPUS);
        if (!codec) { error = "Brak dekodera Opus w lokalnym FFmpeg"; return false; }
        decoder = avcodec_alloc_context3(codec);
        packet = av_packet_alloc();
        frame = av_frame_alloc();
        if (!decoder || !packet || !frame) { error = "Alokacja FFmpeg nie udala sie"; return false; }
        decoder->sample_rate = kSampleRate;
        av_channel_layout_default(&decoder->ch_layout, kChannels);
        const int result = avcodec_open2(decoder, codec, nullptr);
        if (result < 0) {
            char message[AV_ERROR_MAX_STRING_SIZE]{};
            av_strerror(result, message, sizeof(message));
            error = std::string("avcodec_open2(Opus): ") + message;
            return false;
        }
        return true;
    }

    void decode(const EncodedFrame& encoded_frame) {
        if (av_new_packet(packet, static_cast<int>(encoded_frame.opus.size())) < 0) return;
        std::memcpy(packet->data, encoded_frame.opus.data(), encoded_frame.opus.size());
        int result = avcodec_send_packet(decoder, packet);
        av_packet_unref(packet);
        if (result < 0) { ++stats.decode_errors; return; }
        while ((result = avcodec_receive_frame(decoder, frame)) == 0) {
            const int samples = frame->nb_samples;
            if (frame->format != AV_SAMPLE_FMT_FLTP || frame->ch_layout.nb_channels != kChannels ||
                !frame->data[0] || !frame->data[1]) {
                av_frame_unref(frame);
                continue;
            }
            const auto* left = reinterpret_cast<const float*>(frame->data[0]);
            const auto* right = reinterpret_cast<const float*>(frame->data[1]);
            for (int i = 0; i < samples; ++i) {
                pcm.push_back(left[i]);
                pcm.push_back(right[i]);
            }
            ++stats.frames_decoded;
            av_frame_unref(frame);
            // Bounded PCM ring (max ~200 ms) — przy dłuższym zatorze
            // odrzucamy najstarsze próbki zamiast rosnąć bez końca.
            constexpr std::size_t kMaxPcmFloats = 48000 * 2 * 200 / 1000;
            if (pcm.size() > kMaxPcmFloats) {
                pcm.erase(pcm.begin(),
                          pcm.begin() + static_cast<std::ptrdiff_t>(pcm.size() - kMaxPcmFloats));
                stats.frames_dropped += 1;
            }
        }
        if (result != AVERROR(EAGAIN) && result != AVERROR_EOF) ++stats.decode_errors;
    }

    void render() {
        if (!client || !render_client) return;
        ++stats.render_calls;
        if (stats.render_calls <= 5 || stats.render_calls % 500 == 0) {
            KLOG("audio", "render#" << stats.render_calls << " pcm=" << pcm.size()
                 << " started=" << started << " buf=" << buffer_frames
                 << " bits=" << device_bits << " ch=" << device_channels
                 << " align=" << device_block_align);
        }
        UINT32 padding = 0;
        if (FAILED(client->GetCurrentPadding(&padding))) return;
        const auto now = std::chrono::steady_clock::now();
        if (started && padding == 0) {
            // Nie wolno robic Stop()+Reset() — zamienilo by krotki brak
            // pakietow na klikniecie i pelny pre-roll od zera.
            if (now - last_underrun > std::chrono::seconds(2)) {
                preroll_ms = std::min(kMaxPrerollMs, preroll_ms + kPrerollStepMs);
                ++stats.underruns;
                last_underrun = now;
                stable_since = now;
                KLOG("audio", "WASAPI underrun — pre-roll " << preroll_ms << " ms");
            }
        }
        const std::size_t pending_frames = pcm.size() / kChannels;
        const std::size_t target_frames = static_cast<std::size_t>(preroll_ms) * kSampleRate / 1000;
        if (!started && pending_frames < target_frames) return;
        if (padding >= buffer_frames) return;
        const UINT32 available = buffer_frames - padding;
        const UINT32 write = static_cast<UINT32>(std::min<std::size_t>(available, pending_frames));
        if (write == 0) return;
        BYTE* data = nullptr;
        if (FAILED(render_client->GetBuffer(write, &data))) return;
        const std::size_t floats = std::min<std::size_t>(
            static_cast<std::size_t>(write) * kChannels, pcm.size());
        if (write == 0 || data == nullptr || floats == 0) return;
        if (stats.render_calls <= 3 || stats.render_calls % 1000 == 0) {
            KLOG("audio", "render write=" << write << " floats=" << floats
                 << " pcm=" << pcm.size() << " padding=" << padding
                 << " bufFrames=" << buffer_frames << " data=" << data);
        }
        if (device_bits == 32 && device_channels == kChannels &&
            device_block_align == kChannels * sizeof(float)) {
            auto* out_f = reinterpret_cast<float*>(data);
            for (std::size_t i = 0; i < floats; ++i) out_f[i] = pcm[i];
        } else if (device_bits == 16 && device_channels == kChannels &&
                   device_block_align == kChannels * sizeof(std::int16_t)) {
            auto* out = reinterpret_cast<std::int16_t*>(data);
            for (std::size_t i = 0; i < floats; ++i) {
                const float v = std::clamp(pcm[i], -1.0f, 1.0f);
                out[i] = static_cast<std::int16_t>(v < 0 ? v * 32768.0f : v * 32767.0f);
            }
        } else {
            // Nieznany format — nie ryzykujemy przepełnienia bufora.
            return;
        }
        pcm.erase(pcm.begin(), pcm.begin() + static_cast<std::ptrdiff_t>(floats));
        render_client->ReleaseBuffer(static_cast<UINT32>(floats / kChannels), 0);
        if (!started) {
            if (FAILED(client->Start())) return;
            started = true;
            stable_since = now;
            KLOG("audio", "WASAPI start — pre-roll " << preroll_ms << " ms");
        } else if (preroll_ms > kMinPrerollMs &&
                   now - stable_since > std::chrono::seconds(20)) {
            preroll_ms -= kPrerollStepMs;
            stable_since = now;
            KLOG("audio", "WASAPI stabilny — pre-roll " << preroll_ms << " ms");
        }
        stats.preroll_ms = preroll_ms;
    }

    void loop() {
        // IAudioClient zostal utworzony w MTA (init_wasapi). Watek audio
        // musi do tego samego apartmentu nalezyec, inaczej wywolania COM
        // moga zwrocic RPC_E_WRONG_THREAD.
        HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool joined_mta = SUCCEEDED(com);  // S_OK i S_FALSE wymagają CoUninitialize
        DWORD task_index = 0;
        mmcss_task = AvSetMmThreadCharacteristicsW(L"Audio", &task_index);
        while (true) {
            std::vector<EncodedFrame> due;
            {
                std::unique_lock<std::mutex> lock(mutex);
                cv.wait_for(lock, kPumpTick, [&] { return !running || !encoded.empty(); });
                if (!running) break;
                // Brak deadline'ów: pakiety przychodza w tmpie ~200/s, dekodujemy
                // je na biezaco. Bufor czasowy jest po stronie PCM (WASAPI),
                // dokladnie jak w dzialajacym kliencie C11 (kn_audio).
                while (!encoded.empty()) {
                    due.push_back(std::move(encoded.front()));
                    encoded.pop_front();
                    if (due.size() >= 64) break;
                }
            }
            for (const auto& item : due) decode(item);
            render();
        }
        if (mmcss_task) {
            AvRevertMmThreadCharacteristics(mmcss_task);
            mmcss_task = nullptr;
        }
        if (joined_mta) CoUninitialize();
    }
};

AudioPlayer::AudioPlayer() : impl_(std::make_unique<Impl>()) {}

AudioPlayer::~AudioPlayer() { close(); }

bool AudioPlayer::open(std::string& error) {
    if (!impl_->init_opus(error)) return false;
    if (!impl_->init_wasapi(error)) return false;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->running = true;
    }
    impl_->thread = std::thread([this] { impl_->loop(); });
    KLOG("audio", "Odtwarzacz gotowy: " << impl_->buffer_frames << " ramek WASAPI");
    return true;
}

void AudioPlayer::submit(std::uint32_t rtp_timestamp, std::vector<std::uint8_t> opus) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->running) return;
    ++impl_->stats.frames_received;
    const auto now = std::chrono::steady_clock::now();
    if (!impl_->have_anchor) {
        impl_->have_anchor = true;
        impl_->base_timestamp = rtp_timestamp;
        impl_->anchor_time = now;
    }
    if (impl_->stats.frames_received <= 5 || impl_->stats.frames_received % 2000 == 0) {
        KLOG("audio", "submit #" << impl_->stats.frames_received << " ts=" << rtp_timestamp
             << " deadline_us=" << impl_->deadline(rtp_timestamp).time_since_epoch().count()
             << " now_us=" << now.time_since_epoch().count()
             << " jitter=" << impl_->jitter_target_ms
             << " base=" << impl_->base_timestamp);
    }
    impl_->stats.jitter_target_ms = impl_->jitter_target_ms;
    const auto position = std::upper_bound(impl_->encoded.begin(), impl_->encoded.end(),
                                           rtp_timestamp,
                                           [&](std::uint32_t value, const EncodedFrame& item) {
                                               return static_cast<std::int32_t>(value - item.timestamp) < 0;
                                           });
    impl_->encoded.insert(position, EncodedFrame{rtp_timestamp, std::move(opus)});
    while (impl_->encoded.size() > 512) {
        impl_->encoded.pop_front();
        ++impl_->stats.frames_dropped;
    }
    impl_->cv.notify_one();
}

void AudioPlayer::close() {
    if (!impl_->thread.joinable()) {
        // Nawet gdy watek nie wystartowal, zasoby COM moga juz istniec.
    } else {
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            impl_->running = false;
        }
        impl_->cv.notify_all();
        impl_->thread.join();
    }
    if (impl_->render_client) { impl_->render_client->Release(); impl_->render_client = nullptr; }
    if (impl_->client) { impl_->client->Stop(); impl_->client->Release(); impl_->client = nullptr; }
    if (impl_->device) { impl_->device->Release(); impl_->device = nullptr; }
    if (impl_->enumerator) { impl_->enumerator->Release(); impl_->enumerator = nullptr; }
    if (impl_->frame) { av_frame_free(&impl_->frame); }
    if (impl_->packet) { av_packet_free(&impl_->packet); }
    if (impl_->decoder) { avcodec_free_context(&impl_->decoder); }
    if (impl_->com_ready) { CoUninitialize(); impl_->com_ready = false; }
}

AudioStats AudioPlayer::stats() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    AudioStats result = impl_->stats;
    result.jitter_target_ms = impl_->jitter_target_ms;
    result.preroll_ms = impl_->preroll_ms;
    return result;
}

}  // namespace kobuz::media
