// kobuz_render_bench — uczciwy pomiar ścieżki dekod + prezentacja na N3350.
//
// Ten sam prawdziwy strumień H.264 (598 AU z przechwytu GFN) jest podawany
// w tempie 60 fps do trzech backendów:
//   sw      — dekod CPU + swscale + UpdateSubresource (punkt odniesienia)
//   d3d11va — dekod GPU, tekstura dekodera jako SRV, quad (zero-copy)
//   dxva2   — dekod GPU, StretchRect na backbuffer D3D9Ex (zero-copy)
//
// Mierzymy CPU wątku (GetThreadTimes), CPU procesu (GetProcessTimes), czasy
// klatek i liczbę spóźnień. Nie zgadujemy który backend jest szybszy.
//
// Użycie:
//   kobuz_render_bench --backend sw|d3d11va|dxva2 --input PLIK.264 --seconds 30

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d3d9.h>
#include <dxva2api.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/hwcontext_dxva2.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

namespace {

struct Options {
    std::string backend = "sw";
    std::string input = "captures/auto_kobuz_fixed2/kobuz.264";
    int seconds = 30;
    int width = 1280;
    int height = 720;
    double fps = 60.0;
    int core = -1;  // -1 = oba rdzenie
    bool solid = false;       // --solid: czyści ekran na czerwono bez tekstury/SRV
    bool solid_quad = false;  // --solid-quad: czyść czarno, rysuj zielony quad bez SRV
};

Options parse(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string{}; };
        if (a == "--backend") o.backend = next();
        else if (a == "--input") o.input = next();
        else if (a == "--seconds") o.seconds = std::stoi(next());
        else if (a == "--width") o.width = std::stoi(next());
        else if (a == "--height") o.height = std::stoi(next());
        else if (a == "--fps") o.fps = std::stod(next());
        else if (a == "--core") o.core = std::stoi(next());
        else if (a == "--solid") o.solid = true;
        else if (a == "--solid-quad") o.solid_quad = true;
    }
    return o;
}

// ---------- pomocnicze: plik AU ----------
struct AuFile {
    std::vector<std::vector<unsigned char>> frames;  // kompletne klatki z parsera H.264
};

// Parsujemy plik JEDNOKROTNIE na starcie. Dzięki temu każdy tick benchmarku
// podaje jedną pełną klatkę — nie pojedynczy NAL, co dawało fałszywy fps.
AuFile load_aus(const std::string& path) {
    AuFile out;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return out;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0) { fclose(f); return out; }
    std::vector<unsigned char> bytes(static_cast<std::size_t>(size));
    if (fread(bytes.data(), 1, bytes.size(), f) != bytes.size()) {
        fclose(f);
        return out;
    }
    fclose(f);

    AVCodecParserContext* parser = av_parser_init(AV_CODEC_ID_H264);
    AVCodecContext* ctx = avcodec_alloc_context3(avcodec_find_decoder(AV_CODEC_ID_H264));
    if (!parser || !ctx) return out;
    std::size_t pos = 0;
    while (pos < bytes.size()) {
        std::uint8_t* packet = nullptr;
        int packet_size = 0;
        const int used = av_parser_parse2(parser, ctx, &packet, &packet_size,
                                          bytes.data() + pos, static_cast<int>(bytes.size() - pos),
                                          AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
        if (used <= 0) break;
        pos += static_cast<std::size_t>(used);
        if (packet_size > 0 && packet) {
            out.frames.emplace_back(packet, packet + packet_size);
        }
    }
    av_parser_close(parser);
    avcodec_free_context(&ctx);
    return out;
}

// ---------- pomiar ----------
struct CpuSample {
    FILETIME kernel{};
    FILETIME user{};
};
std::uint64_t ft(const FILETIME& t) {
    return (static_cast<std::uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime;
}
double cpu_ms(const CpuSample& a, const CpuSample& b) {
    return static_cast<double>(ft(b.kernel) + ft(b.user) - ft(a.kernel) - ft(a.user)) / 10000.0;
}
CpuSample thread_cpu() {
    CpuSample s;
    FILETIME create{}, exit{};
    GetThreadTimes(GetCurrentThread(), &create, &exit, &s.kernel, &s.user);
    return s;
}
CpuSample process_cpu() {
    CpuSample s;
    FILETIME create{}, exit{};
    GetProcessTimes(GetCurrentProcess(), &create, &exit, &s.kernel, &s.user);
    return s;
}
std::int64_t qpc() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
double qpc_ms(std::int64_t a, std::int64_t b, std::int64_t freq) {
    return static_cast<double>(b - a) * 1000.0 / static_cast<double>(freq);
}

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000004
#endif

// Sleep(13) na Windows ma ziarno ~15,6 ms — stąd zamiast 60 fps wychodziło
// ~37. Timer wysokiej rozdzielczości (Win10 1803+) trzyma ~0,5 ms.
class Pacer {
public:
    explicit Pacer(double hz) : interval_(1000.0 / hz) {
        QueryPerformanceFrequency(&freq_);
        timer_ = CreateWaitableTimerExA(nullptr, nullptr,
                                        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                        TIMER_ALL_ACCESS);
        if (!timer_) timer_ = CreateWaitableTimerA(nullptr, FALSE, nullptr);
        next_ = qpc();
    }
    ~Pacer() { if (timer_) CloseHandle(timer_); }
    void wait(std::int64_t frame_start) {
        // Absolutny harmonogram — bez dryfu między klatkami.
        next_ += static_cast<std::int64_t>(interval_ * freq_.QuadPart / 1000.0);
        const double remain = static_cast<double>(next_ - frame_start) * 1000.0 /
                              static_cast<double>(freq_.QuadPart);
        if (remain > 0.5) {
            LARGE_INTEGER due;
            due.QuadPart = -static_cast<LONGLONG>(remain * 10000.0);
            if (timer_) {
                SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE);
                WaitForSingleObject(timer_, INFINITE);
            } else {
                Sleep(static_cast<DWORD>(remain));
            }
        }
        if (next_ > frame_start + static_cast<std::int64_t>(interval_ * freq_.QuadPart / 1000.0)) {
            // dogonienie po spóźnieniu: nie kumulujemy zaległości
            next_ = frame_start + static_cast<std::int64_t>(interval_ * freq_.QuadPart / 1000.0);
        }
    }
private:
    double interval_;
    LARGE_INTEGER freq_{};
    HANDLE timer_ = nullptr;
    std::int64_t next_ = 0;
};

