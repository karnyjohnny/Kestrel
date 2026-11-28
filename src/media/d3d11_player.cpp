#include "media/d3d11_player.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <vector>

#include "common/debug_log.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/imgutils.h>
}

namespace kobuz::media {
namespace {

template <class T>
void safe_release(T*& p) {
    if (p) { p->Release(); p = nullptr; }
}

std::string hr_string(HRESULT hr) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "0x%08lx", static_cast<unsigned long>(hr));
    return buffer;
}

struct Rect { int x, y, w, h; };
Rect fit_rect(int sw, int sh, int dw, int dh) {
    const float scale = std::min(static_cast<float>(dw) / sw, static_cast<float>(dh) / sh);
    const int w = static_cast<int>(sw * scale);
    const int h = static_cast<int>(sh * scale);
    return {(dw - w) / 2, (dh - h) / 2, w, h};
}

LRESULT CALLBACK window_proc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(hw, msg, wp, lp);
}

HWND make_window() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = window_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"KobuzD3D11Player";
    RegisterClassW(&wc);
    const int w = GetSystemMetrics(SM_CXSCREEN);
    const int h = GetSystemMetrics(SM_CYSCREEN);
    HWND hw = CreateWindowW(wc.lpszClassName, L"kobuz - GeForce NOW", WS_POPUP,
                            0, 0, w, h, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(hw, SW_SHOW);
    SetForegroundWindow(hw);
    UpdateWindow(hw);
    return hw;
}

const char* kVertexShader = R"(
struct O { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
O main(uint id : SV_VertexID) {
  float2 p[3] = { float2(-1,-1), float2(-1,3), float2(3,-1) };
  O o; o.pos = float4(p[id],0,1);
  o.uv = float2((p[id].x+1)*0.5, (1-p[id].y)*0.5);
  return o;
})";

const char* kNv12ArrayShader = R"(
Texture2DArray<float> yTex : register(t0);
Texture2DArray<float2> uvTex : register(t1);
SamplerState smp : register(s0);
float4 main(float4 p : SV_POSITION, float2 uv : TEXCOORD0) : SV_TARGET {
  float y = yTex.Sample(smp, float3(uv,0)).r;
  float2 c = uvTex.Sample(smp, float3(uv,0)).rg - float2(0.5,0.5);
  float Y = 1.16438356*(y - 0.06274510);
  float3 rgb = float3(Y + 1.79274107*c.y,
                      Y - 0.21324861*c.x - 0.53290933*c.y,
                      Y + 2.11240179*c.x);
  return float4(saturate(rgb),1.0);
})";

const char* kBgraShader = R"(
Texture2D<float4> tex : register(t0);
SamplerState smp : register(s0);
float4 main(float4 p : SV_POSITION, float2 uv : TEXCOORD0) : SV_TARGET {
  return tex.Sample(smp, uv);
})";

bool compile_shader(ID3D11Device* device, const char* src, const char* target,
                    ID3DBlob** out, std::string& error) {
    ID3DBlob* errors = nullptr;
    const HRESULT hr = D3DCompile(src, std::strlen(src), nullptr, nullptr, nullptr,
                                  "main", target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                                  out, &errors);
    if (FAILED(hr)) {
        error = "D3DCompile=" + hr_string(hr);
        if (errors && errors->GetBufferPointer()) {
            error += " : " + std::string(static_cast<const char*>(errors->GetBufferPointer()),
                                         errors->GetBufferSize());
        }
    }
    safe_release(errors);
    return SUCCEEDED(hr);
}

}  // namespace

struct D3D11Player::Impl {
    HWND window = nullptr;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    IDXGISwapChain* swap = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11PixelShader* ps_bgra = nullptr;
    ID3D11SamplerState* sampler = nullptr;
    ID3D11Texture2D* overlay_tex = nullptr;
    ID3D11ShaderResourceView* overlay_srv = nullptr;
    int dst_w = 0, dst_h = 0;
    int src_w = 1280, src_h = 720;