struct Stats {
    std::vector<double> cpu, wall, process;
    int frames = 0;
    int late = 0;
    static double pct(const std::vector<double>& v, double p) {
        if (v.empty()) return 0;
        auto copy = v;
        std::sort(copy.begin(), copy.end());
        const std::size_t idx = std::min<std::size_t>(copy.size() - 1,
            static_cast<std::size_t>(std::ceil(p / 100.0 * copy.size())) - 1);
        return copy[idx];
    }
    static double avg(const std::vector<double>& v) {
        return v.empty() ? 0 : std::accumulate(v.begin(), v.end(), 0.0) / v.size();
    }
    void report(const char* name, double seconds) {
        std::printf("\n=== %s ===\n", name);
        std::printf("klatki            : %d (spóźnione %d)\n", frames, late);
        std::printf("cpu wątek  avg/p95/p99 : %.3f / %.3f / %.3f ms\n",
                    avg(cpu), pct(cpu, 95), pct(cpu, 99));
        std::printf("cpu proces avg         : %.3f ms/klatkę (%.1f%% jednego rdzenia)\n",
                    avg(process), avg(process) / (1000.0 / 60.0) * 100.0);
        std::printf("czas klatki avg/p95    : %.3f / %.3f ms\n", avg(wall), pct(wall, 95));
        std::printf("uzyskany fps           : %.1f\n", frames / seconds);
    }
};

static bool g_solid = false;      // --solid: czerwony ekran zamiast tekstury
static bool g_solid_quad = false; // --solid-quad: zielony quad bez tekstury

// ---------- okno ----------
// Borderless fullscreen na głównym monitorze — dokładnie tryb produkcyjny
// z N3350Now/docs/30-minute-playbook.md (WS_POPUP, NIE topmost). Okno z
// ramką mierzy inaczej vsync i koszt prezentacji.
HWND make_window(HINSTANCE instance, const char* title) {
    const char* cls = "KobuzBenchFullscreen";
    WNDCLASSA wc{};
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = instance;
    wc.lpszClassName = cls;
    RegisterClassA(&wc);
    const int w = GetSystemMetrics(SM_CXSCREEN);
    const int h = GetSystemMetrics(SM_CYSCREEN);
    HWND hw = CreateWindowA(cls, title, WS_POPUP,
                            0, 0, w, h, nullptr, nullptr, instance, nullptr);
    ShowWindow(hw, SW_SHOW);
    SetForegroundWindow(hw);
    UpdateWindow(hw);
    return hw;
}

// ---------- shader D3D11 (NV12 lub BGRA -> RGB) ----------
struct Quad11 {
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11PixelShader* ps_planes = nullptr;
    ID3D11PixelShader* ps_green = nullptr;
    ID3D11InputLayout* layout = nullptr;
    ID3D11SamplerState* sampler = nullptr;

    bool create(ID3D11Device* dev, bool bgra_shader = false) {
        // Jawny bufor wierzchołków zamiast SV_VERTEXID — ten sterownik nie
        // rysuje quada generowanego z SV_VERTEXID bez VB.
        const char* vs_src =
            "struct I { float4 p : POSITION; float2 uv : TEXCOORD; };\n"
            "struct O { float4 p : SV_POSITION; float2 uv : TEXCOORD; };\n"
            "O main(I i) { O o; o.p = i.p; o.uv = i.uv; return o; }\n";
        const char* nv12_ps =
            "Texture2D t : register(t0); SamplerState s : register(s0);\n"
            "struct I { float4 p : SV_POSITION; float2 uv : TEXCOORD; };\n"
            "float4 main(I i) : SV_TARGET { float4 c = t.Sample(s, i.uv);\n"
            " float y = c.r - 0.0625; float2 uv = c.gb - 0.5;\n"
            " return float4(y + 1.5748 * uv.y, y - 0.1873 * uv.x - 0.4681 * uv.y,\n"
            "               y + 1.8556 * uv.x, 1); }\n";
        const char* bgra_ps =
            "Texture2D t : register(t0); SamplerState s : register(s0);\n"
            "struct I { float4 p : SV_POSITION; float2 uv : TEXCOORD; };\n"
            "float4 main(I i) : SV_TARGET { return t.Sample(s, i.uv); }\n";
        // D3D11VA: dwa osobne SRV-y (R8 luma + R8G8 chroma) — jedyny
        // format zaakceptowany przez ten sterownik dla NV12.
        const char* planes_ps =
            "Texture2D ty : register(t0); Texture2D tuv : register(t1);\n"
            "SamplerState s : register(s0);\n"
            "struct I { float4 p : SV_POSITION; float2 uv : TEXCOORD; };\n"
            "float4 main(I i) : SV_TARGET {\n"
            " float y = ty.Sample(s, i.uv).r - 0.0625;\n"
            " float2 c = tuv.Sample(s, i.uv).rg - 0.5;\n"
            " return float4(y + 1.5748*c.y, y - 0.1873*c.x - 0.4681*c.y,\n"
            "               y + 1.8556*c.x, 1); }\n";
        ID3DBlob* blob = nullptr;
        ID3DBlob* err = nullptr;
        if (FAILED(D3DCompile(vs_src, std::strlen(vs_src), nullptr, nullptr, nullptr,
                              "main", "vs_4_0", 0, 0, &blob, &err))) return false;
        if (FAILED(dev->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(),
                                           nullptr, &vs))) {
            if (err) { std::printf("VS: %s\n", static_cast<const char*>(err->GetBufferPointer())); err->Release(); }
            blob->Release(); return false;
        }
        D3D11_INPUT_ELEMENT_DESC ie[2] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        const HRESULT hil = dev->CreateInputLayout(ie, 2, blob->GetBufferPointer(),
                                                   blob->GetBufferSize(), &layout);
        if (FAILED(hil)) { std::printf("CreateInputLayout: 0x%08lx\n", hil); blob->Release(); return false; }
        blob->Release();
        const char* ps_src = bgra_shader ? bgra_ps : nv12_ps;
        if (FAILED(D3DCompile(ps_src, std::strlen(ps_src), nullptr, nullptr, nullptr,
                              "main", "ps_4_0", 0, 0, &blob, &err))) return false;
        if (FAILED(dev->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(),
                                          nullptr, &ps))) {
            if (err) { std::printf("PS: %s\n", static_cast<const char*>(err->GetBufferPointer())); err->Release(); }
            blob->Release(); return false;
        }
        blob->Release();
        if (FAILED(D3DCompile(planes_ps, std::strlen(planes_ps), nullptr, nullptr, nullptr,
                              "main", "ps_4_0", 0, 0, &blob, &err))) {
            if (err) { std::printf("PLANES PS: %s\n", static_cast<const char*>(err->GetBufferPointer())); err->Release(); }
            return false;
        }
        if (FAILED(dev->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(),
                                          nullptr, &ps_planes))) { blob->Release(); return false; }
        blob->Release();
        const char* green_ps =
            "struct I { float4 p : SV_POSITION; float2 uv : TEXCOORD; };\n"
            "float4 main(I i) : SV_TARGET { return float4(0,1,0,1); }\n";
        if (FAILED(D3DCompile(green_ps, std::strlen(green_ps), nullptr, nullptr, nullptr,
                              "main", "ps_4_0", 0, 0, &blob, &err))) return false;
        if (FAILED(dev->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(),
                                          nullptr, &ps_green))) { blob->Release(); return false; }
        blob->Release();
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        dev->CreateSamplerState(&sd, &sampler);
        return true;
    }
    ~Quad11() {
        if (sampler) sampler->Release();
        if (layout) layout->Release();
        if (ps_green) ps_green->Release();
        if (ps_planes) ps_planes->Release();
        if (ps) ps->Release();
        if (vs) vs->Release();
    }
};

// ---------- decoder ----------
// get_format jest callbackiem C bez user-data — wybór formatu musi być globalny.
static AVPixelFormat g_wanted_hw_format = AV_PIX_FMT_NONE;

struct Decoder {
    const AVCodec* codec = nullptr;
    AVCodecContext* ctx = nullptr;
    AVFrame* frame = nullptr;
    AVPacket* packet = nullptr;
    AVCodecParserContext* parser = nullptr;
    AVBufferRef* hw = nullptr;
    AVPixelFormat hw_format = AV_PIX_FMT_NONE;