    const AVCodec* codec = nullptr;
    AVCodecContext* decoder = nullptr;
    AVCodecParserContext* parser = nullptr;
    AVFrame* frame = nullptr;
    AVPacket* packet = nullptr;
    AVBufferRef* hw = nullptr;

    std::vector<ID3D11ShaderResourceView*> y_views;
    std::vector<ID3D11ShaderResourceView*> uv_views;
    ID3D11Texture2D* held_texture = nullptr;
    bool timing_enabled = std::getenv("KOBUZ_D3D11_TIMING") != nullptr;
    bool first_push_logged = false;
    bool first_present_logged = false;

    void timing_log(const char* event) {
        if (!timing_enabled) return;
        LARGE_INTEGER now{}, freq{};
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&freq);
        const double ms = freq.QuadPart
            ? 1000.0 * static_cast<double>(now.QuadPart) / static_cast<double>(freq.QuadPart)
            : 0.0;
        KLOG("video", "D3D11 timing " << event << " qpc_ms=" << ms
             << " src=" << src_w << "x" << src_h
             << " dst=" << dst_w << "x" << dst_h);
    }

    static AVPixelFormat pick_format(AVCodecContext*, const AVPixelFormat* fmt) {
        for (const AVPixelFormat* f = fmt; *f != AV_PIX_FMT_NONE; ++f) {
            if (*f == AV_PIX_FMT_D3D11) return *f;
        }
        return AV_PIX_FMT_NONE;
    }

    ~Impl() {
        if (decoder) { av_buffer_unref(&decoder->hw_device_ctx); avcodec_free_context(&decoder); }
        if (frame) av_frame_free(&frame);
        if (packet) av_packet_free(&packet);
        if (parser) av_parser_close(parser);
        if (hw) av_buffer_unref(&hw);
        release_views();
        safe_release(sampler);
        safe_release(overlay_srv);
        safe_release(overlay_tex);
        safe_release(ps_bgra);
        safe_release(ps);
        safe_release(vs);
        safe_release(rtv);
        safe_release(swap);
        safe_release(context);
        safe_release(device);
        if (window) DestroyWindow(window);
    }

    void release_views() {
        for (auto*& view : y_views) safe_release(view);
        for (auto*& view : uv_views) safe_release(view);
        y_views.clear();
        uv_views.clear();
        safe_release(held_texture);
    }

    bool make_renderer(std::string& error) {
        RECT rect{};
        GetClientRect(window, &rect);
        dst_w = std::max<LONG>(1, rect.right - rect.left);
        dst_h = std::max<LONG>(1, rect.bottom - rect.top);

        IDXGIDevice* dxgi_device = nullptr;
        IDXGIAdapter* adapter = nullptr;
        IDXGIFactory* factory = nullptr;
        HRESULT hr = device->QueryInterface(__uuidof(IDXGIDevice),
                                            reinterpret_cast<void**>(&dxgi_device));
        if (SUCCEEDED(hr)) hr = dxgi_device->GetAdapter(&adapter);
        if (SUCCEEDED(hr)) {
            hr = adapter->GetParent(__uuidof(IDXGIFactory), reinterpret_cast<void**>(&factory));
        }
        if (SUCCEEDED(hr)) {
            DXGI_SWAP_CHAIN_DESC desc{};
            desc.BufferDesc.Width = dst_w;
            desc.BufferDesc.Height = dst_h;
            desc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            desc.BufferCount = 2;
            desc.OutputWindow = window;
            desc.Windowed = TRUE;
            desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
            hr = factory->CreateSwapChain(device, &desc, &swap);
        }
        safe_release(factory);
        safe_release(adapter);
        safe_release(dxgi_device);
        if (FAILED(hr)) { error = "CreateSwapChain=" + hr_string(hr); return false; }

        ID3D11Texture2D* back = nullptr;
        hr = swap->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back));
        if (SUCCEEDED(hr)) hr = device->CreateRenderTargetView(back, nullptr, &rtv);
        safe_release(back);
        if (FAILED(hr)) { error = "CreateRenderTargetView=" + hr_string(hr); return false; }

        // Warm-present jest opcjonalnym wariantem diagnostycznym. Domyślnie
        // nie zmienia stanu backbuffera przed początkiem strumienia, bo w live
        // może wywoływać czarne/rozsypane pierwsze ekrany. Nie uruchamia się
        // bez zmiennej środowiskowej.
        if (std::getenv("KOBUZ_D3D11_WARM_PRESENT") != nullptr) {
            context->OMSetRenderTargets(1, &rtv, nullptr);
            const float black[4] = {0, 0, 0, 1};
            context->ClearRenderTargetView(rtv, black);
            hr = swap->Present(0, 0);
            context->Flush();
            if (FAILED(hr)) { error = "WarmPresent=" + hr_string(hr); return false; }
            timing_log("warm_present");
        }

        ID3DBlob* blob = nullptr;
        if (!compile_shader(device, kVertexShader, "vs_4_0", &blob, error)) return false;
        hr = device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(),
                                        nullptr, &vs);
        safe_release(blob);
        if (FAILED(hr)) { error = "CreateVertexShader=" + hr_string(hr); return false; }

        if (!compile_shader(device, kNv12ArrayShader, "ps_4_0", &blob, error)) return false;
        hr = device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(),
                                       nullptr, &ps);
        safe_release(blob);
        if (FAILED(hr)) { error = "CreatePixelShader=" + hr_string(hr); return false; }

        if (!compile_shader(device, kBgraShader, "ps_4_0", &blob, error)) return false;
        hr = device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(),
                                       nullptr, &ps_bgra);
        safe_release(blob);
        if (FAILED(hr)) { error = "CreatePixelShader(BGRA)=" + hr_string(hr); return false; }

        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        hr = device->CreateSamplerState(&sd, &sampler);
        if (FAILED(hr)) { error = "CreateSamplerState=" + hr_string(hr); return false; }
        return true;
    }

    bool make_views(ID3D11Texture2D* texture, UINT slice) {
        D3D11_TEXTURE2D_DESC td{};
        texture->GetDesc(&td);
        if (slice >= td.ArraySize) return false;
        if (held_texture != texture) {
            release_views();
            held_texture = texture;
            held_texture->AddRef();
            y_views.resize(td.ArraySize, nullptr);
            uv_views.resize(td.ArraySize, nullptr);
        }
        if (y_views[slice] && uv_views[slice]) return true;
        D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MostDetailedMip = 0;
        desc.Texture2DArray.MipLevels = 1;
        desc.Texture2DArray.FirstArraySlice = slice;
        desc.Texture2DArray.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8_UNORM;
        const HRESULT hy = device->CreateShaderResourceView(texture, &desc, &y_views[slice]);
        if (FAILED(hy)) return false;
        desc.Format = DXGI_FORMAT_R8G8_UNORM;
        const HRESULT huv = device->CreateShaderResourceView(texture, &desc, &uv_views[slice]);
        if (FAILED(huv)) { safe_release(y_views[slice]); return false; }
        timing_log("make_views");
        return true;
    }

    bool present() {
        if (frame->format != AV_PIX_FMT_D3D11) return false;
        auto* texture = reinterpret_cast<ID3D11Texture2D*>(frame->data[0]);
        const UINT slice = static_cast<UINT>(reinterpret_cast<uintptr_t>(frame->data[1]));
        if (!texture || !make_views(texture, slice)) return false;

        context->OMSetRenderTargets(1, &rtv, nullptr);
        const float black[4] = {0, 0, 0, 1};
        context->ClearRenderTargetView(rtv, black);
        const Rect area = fit_rect(src_w, src_h, dst_w, dst_h);
        D3D11_VIEWPORT viewport{};
        viewport.TopLeftX = static_cast<float>(area.x);
        viewport.TopLeftY = static_cast<float>(area.y);
        viewport.Width = static_cast<float>(area.w);
        viewport.Height = static_cast<float>(area.h);
        viewport.MinDepth = 0;
        viewport.MaxDepth = 1;
        context->RSSetViewports(1, &viewport);
        context->IASetInputLayout(nullptr);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vs, nullptr, 0);
        context->PSSetShader(ps, nullptr, 0);
        context->PSSetSamplers(0, 1, &sampler);
        ID3D11ShaderResourceView* views[2] = {y_views[slice], uv_views[slice]};
        context->PSSetShaderResources(0, 2, views);
        context->Draw(3, 0);
        const HRESULT hr = swap->Present(0, 0);
        ID3D11ShaderResourceView* empty[2] = {nullptr, nullptr};
        context->PSSetShaderResources(0, 2, empty);
        av_frame_unref(frame);
        if (!first_present_logged) {
            first_present_logged = true;
            timing_log("first_present");
        }
        return SUCCEEDED(hr);
    }
};

D3D11Player::D3D11Player() : impl_(std::make_unique<Impl>()) {}
D3D11Player::~D3D11Player() = default;

bool D3D11Player::open(int width, int height, std::string& error) {
    impl_->timing_log("open_begin");
    SetProcessDPIAware();
    impl_->src_w = width;
    impl_->src_h = height;
    impl_->window = make_window();
    if (!impl_->window) { error = "Nie udalo sie utworzyc okna"; return false; }

    impl_->codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    impl_->decoder = avcodec_alloc_context3(impl_->codec);
    impl_->frame = av_frame_alloc();
    impl_->packet = av_packet_alloc();
    impl_->parser = av_parser_init(AV_CODEC_ID_H264);
    if (!impl_->codec || !impl_->decoder || !impl_->frame || !impl_->packet || !impl_->parser) {
        error = "Nie udalo sie alokowac dekodera/parsera H.264";
        return false;
    }
    impl_->decoder->thread_count = 1;
    impl_->decoder->get_format = &Impl::pick_format;
    int result = av_hwdevice_ctx_create(&impl_->hw, AV_HWDEVICE_TYPE_D3D11VA,
                                        nullptr, nullptr, 0);
    if (result < 0) { error = "av_hwdevice_ctx_create(D3D11VA) nie udal sie"; return false; }
    auto* device_context = reinterpret_cast<AVHWDeviceContext*>(impl_->hw->data);
    auto* d3d11 = reinterpret_cast<AVD3D11VADeviceContext*>(device_context->hwctx);
    d3d11->BindFlags = D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE;
    impl_->device = d3d11->device;
    impl_->device->AddRef();
    impl_->context = d3d11->device_context;
    impl_->context->AddRef();
    impl_->decoder->hw_device_ctx = av_buffer_ref(impl_->hw);

    result = avcodec_open2(impl_->decoder, impl_->codec, nullptr);
    if (result < 0) { error = "avcodec_open2 nie udal sie"; return false; }
    if (!impl_->make_renderer(error)) return false;
    impl_->timing_log("open_end");
    return true;
}