    bool open(const Options& opt, std::string& error) {
        codec = avcodec_find_decoder(AV_CODEC_ID_H264);
        ctx = avcodec_alloc_context3(codec);
        frame = av_frame_alloc();
        packet = av_packet_alloc();
        parser = av_parser_init(AV_CODEC_ID_H264);
        if (!codec || !ctx || !frame || !packet || !parser) { error = "alloc"; return false; }
        ctx->thread_count = (opt.backend == "sw") ? 2 : 1;
        if (opt.backend == "sw") {
            hw_format = AV_PIX_FMT_YUV420P;
        } else {
            const AVHWDeviceType type = opt.backend == "dxva2"
                ? AV_HWDEVICE_TYPE_DXVA2 : AV_HWDEVICE_TYPE_D3D11VA;
            hw_format = type == AV_HWDEVICE_TYPE_DXVA2
                ? AV_PIX_FMT_DXVA2_VLD : AV_PIX_FMT_D3D11;
            g_wanted_hw_format = hw_format;
            ctx->get_format = [](AVCodecContext*, const AVPixelFormat* fmt) -> AVPixelFormat {
                for (const AVPixelFormat* f = fmt; *f != AV_PIX_FMT_NONE; ++f) {
                    if (*f == g_wanted_hw_format) return *f;
                }
                return AV_PIX_FMT_NONE;
            };
            int r = av_hwdevice_ctx_create(&hw, type, nullptr, nullptr, 0);
            if (r < 0) { char b[256]{}; av_strerror(r, b, sizeof(b)); error = std::string("hwdevice: ") + b; return false; }
            ctx->hw_device_ctx = av_buffer_ref(hw);
        }
        int r = avcodec_open2(ctx, codec, nullptr);
        if (r < 0) { char b[256]{}; av_strerror(r, b, sizeof(b)); error = std::string("open2: ") + b; return false; }
        return true;
    }
    ~Decoder() {
        if (hw) av_buffer_unref(&hw);
        if (ctx) { av_buffer_unref(&ctx->hw_device_ctx); avcodec_free_context(&ctx); }
        if (frame) av_frame_free(&frame);
        if (packet) av_packet_free(&packet);
        if (parser) av_parser_close(parser);
    }
};

// ---------- prezentacja D3D11 ----------
struct Present11 {
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    IDXGISwapChain* swap = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11Texture2D* upload = nullptr;
    ID3D11ShaderResourceView* upload_srv = nullptr;
    ID3D11Texture2D* nv12_copy = nullptr;
    ID3D11ShaderResourceView* nv12_srv = nullptr;
    ID3D11Buffer* vb = nullptr;
    UINT nv12_w = 0, nv12_h = 0;

    // Kopia GPU->GPU z tekstury dekodera do własnej tekstury z SRV.
    // Sterownik N3350 odmawia SRV bezpośrednio z tekstury D3D11VA
    // (E_INVALIDARG), więc omijamy tylko to ograniczenie — bez RAM.
    ID3D11ShaderResourceView* copy_nv12(ID3D11Texture2D* src, UINT slice, UINT mips) {
        D3D11_TEXTURE2D_DESC td{};
        src->GetDesc(&td);
        if (!nv12_copy || nv12_w != td.Width || nv12_h != td.Height) {
            if (nv12_srv) { nv12_srv->Release(); nv12_srv = nullptr; }
            if (nv12_copy) { nv12_copy->Release(); nv12_copy = nullptr; }
            D3D11_TEXTURE2D_DESC nd{};
            nd.Width = td.Width; nd.Height = td.Height;
            nd.Format = DXGI_FORMAT_NV12;
            nd.MipLevels = 1; nd.ArraySize = 1;
            nd.SampleDesc.Count = 1;
            nd.Usage = D3D11_USAGE_DEFAULT;
            nd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            const HRESULT ht = dev->CreateTexture2D(&nd, nullptr, &nv12_copy);
            if (FAILED(ht)) { std::printf("nv12 CreateTexture2D: 0x%08lx\n", ht); return nullptr; }
            const HRESULT hs = dev->CreateShaderResourceView(nv12_copy, nullptr, &nv12_srv);
            if (FAILED(hs)) std::printf("nv12 CreateSRV: 0x%08lx\n", hs);
            nv12_w = td.Width; nv12_h = td.Height;
        }
        ctx->CopySubresourceRegion(nv12_copy, 0, 0, 0, 0, src,
                                   D3D11CalcSubresource(0, slice, mips), nullptr);
        return nv12_srv;
    }
    UINT screen_w = 1920, screen_h = 1080;
    UINT video_w = 1280, video_h = 720;
    Quad11 quad;
    SwsContext* sws = nullptr;