bool D3D11Player::push(const std::uint8_t* au, std::size_t size, std::string& error) {
    if (!impl_->first_push_logged) {
        impl_->first_push_logged = true;
        impl_->timing_log("first_push");
    }
    std::uint8_t* packet_data = nullptr;
    int packet_size = 0;
    const int used = av_parser_parse2(impl_->parser, impl_->decoder, &packet_data, &packet_size,
                                      au, static_cast<int>(size),
                                      AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
    if (used < 0) { error = "av_parser_parse2 zwrocil blad"; return false; }
    if (packet_size <= 0 || packet_data == nullptr) return true;
    if (av_new_packet(impl_->packet, packet_size) < 0) { error = "av_new_packet nie udal sie"; return false; }
    std::memcpy(impl_->packet->data, packet_data, static_cast<std::size_t>(packet_size));
    const int sent = avcodec_send_packet(impl_->decoder, impl_->packet);
    av_packet_unref(impl_->packet);
    if (sent < 0) return true;  // jedna uszkodzona AU nie zabija odtwarzania
    for (;;) {
        const int received = avcodec_receive_frame(impl_->decoder, impl_->frame);
        if (received == AVERROR(EAGAIN) || received == AVERROR_EOF) break;
        if (received < 0) { error = "avcodec_receive_frame nie udal sie"; return false; }
        if (!impl_->present()) { error = "Prezentacja klatki nie udala sie"; return false; }
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    return true;
}

void D3D11Player::drain() {
    if (!impl_ || !impl_->decoder) return;
    avcodec_send_packet(impl_->decoder, nullptr);
    for (;;) {
        const int received = avcodec_receive_frame(impl_->decoder, impl_->frame);
        if (received != 0) break;
        std::string ignored;
        impl_->present();
    }
    if (impl_->context) impl_->context->Flush();
}

bool D3D11Player::running() const { return impl_ && impl_->window != nullptr; }

void* D3D11Player::native_window() const {
    return impl_ ? static_cast<void*>(impl_->window) : nullptr;
}

bool D3D11Player::render_overlay(const std::vector<std::string>& lines) {
    if (!impl_ || !impl_->context || !impl_->device) return false;
    constexpr int width = 1024, height = 360;
    if (!impl_->overlay_tex) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = width; td.Height = height;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.MipLevels = 1; td.ArraySize = 1;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        HRESULT hr = impl_->device->CreateTexture2D(&td, nullptr, &impl_->overlay_tex);
        if (FAILED(hr)) return false;
        hr = impl_->device->CreateShaderResourceView(impl_->overlay_tex, nullptr,
                                                     &impl_->overlay_srv);
        if (FAILED(hr)) return false;
    }
    // Rysujemy tekst przez GDI do DIB, potem kopiujemy do tekstury D3D11.
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = width;
    bi.bmiHeader.biHeight = -height;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC dc = CreateCompatibleDC(nullptr);
    void* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bitmap) { DeleteDC(dc); return false; }
    HGDIOBJ old = SelectObject(dc, bitmap);
    RECT panel{0, 0, width, height};
    HBRUSH brush = CreateSolidBrush(RGB(14, 14, 20));
    FillRect(dc, &panel, brush);
    DeleteObject(brush);
    HFONT font = CreateFontA(30, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             DEFAULT_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
    SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(235, 235, 240));
    for (std::size_t i = 0; i < lines.size() && i < 6; ++i) {
        TextOutA(dc, 36, static_cast<int>(28 + i * 48), lines[i].c_str(),
                 static_cast<int>(lines[i].size()));
    }
    GdiFlush();

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(impl_->context->Map(impl_->overlay_tex, 0, D3D11_MAP_WRITE_DISCARD,
                                   0, &mapped))) {
        SelectObject(dc, old); DeleteObject(font); DeleteObject(bitmap); DeleteDC(dc);
        return false;
    }
    for (int y = 0; y < height; ++y) {
        std::memcpy(static_cast<unsigned char*>(mapped.pData) +
                        static_cast<std::size_t>(y) * mapped.RowPitch,
                    static_cast<const unsigned char*>(bits) +
                        static_cast<std::size_t>(y) * width * 4,
                    static_cast<std::size_t>(width) * 4);
    }
    impl_->context->Unmap(impl_->overlay_tex, 0);
    SelectObject(dc, old); DeleteObject(font); DeleteObject(bitmap); DeleteDC(dc);

    impl_->context->OMSetRenderTargets(1, &impl_->rtv, nullptr);
    D3D11_VIEWPORT vp{};
    vp.TopLeftX = static_cast<float>((impl_->dst_w - width) / 2);
    vp.TopLeftY = static_cast<float>((impl_->dst_h - height) / 2);
    vp.Width = width; vp.Height = height; vp.MinDepth = 0; vp.MaxDepth = 1;
    impl_->context->RSSetViewports(1, &vp);
    impl_->context->IASetInputLayout(nullptr);
    impl_->context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    impl_->context->VSSetShader(impl_->vs, nullptr, 0);
    impl_->context->PSSetShader(impl_->ps_bgra, nullptr, 0);
    impl_->context->PSSetSamplers(0, 1, &impl_->sampler);
    impl_->context->PSSetShaderResources(0, 1, &impl_->overlay_srv);
    impl_->context->Draw(3, 0);
    return SUCCEEDED(impl_->swap->Present(0, 0));
}

}  // namespace kobuz::media