    bool init(ID3D11Device* d, ID3D11DeviceContext* c, IDXGISwapChain* s, bool software) {
        dev = d; ctx = c; swap = s;
        screen_w = static_cast<UINT>(GetSystemMetrics(SM_CXSCREEN));
        screen_h = static_cast<UINT>(GetSystemMetrics(SM_CYSCREEN));
        if (!quad.create(dev, software)) return false;
        struct V { float x, y, z, w, u, v; };
        const V verts[3] = {
            {-1, -1, 0, 1, 0,  1},
            { 3, -1, 0, 1, 2,  1},
            {-1,  3, 0, 1, 0, -1},
        };
        D3D11_BUFFER_DESC bdesc{};
        bdesc.ByteWidth = sizeof(verts);
        bdesc.Usage = D3D11_USAGE_DEFAULT;
        bdesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA vbdata{};
        vbdata.pSysMem = verts;
        const HRESULT hvb = dev->CreateBuffer(&bdesc, &vbdata, &vb);
        if (FAILED(hvb)) { std::printf("CreateBuffer VB: 0x%08lx\n", hvb); return false; }
        ID3D11Texture2D* back = nullptr;
        const HRESULT hb = swap->GetBuffer(0, IID_PPV_ARGS(&back));
        if (FAILED(hb)) { std::printf("GetBuffer: 0x%08lx\n", hb); return false; }
        const HRESULT hr = dev->CreateRenderTargetView(back, nullptr, &rtv);
        if (FAILED(hr)) { std::printf("CreateRTV: 0x%08lx\n", hr); back->Release(); return false; }
        back->Release();
        if (software) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = 1280; td.Height = 720; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            td.MipLevels = 1; td.ArraySize = 1;
            td.SampleDesc.Count = 1; td.SampleDesc.Quality = 0;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            const HRESULT ht = dev->CreateTexture2D(&td, nullptr, &upload);
            if (FAILED(ht)) { std::printf("CreateTexture2D: 0x%08lx\n", ht); return false; }
            dev->CreateShaderResourceView(upload, nullptr, &upload_srv);
        }
        return true;
    }
    void draw(ID3D11ShaderResourceView* srv, int frame_w = 0, int frame_h = 0) {
        if (frame_w > 0 && frame_h > 0) { video_w = frame_w; video_h = frame_h; }
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        // Black letterbox: czyścimy cały ekran, a potem rysujemy w dopasowanym
        // prostokącie. Nigdy nie przycinamy obrazu — tylko dodajemy paski.
        const float black[4] = {1, 0, 0, 1};
        const float clear[4] = {0, 0, 0, 1};
        ctx->ClearRenderTargetView(rtv, g_solid ? black : clear);
        const float sx = static_cast<float>(screen_w) / video_w;
        const float sy = static_cast<float>(screen_h) / video_h;
        const float scale = std::min(sx, sy);
        const float dw = video_w * scale;
        const float dh = video_h * scale;
        D3D11_VIEWPORT vp{(screen_w - dw) / 2, (screen_h - dh) / 2, dw, dh, 0, 1};
        ctx->RSSetViewports(1, &vp);
        ctx->IASetInputLayout(quad.layout);
        const UINT stride = 24, offset = 0;
        ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(quad.vs, nullptr, 0);
        ctx->PSSetShader(g_solid_quad ? quad.ps_green : quad.ps, nullptr, 0);
        ctx->PSSetSamplers(0, 1, &quad.sampler);
        ctx->PSSetShaderResources(0, 1, &srv);
        ctx->Draw(3, 0);
        // Present(0,0) nie czeka na vsync — tempo wyznacza Sleep w pętli.
        swap->Present(0, 0);
    }
    void draw_planes(ID3D11ShaderResourceView* luma, ID3D11ShaderResourceView* chroma,
                     int frame_w, int frame_h) {
        if (frame_w > 0 && frame_h > 0) { video_w = frame_w; video_h = frame_h; }
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        const float black[4] = {1, 0, 0, 1};
        const float clear[4] = {0, 0, 0, 1};
        ctx->ClearRenderTargetView(rtv, g_solid ? black : clear);
        const float sx = static_cast<float>(screen_w) / video_w;
        const float sy = static_cast<float>(screen_h) / video_h;
        const float scale = std::min(sx, sy);
        const float dw = video_w * scale;
        const float dh = video_h * scale;
        D3D11_VIEWPORT vp{(screen_w - dw) / 2, (screen_h - dh) / 2, dw, dh, 0, 1};
        ctx->RSSetViewports(1, &vp);
        ID3D11ShaderResourceView* views[2] = {luma, chroma};
        ctx->IASetInputLayout(quad.layout);
        const UINT stride = 24, offset = 0;
        ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(quad.vs, nullptr, 0);
        ctx->PSSetShader(quad.ps_planes, nullptr, 0);
        ctx->PSSetSamplers(0, 1, &quad.sampler);
        ctx->PSSetShaderResources(0, 2, views);
        ctx->Draw(3, 0);
        swap->Present(0, 0);
    }
    ~Present11() {
        if (vb) vb->Release();
        if (nv12_srv) nv12_srv->Release();
        if (nv12_copy) nv12_copy->Release();
        if (upload_srv) upload_srv->Release();
        if (upload) upload->Release();
        if (rtv) rtv->Release();
    }
};

// ---------- backend D3D11VA ----------
bool run_d3d11va(const Options& o, const AuFile& au, Stats& stats) {
    AVD3D11VADeviceContext* hwctx = nullptr;  // ustawiane po open
    Decoder dec;
    std::string error;
    if (!dec.open(o, error)) { std::printf("BLAD dekodera: %s\n", error.c_str()); return false; }
    auto* device_ctx = reinterpret_cast<AVHWDeviceContext*>(dec.hw->data);
    hwctx = reinterpret_cast<AVD3D11VADeviceContext*>(device_ctx->hwctx);
    // Bez SHADER_RESOURCE nie da się zrobić SRV z tekstury dekodera.
    hwctx->BindFlags = D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE;
    ID3D11Device* dev = hwctx->device;
    ID3D11DeviceContext* ctx = hwctx->device_context;

    DXGI_SWAP_CHAIN_DESC scd{};
    scd.BufferCount = 2;
    scd.BufferDesc.Width = static_cast<UINT>(GetSystemMetrics(SM_CXSCREEN));
    scd.BufferDesc.Height = static_cast<UINT>(GetSystemMetrics(SM_CYSCREEN));
    scd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.BufferDesc.RefreshRate.Numerator = 60; scd.BufferDesc.RefreshRate.Denominator = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.SampleDesc.Count = 1;
    scd.OutputWindow = make_window(GetModuleHandleA(nullptr), "kobuz bench: D3D11VA zero-copy (borderless fullscreen)");
    scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    IDXGISwapChain* swap = nullptr;
    IDXGIDevice* dxgi = nullptr; IDXGIAdapter* adapter = nullptr; IDXGIFactory* factory = nullptr;
    dev->QueryInterface(IID_PPV_ARGS(&dxgi));
    dxgi->GetParent(IID_PPV_ARGS(&adapter));
    adapter->GetParent(IID_PPV_ARGS(&factory));
    factory->CreateSwapChain(dev, &scd, &swap);
    factory->Release(); adapter->Release(); dxgi->Release();
    if (!swap) { std::printf("BLAD swap chain\n"); return false; }
    Present11 p;
    if (!p.init(dev, ctx, swap, false)) { std::printf("BLAD present\n"); return false; }

    const auto total_aus = au.frames.size();
    const double interval = 1000.0 / o.fps;
    Pacer pacer(o.fps);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(o.seconds);
    std::size_t index = 0;
    LARGE_INTEGER freq{}; QueryPerformanceFrequency(&freq);
    int presented = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto t0 = qpc();
        const auto c0 = thread_cpu();
        const auto pc0 = process_cpu();
        const auto& encoded = au.frames[index % total_aus];
        ++index;
        av_new_packet(dec.packet, static_cast<int>(encoded.size()));
        std::memcpy(dec.packet->data, encoded.data(), encoded.size());
        avcodec_send_packet(dec.ctx, dec.packet);
        av_packet_unref(dec.packet);
        for (;;) {
            if (avcodec_receive_frame(dec.ctx, dec.frame) != 0) break;
            if (dec.frame->format == AV_PIX_FMT_D3D11) {
                // FFmpeg: data[0] = ID3D11Texture2D*, data[1] = indeks arraya.
                auto* tex = reinterpret_cast<ID3D11Texture2D*>(dec.frame->data[0]);
                if (tex) {
                    D3D11_TEXTURE2D_DESC td{};
                    tex->GetDesc(&td);
                    const intptr_t slice = reinterpret_cast<intptr_t>(dec.frame->data[1]);
                    // Dwa plany NV12: luma R8_UNORM + chroma R8G8_UNORM.
                    ID3D11ShaderResourceView* luma = nullptr;
                    ID3D11ShaderResourceView* chroma = nullptr;
                    D3D11_SHADER_RESOURCE_VIEW_DESC ld{};
                    ld.Format = DXGI_FORMAT_R8_UNORM;
                    ld.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
                    ld.Texture2DArray.MipLevels = 1;
                    ld.Texture2DArray.FirstArraySlice = static_cast<UINT>(slice);
                    ld.Texture2DArray.ArraySize = 1;
                    D3D11_SHADER_RESOURCE_VIEW_DESC cd = ld;
                    cd.Format = DXGI_FORMAT_R8G8_UNORM;
                    const HRESULT hl = dev->CreateShaderResourceView(tex, &ld, &luma);
                    const HRESULT hc = dev->CreateShaderResourceView(tex, &cd, &chroma);
                    if (SUCCEEDED(hl) && SUCCEEDED(hc)) {
                        p.draw_planes(luma, chroma, dec.frame->width, dec.frame->height);
                        ++presented;
                    }
                    if (luma) luma->Release();
                    if (chroma) chroma->Release();
                }
            }
            av_frame_unref(dec.frame);
        }
        const auto c1 = thread_cpu();
        const auto pc1 = process_cpu();
        const auto t1 = qpc();
        stats.cpu.push_back(cpu_ms(c0, c1));
        stats.process.push_back(cpu_ms(pc0, pc1));
        const double wall = qpc_ms(t0, t1, freq.QuadPart);
        stats.wall.push_back(wall);
        if (wall > interval) ++stats.late;
        pacer.wait(t0);
    }
    stats.frames = presented;
    swap->Release();
    return true;
}

// ---------- backend SW ----------
bool run_sw(const Options& o, const AuFile& au, Stats& stats) {
    Decoder dec;
    std::string error;
    if (!dec.open(o, error)) { std::printf("BLAD dekodera: %s\n", error.c_str()); return false; }
    HWND hw = make_window(GetModuleHandleA(nullptr), "kobuz bench: software + D3D11 (borderless fullscreen)");
    (void)hw;
    // swbackend potrzebuje własnego D3D11 device - tworzymy zwykły, bez D3D11VA
    ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr;
    D3D_FEATURE_LEVEL lvl{};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                 D3D11_SDK_VERSION, &dev, &lvl, &ctx))) {
        std::printf("BLAD D3D11CreateDevice\n"); return false;
    }
    DXGI_SWAP_CHAIN_DESC scd{};
    scd.BufferCount = 2;
    scd.BufferDesc.Width = static_cast<UINT>(GetSystemMetrics(SM_CXSCREEN));
    scd.BufferDesc.Height = static_cast<UINT>(GetSystemMetrics(SM_CYSCREEN));
    scd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.SampleDesc.Count = 1; scd.OutputWindow = hw; scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    IDXGISwapChain* swap = nullptr;
    IDXGIDevice* dxgi = nullptr; IDXGIAdapter* adapter = nullptr; IDXGIFactory* factory = nullptr;
    dev->QueryInterface(IID_PPV_ARGS(&dxgi));
    dxgi->GetParent(IID_PPV_ARGS(&adapter));
    adapter->GetParent(IID_PPV_ARGS(&factory));
    factory->CreateSwapChain(dev, &scd, &swap);
    factory->Release(); adapter->Release(); dxgi->Release();
    Present11 p;
    if (!p.init(dev, ctx, swap, true)) { std::printf("BLAD present\n"); return false; }

    std::vector<unsigned char> bgra(static_cast<std::size_t>(o.width) * o.height * 4);
    SwsContext* sws = sws_getContext(o.width, o.height, AV_PIX_FMT_YUV420P,
                                     o.width, o.height, AV_PIX_FMT_BGRA,
                                     SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
    const auto total_aus = au.frames.size();
    const double interval = 1000.0 / o.fps;
    Pacer pacer(o.fps);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(o.seconds);
    std::size_t index = 0;
    LARGE_INTEGER freq{}; QueryPerformanceFrequency(&freq);
    int presented = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto t0 = qpc();
        const auto c0 = thread_cpu();
        const auto pc0 = process_cpu();
        const auto& encoded = au.frames[index % total_aus];
        ++index;
        av_new_packet(dec.packet, static_cast<int>(encoded.size()));
        std::memcpy(dec.packet->data, encoded.data(), encoded.size());
        avcodec_send_packet(dec.ctx, dec.packet);
        av_packet_unref(dec.packet);
        for (;;) {
            if (avcodec_receive_frame(dec.ctx, dec.frame) != 0) break;
            const int stride[4] = {o.width * 4, 0, 0, 0};
            uint8_t* dst[4] = {bgra.data(), nullptr, nullptr, nullptr};
            sws_scale(sws, dec.frame->data, dec.frame->linesize, 0, o.height,
                      dst, stride);
            D3D11_BOX box{0, 0, 0, static_cast<UINT>(o.width), static_cast<UINT>(o.height), 1};
            ctx->UpdateSubresource(p.upload, 0, &box, bgra.data(),
                                   static_cast<UINT>(o.width * 4), 0);
            p.draw(p.upload_srv, o.width, o.height);
            ++presented;
            av_frame_unref(dec.frame);
        }
        const auto c1 = thread_cpu();
        const auto pc1 = process_cpu();
        const auto t1 = qpc();
        stats.cpu.push_back(cpu_ms(c0, c1));
        stats.process.push_back(cpu_ms(pc0, pc1));
        const double wall = qpc_ms(t0, t1, freq.QuadPart);
        stats.wall.push_back(wall);
        if (wall > interval) ++stats.late;
        pacer.wait(t0);
    }
    stats.frames = presented;
    sws_freeContext(sws);
    swap->Release(); ctx->Release(); dev->Release();
    return true;
}

// ---------- backend DXVA2 (D3D9Ex + StretchRect, zero-copy) ----------
bool run_dxva2(const Options& o, const AuFile& au, Stats& stats) {
    Decoder dec;
    std::string error;
    if (!dec.open(o, error)) { std::printf("BLAD dekodera: %s\n", error.c_str()); return false; }
    auto* dc = reinterpret_cast<AVHWDeviceContext*>(dec.hw->data);
    auto* dx = reinterpret_cast<AVDXVA2DeviceContext*>(dc->hwctx);
    IDirect3DDevice9* dev = nullptr;
    HANDLE handle = nullptr;
    if (FAILED(dx->devmgr->OpenDeviceHandle(&handle))) { std::printf("BLAD OpenDeviceHandle\n"); return false; }
    if (FAILED(dx->devmgr->LockDevice(handle, &dev, FALSE))) { std::printf("BLAD LockDevice\n"); return false; }
    IDirect3DDevice9Ex* dev9 = nullptr;
    dev->QueryInterface(IID_PPV_ARGS(&dev9));

    HWND hw = make_window(GetModuleHandleA(nullptr), "kobuz bench: DXVA2 -> D3D9Ex zero-copy (borderless fullscreen)");
    IDirect3DSwapChain9* swap = nullptr;
    D3DPRESENT_PARAMETERS pp{};
    pp.BackBufferWidth = static_cast<UINT>(GetSystemMetrics(SM_CXSCREEN));
    pp.BackBufferHeight = static_cast<UINT>(GetSystemMetrics(SM_CYSCREEN));
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferCount = 2;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.hDeviceWindow = hw;
    pp.Windowed = TRUE;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    if (FAILED(dev->CreateAdditionalSwapChain(&pp, &swap))) {
        std::printf("BLAD CreateAdditionalSwapChain\n"); return false;
    }

    const auto total_aus = au.frames.size();
    const double interval = 1000.0 / o.fps;
    Pacer pacer(o.fps);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(o.seconds);
    std::size_t index = 0;
    LARGE_INTEGER freq{}; QueryPerformanceFrequency(&freq);
    int presented = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto t0 = qpc();
        const auto c0 = thread_cpu();
        const auto pc0 = process_cpu();
        const auto& encoded = au.frames[index % total_aus];
        ++index;
        av_new_packet(dec.packet, static_cast<int>(encoded.size()));
        std::memcpy(dec.packet->data, encoded.data(), encoded.size());
        avcodec_send_packet(dec.ctx, dec.packet);
        av_packet_unref(dec.packet);
        for (;;) {
            if (avcodec_receive_frame(dec.ctx, dec.frame) != 0) break;
            auto* surf = reinterpret_cast<IDirect3DSurface9*>(dec.frame->data[3]);
            IDirect3DSurface9* back = nullptr;
            if (surf && SUCCEEDED(swap->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &back))) {
                // Letterbox z zachowaniem proporcji (1920x1080 @150% DPI).
                const float sx = static_cast<float>(pp.BackBufferWidth) / dec.frame->width;
                const float sy = static_cast<float>(pp.BackBufferHeight) / dec.frame->height;
                const float scale = std::min(sx, sy);
                const long dw = static_cast<long>(dec.frame->width * scale);
                const long dh = static_cast<long>(dec.frame->height * scale);
                const long x0 = static_cast<long>(pp.BackBufferWidth - dw) / 2;
                const long y0 = static_cast<long>(pp.BackBufferHeight - dh) / 2;
                RECT dst{x0, y0, x0 + dw, y0 + dh};
                dev->ColorFill(back, nullptr, 0);
                dev->StretchRect(surf, nullptr, back, &dst, D3DTEXF_NONE);
                back->Release();
                swap->Present(nullptr, nullptr, nullptr, nullptr, 0);
                ++presented;
            }
            av_frame_unref(dec.frame);
        }
        const auto c1 = thread_cpu();
        const auto pc1 = process_cpu();
        const auto t1 = qpc();
        stats.cpu.push_back(cpu_ms(c0, c1));
        stats.process.push_back(cpu_ms(pc0, pc1));
        const double wall = qpc_ms(t0, t1, freq.QuadPart);
        stats.wall.push_back(wall);
        if (wall > interval) ++stats.late;
        pacer.wait(t0);
    }
    stats.frames = presented;
    swap->Release();
    if (dev9) dev9->Release(); else dev->Release();
    dx->devmgr->UnlockDevice(handle, FALSE);
    dx->devmgr->CloseDeviceHandle(handle);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    // Bez tego GetSystemMetrics zwraca 1280x720 (logiczne 150%), a nie
    // fizyczne 1920x1080 — swap chain bylby zlych rozmiarow.
    SetProcessDPIAware();
    setvbuf(stdout, nullptr, _IONBF, 0);  // crash nie gubi logu przy redirectcie
    const Options o = parse(argc, argv);
    g_solid = o.solid;
    g_solid_quad = o.solid_quad;
    if (o.core >= 0 && o.core < 32) {
        const DWORD_PTR mask = static_cast<DWORD_PTR>(1) << o.core;
        const DWORD_PTR previous = SetThreadAffinityMask(GetCurrentThread(), mask);
        std::printf("affinity: core=%d mask=0x%llx (poprzednia 0x%llx)\n", o.core,
                    static_cast<unsigned long long>(mask),
                    static_cast<unsigned long long>(previous));
    }
    AuFile au = load_aus(o.input);
    std::printf("benchmark: backend=%s core=%d plik=%s klatki=%zu %dx%d %.0f fps %d s\n",
                o.backend.c_str(), o.core, o.input.c_str(), au.frames.size(),
                o.width, o.height, o.fps, o.seconds);
    if (au.frames.empty()) { std::printf("BLAD: brak klatek w pliku\n"); return 2; }
    Stats stats;
    bool ok = false;
    if (o.backend == "sw") ok = run_sw(o, au, stats);
    else if (o.backend == "d3d11va") ok = run_d3d11va(o, au, stats);
    else if (o.backend == "dxva2") ok = run_dxva2(o, au, stats);
    else { std::printf("Nieznany backend: %s\n", o.backend.c_str()); return 2; }
    if (ok) stats.report(o.backend.c_str(), o.seconds);
    return ok ? 0 : 4;
}
