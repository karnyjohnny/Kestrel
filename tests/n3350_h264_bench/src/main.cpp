#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commdlg.h>
#include <d3d9.h>
#include <dxva2api.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <pdh.h>
#include <pdhmsg.h>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/hwcontext_dxva2.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cmath>
#include <cwchar>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <numeric>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>


namespace {

constexpr double kTargetFps = 60.0;
constexpr UINT kSwapBufferCount = 2;
constexpr size_t kMaxPendingGpuFrames = 8;

std::ofstream g_log;
HWND g_hwnd = nullptr;
std::atomic_bool g_quit{false};
unsigned g_logicalProcessors = 2;

std::string Narrow(const std::wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    if (n > 1) { WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, out.data(), n, nullptr, nullptr); out.resize(static_cast<size_t>(n - 1)); }
    return out;
}

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    if (n > 1) { MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), n); out.resize(static_cast<size_t>(n - 1)); }
    return out;
}

template<class T> void SafeRelease(T*& p) { if (p) { p->Release(); p = nullptr; } }

void Log(const std::string& s) {
    std::cout << s << std::endl;
    if (g_log.is_open()) { g_log << s << "\n"; g_log.flush(); }
}

std::string Hr(HRESULT hr) {
    std::ostringstream o;
    o << "0x" << std::hex << std::uppercase << static_cast<unsigned long>(hr);
    return o.str();
}

struct QpcClock {
    LARGE_INTEGER freq{};
    QpcClock() { QueryPerformanceFrequency(&freq); }
    int64_t now() const { LARGE_INTEGER v{}; QueryPerformanceCounter(&v); return v.QuadPart; }
    double ms(int64_t ticks) const { return 1000.0 * static_cast<double>(ticks) / static_cast<double>(freq.QuadPart); }
    int64_t fromMs(double m) const { return static_cast<int64_t>((m / 1000.0) * static_cast<double>(freq.QuadPart)); }
};

QpcClock g_qpc;

class HighResWaiter {
public:
    HighResWaiter() {
        using CreateExFn = HANDLE(WINAPI*)(LPSECURITY_ATTRIBUTES, LPCWSTR, DWORD, DWORD);
        auto fn = reinterpret_cast<CreateExFn>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "CreateWaitableTimerExW"));
        if (fn) {
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
            timer_ = fn(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
            highRes_ = timer_ != nullptr;
        }
        if (!timer_) timer_ = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }
    ~HighResWaiter() { if (timer_) CloseHandle(timer_); }
    bool highRes() const { return highRes_; }
    void waitUntil(int64_t deadline) {
        if (!timer_) return;
        for (;;) {
            int64_t now = g_qpc.now();
            int64_t remain = deadline - now;
            if (remain <= 0) return;
            // Wake ~0.20 ms early, then perform a very short QPC spin.
            int64_t hundredNs = static_cast<int64_t>((static_cast<long double>(remain) * 10000000.0L) /
                                                     static_cast<long double>(g_qpc.freq.QuadPart));
            hundredNs = std::max<int64_t>(1, hundredNs - 2000);
            LARGE_INTEGER due{};
            due.QuadPart = -hundredNs;
            if (!SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) return;
            WaitForSingleObject(timer_, INFINITE);
            break;
        }
        while (g_qpc.now() < deadline) YieldProcessor();
    }
private:
    HANDLE timer_ = nullptr;
    bool highRes_ = false;
};

struct RectI { LONG x, y, w, h; };
RectI FitRect(int srcW, int srcH, int dstW, int dstH) {
    if (srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0) return {0, 0, dstW, dstH};
    const double scale = std::min(static_cast<double>(dstW) / srcW, static_cast<double>(dstH) / srcH);
    const LONG w = static_cast<LONG>(std::llround(srcW * scale));
    const LONG h = static_cast<LONG>(std::llround(srcH * scale));
    return {(dstW - w) / 2, (dstH - h) / 2, w, h};
}

bool PumpMessages() {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) { g_quit = true; return false; }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return !g_quit.load();
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { g_quit = true; PostQuitMessage(0); }
        return 0;
    case WM_CLOSE: g_quit = true; PostQuitMessage(0); return 0;
    case WM_DESTROY: g_quit = true; PostQuitMessage(0); return 0;
    default: return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

bool EnableDpiAwareness() {
    using Fn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    auto fn = reinterpret_cast<Fn>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"));
    if (fn) return fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) != FALSE;
    return SetProcessDPIAware() != FALSE;
}

bool CreateBorderlessWindow() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"N3350H264BenchWindow";
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    MONITORINFO mi{}; mi.cbSize=sizeof(mi);
    HMONITOR mon=MonitorFromPoint(POINT{0,0},MONITOR_DEFAULTTOPRIMARY);
    if(!GetMonitorInfoW(mon,&mi)) return false;
    const int x=mi.rcMonitor.left, y=mi.rcMonitor.top;
    const int w=mi.rcMonitor.right-mi.rcMonitor.left;
    const int h=mi.rcMonitor.bottom-mi.rcMonitor.top;
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"N3350 H.264 benchmark", WS_POPUP,
                             x, y, w, h, nullptr, nullptr, wc.hInstance, nullptr);
    if (!g_hwnd) return false;
    // HWND_TOP, deliberately not HWND_TOPMOST.
    SetWindowPos(g_hwnd, HWND_TOP, x, y, w, h, SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
    ShowWindow(g_hwnd, SW_SHOW);
    SetForegroundWindow(g_hwnd);
    SetFocus(g_hwnd);
    UpdateWindow(g_hwnd);
    return true;
}

std::wstring BrowseFor264() {
    wchar_t file[MAX_PATH]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = nullptr;
    ofn.lpstrFilter = L"Raw H.264 bitstream (*.264;*.h264;*.avc)\0*.264;*.h264;*.avc\0All files (*.*)\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;
    ofn.lpstrTitle = L"Select raw H.264 stream";
    return GetOpenFileNameW(&ofn) ? std::wstring(file) : std::wstring();
}

struct Options {
    std::wstring file;
    std::string backend = "all";
    std::string affinity = "both";
    std::wstring logPath = L"n3350_benchmark.log";
    double paceFps = kTargetFps;
};

void PrintUsage() {
    std::cout << "N3350 H.264 benchmark\n"
        << "  --file <capture.264>   raw H.264 bitstream (omitted: file picker)\n"
        << "  --backend all|sw|dxva2|d3d11va (default all)\n"
        << "  --affinity both|0|1|all (default both: test core 0 then core 1)\n"
        << "  --pace 60|0           playback pacing; 0 = maximum throughput (default 60)\n"
        << "  --log <file.log>      output log (default n3350_benchmark.log)\n"
        << "  --help\n";
}

std::optional<Options> ParseArgs(int argc, wchar_t** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        auto need = [&](const wchar_t* name) -> const wchar_t* {
            if (i + 1 >= argc) { std::wcerr << L"Missing value for " << name << L"\n"; return nullptr; }
            return argv[++i];
        };
        if (a == L"--file") { auto v = need(L"--file"); if (!v) return {}; o.file = v; }
        else if (a == L"--log") { auto v = need(L"--log"); if (!v) return {}; o.logPath = v; }
        else if (a == L"--backend") { auto v = need(L"--backend"); if (!v) return {}; o.backend = Narrow(v); }
        else if (a == L"--affinity") { auto v = need(L"--affinity"); if (!v) return {}; o.affinity = Narrow(v); }
        else if (a == L"--pace") { auto v = need(L"--pace"); if (!v) return {}; o.paceFps = std::wcstod(v, nullptr); }
        else if (a == L"--help" || a == L"-h") { PrintUsage(); return {}; }
        else { std::wcerr << L"Unknown argument: " << a << L"\n"; PrintUsage(); return {}; }
    }
    if (o.backend != "all" && o.backend != "sw" && o.backend != "dxva2" && o.backend != "d3d11va") return {};
    if (o.affinity != "both" && o.affinity != "0" && o.affinity != "1" && o.affinity != "all") return {};
    if (o.paceFps < 0.0 || o.paceFps > 1000.0) return {};
    return o;
}

struct AffinityScope {
    DWORD_PTR oldMask = 0, oldSystemMask = 0;
    bool changed = false;
    bool setCore(unsigned core) {
        if (!GetProcessAffinityMask(GetCurrentProcess(), &oldMask, &oldSystemMask)) return false;
        if (core >= sizeof(DWORD_PTR) * 8 || !(oldSystemMask & (static_cast<DWORD_PTR>(1) << core))) return false;
        changed = SetProcessAffinityMask(GetCurrentProcess(), static_cast<DWORD_PTR>(1) << core) != FALSE;
        return changed;
    }
    ~AffinityScope() { if (changed) SetProcessAffinityMask(GetCurrentProcess(), oldMask); }
};

struct PdhGpuEngines {
    PDH_HQUERY query = nullptr;
    std::vector<PDH_HCOUNTER> decodeCounters, videoProcCounters, threeDCounters, copyCounters;
    double decodeSum = 0.0, decodeMax = 0.0;
    double videoProcSum = 0.0, videoProcMax = 0.0;
    double threeDSum = 0.0, threeDMax = 0.0;
    double copySum = 0.0, copyMax = 0.0;
    uint64_t samples = 0;
    bool available = false;

    PdhGpuEngines() {
        if (PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS) return;
        DWORD chars = 0;
        PdhExpandWildCardPathW(nullptr, L"\\GPU Engine(*)\\Utilization Percentage", nullptr, &chars, 0);
        if (!chars) return;
        std::vector<wchar_t> paths(chars + 2, L'\0');
        if (PdhExpandWildCardPathW(nullptr, L"\\GPU Engine(*)\\Utilization Percentage", paths.data(), &chars, 0) != ERROR_SUCCESS) return;
        const std::wstring pidToken = L"pid_" + std::to_wstring(GetCurrentProcessId()) + L"_";
        for (const wchar_t* p = paths.data(); *p; p += wcslen(p) + 1) {
            const std::wstring path(p);
            if (path.find(pidToken) == std::wstring::npos) continue;
            auto add = [&](std::vector<PDH_HCOUNTER>& v) {
                PDH_HCOUNTER c = nullptr;
                if (PdhAddEnglishCounterW(query, path.c_str(), 0, &c) == ERROR_SUCCESS) v.push_back(c);
            };
            if (path.find(L"engtype_VideoDecode") != std::wstring::npos) add(decodeCounters);
            else if (path.find(L"engtype_VideoProcessing") != std::wstring::npos) add(videoProcCounters);
            else if (path.find(L"engtype_3D") != std::wstring::npos) add(threeDCounters);
            else if (path.find(L"engtype_Copy") != std::wstring::npos) add(copyCounters);
        }
        available = !decodeCounters.empty() || !videoProcCounters.empty() || !threeDCounters.empty() || !copyCounters.empty();
        if (available) PdhCollectQueryData(query);
    }

    static double readSum(const std::vector<PDH_HCOUNTER>& cs) {
        double total = 0.0;
        for (auto c : cs) {
            PDH_FMT_COUNTERVALUE v{};
            if (PdhGetFormattedCounterValue(c, PDH_FMT_DOUBLE, nullptr, &v) == ERROR_SUCCESS &&
                v.CStatus == PDH_CSTATUS_VALID_DATA) total += v.doubleValue;
        }
        return total;
    }

    void sample() {
        if (!available || PdhCollectQueryData(query) != ERROR_SUCCESS) return;
        const double d=readSum(decodeCounters), vp=readSum(videoProcCounters);
        const double td=readSum(threeDCounters), cp=readSum(copyCounters);
        decodeSum += d; decodeMax = std::max(decodeMax,d);
        videoProcSum += vp; videoProcMax = std::max(videoProcMax,vp);
        threeDSum += td; threeDMax = std::max(threeDMax,td);
        copySum += cp; copyMax = std::max(copyMax,cp);
        ++samples;
    }
    ~PdhGpuEngines() { if (query) PdhCloseQuery(query); }
    double avg(double sum) const { return samples ? sum / samples : 0.0; }
};

struct FrameStats {
    std::vector<double> frameMs;
    std::vector<double> frameIntervalMs;
    uint64_t frames = 0, misses = 0;
    double decodeRenderCpuMs = 0.0;
    double firstFrameMs = 0.0;
    double cpuCyclesPerFrame = 0.0;
    double processCpuPctOneCore = 0.0;
    double processCpuPctWholeMachine = 0.0;
    double threadCpuPctOneCore = 0.0;
    double gpuVideoDecodeAvg = 0.0, gpuVideoDecodeMax = 0.0;
    double gpuVideoProcAvg = 0.0, gpuVideoProcMax = 0.0;
    double gpu3DAvg = 0.0, gpu3DMax = 0.0;
    double gpuCopyAvg = 0.0, gpuCopyMax = 0.0;
    bool gpuCounterAvailable = false;
    double wallSeconds = 0.0;
    bool timerHighRes = false;
};

double Percentile(std::vector<double> v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const double pos = p * static_cast<double>(v.size() - 1);
    const size_t lo = static_cast<size_t>(pos), hi = std::min(v.size() - 1, lo + 1);
    const double f = pos - static_cast<double>(lo);
    return v[lo] * (1.0 - f) + v[hi] * f;
}

struct CpuSnapshot {
    FILETIME processKernel{}, processUser{}, threadKernel{}, threadUser{};
    ULONG64 threadCycles = 0;
    int64_t qpc = 0;
    CpuSnapshot() {
        FILETIME pc{}, pe{}, tc{}, te{};
        GetProcessTimes(GetCurrentProcess(), &pc, &pe, &processKernel, &processUser);
        GetThreadTimes(GetCurrentThread(), &tc, &te, &threadKernel, &threadUser);
        QueryThreadCycleTime(GetCurrentThread(), &threadCycles);
        qpc = g_qpc.now();
    }
};
uint64_t FileTime100ns(const FILETIME& a, const FILETIME& b) {
    ULARGE_INTEGER x{}, y{}; x.LowPart = a.dwLowDateTime; x.HighPart = a.dwHighDateTime;
    y.LowPart = b.dwLowDateTime; y.HighPart = b.dwHighDateTime;
    return (x.QuadPart - y.QuadPart);
}

class Renderer {
public:
    virtual ~Renderer() = default;
    virtual bool present(AVFrame* frame, std::string& error) = 0;
    virtual void drain() = 0;
};

// D3D11 renderer shared by software upload and D3D11VA decode.
class D3D11Renderer final : public Renderer {
public:
    D3D11Renderer(ID3D11Device* sharedDevice, bool createDevice, int w, int h)
        : srcW_(w), srcH_(h), expectNv12_(!createDevice) {
        HRESULT hr = S_OK;
        if (createDevice) {
            D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3 };
            D3D_FEATURE_LEVEL got{};
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
                &device_, &got, &context_);
            if (FAILED(hr)) { error_ = "D3D11CreateDevice=" + Hr(hr); return; }
        } else {
            device_ = sharedDevice;
            if (device_) device_->AddRef();
            if (!device_) { error_ = "D3D11VA supplied a null ID3D11Device"; return; }
            device_->GetImmediateContext(&context_);
        }
        if (!createSwapchain()) return;
        if (!createShaders()) return;
        ready_ = true;
    }
    ~D3D11Renderer() override {
        drain();
        if (sws_) sws_freeContext(sws_);
        releaseViews();
        SafeRelease(bgSrv_); SafeRelease(bgTexture_);
        SafeRelease(sampler_); SafeRelease(psNv12_); SafeRelease(psNv12_2d_); SafeRelease(psBgra_); SafeRelease(vs_);
        SafeRelease(rtv_); SafeRelease(swap_); SafeRelease(context_); SafeRelease(device_);
    }
    bool ready() const { return ready_; }
    const std::string& error() const { return error_; }

    bool present(AVFrame* frame, std::string& error) override {
        if (!ready_) { error = error_; return false; }
        if (expectNv12_) {
            if (frame->format != AV_PIX_FMT_D3D11) {
                error = "D3D11VA backend returned a non-D3D11 AVFrame (no silent software fallback)";
                return false;
            }
            return presentNv12(frame, error);
        }
        if (frame->format == AV_PIX_FMT_D3D11) {
            error = "SW backend unexpectedly received an AV_PIX_FMT_D3D11 frame";
            return false;
        }
        return presentSoftware(frame, error);
    }
    void drain() override {
        if (!context_) return;
        context_->Flush();
        for (auto& p : pending_) {
            BOOL done = FALSE;
            HRESULT qhr=S_FALSE;
            while ((qhr=context_->GetData(p.query, &done, sizeof(done), D3D11_ASYNC_GETDATA_DONOTFLUSH)) == S_FALSE) Sleep(1);
            SafeRelease(p.query);
            av_frame_free(&p.frame);
        }
        pending_.clear();
    }

private:
    struct Pending { ID3D11Query* query = nullptr; AVFrame* frame = nullptr; };
    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    IDXGISwapChain* swap_ = nullptr;
    ID3D11RenderTargetView* rtv_ = nullptr;
    ID3D11VertexShader* vs_ = nullptr;
    ID3D11PixelShader* psNv12_ = nullptr;
    ID3D11PixelShader* psNv12_2d_ = nullptr;
    ID3D11PixelShader* psBgra_ = nullptr;
    ID3D11SamplerState* sampler_ = nullptr;
    ID3D11Texture2D* bgTexture_ = nullptr;
    ID3D11ShaderResourceView* bgSrv_ = nullptr;
    ID3D11ShaderResourceView* copyYView_ = nullptr;
    ID3D11ShaderResourceView* copyUvView_ = nullptr;
    bool copyFallback_ = false;
    bool nv12ModeLogged_ = false;
    ID3D11Texture2D* decoderTexture_ = nullptr;
    ID3D11Texture2D* copyTexture_ = nullptr;
    std::vector<ID3D11ShaderResourceView*> yViews_, uvViews_;
    std::deque<Pending> pending_;
    int srcW_ = 0, srcH_ = 0, dstW_ = 0, dstH_ = 0;
    bool ready_ = false;
    bool expectNv12_ = false;
    std::string error_;

    void releaseViews() {
        for (auto*& p : yViews_) SafeRelease(p);
        for (auto*& p : uvViews_) SafeRelease(p);
        yViews_.clear(); uvViews_.clear();
        SafeRelease(copyYView_); SafeRelease(copyUvView_);
        SafeRelease(decoderTexture_); SafeRelease(copyTexture_);
        copyFallback_ = false;
        nv12ModeLogged_ = false;
    }
    bool createSwapchain() {
        RECT rc{}; GetClientRect(g_hwnd, &rc);
        dstW_ = std::max<LONG>(1, rc.right - rc.left); dstH_ = std::max<LONG>(1, rc.bottom - rc.top);
        IDXGIDevice* dxgiDevice = nullptr; IDXGIAdapter* adapter = nullptr; IDXGIFactory* factory = nullptr;
        HRESULT hr = device_->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgiDevice));
        if (SUCCEEDED(hr)) hr = dxgiDevice->GetAdapter(&adapter);
        if (SUCCEEDED(hr)) {
            DXGI_ADAPTER_DESC ad{};
            if (SUCCEEDED(adapter->GetDesc(&ad))) {
                std::ostringstream info;
                info << "D3D11 adapter=" << Narrow(ad.Description)
                     << " vendor=0x" << std::hex << ad.VendorId
                     << " device=0x" << ad.DeviceId
                     << " shared_memory_mb=" << std::dec
                     << (static_cast<unsigned long long>(ad.SharedSystemMemory) / (1024ull * 1024ull));
                Log(info.str());
            }
            hr = adapter->GetParent(__uuidof(IDXGIFactory), reinterpret_cast<void**>(&factory));
        }
        if (SUCCEEDED(hr)) {
            DXGI_SWAP_CHAIN_DESC sd{};
            sd.BufferDesc.Width = dstW_; sd.BufferDesc.Height = dstH_;
            sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sd.BufferCount = kSwapBufferCount; sd.OutputWindow = g_hwnd;
            sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
            sd.Flags = 0;
            hr = factory->CreateSwapChain(device_, &sd, &swap_);
        }
        if (SUCCEEDED(hr)) {
            ID3D11Texture2D* bb = nullptr;
            hr = swap_->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb));
            if (SUCCEEDED(hr)) hr = device_->CreateRenderTargetView(bb, nullptr, &rtv_);
            SafeRelease(bb);
        }
        SafeRelease(factory); SafeRelease(adapter); SafeRelease(dxgiDevice);
        if (FAILED(hr)) { error_ = "D3D11 swapchain/RTV=" + Hr(hr); return false; }
        return true;
    }
    bool compile(const char* src, const char* entry, const char* target, ID3DBlob** out) {
        ID3DBlob* errors = nullptr;
        HRESULT hr = D3DCompile(src, strlen(src), nullptr, nullptr, nullptr, entry, target,
                                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &errors);
        if (FAILED(hr)) {
            error_ = "D3DCompile=" + Hr(hr);
            if (errors && errors->GetBufferPointer()) error_ += " : " + std::string((char*)errors->GetBufferPointer(), errors->GetBufferSize());
        }
        SafeRelease(errors);
        return SUCCEEDED(hr);
    }
    bool createShaders() {
        static const char* vsSrc = R"(
struct O { float4 pos:SV_POSITION; float2 uv:TEXCOORD0; };
O main(uint id:SV_VertexID) {
  float2 p[3] = { float2(-1,-1), float2(-1,3), float2(3,-1) };
  O o; o.pos=float4(p[id],0,1); o.uv=float2((p[id].x+1)*0.5, (1-p[id].y)*0.5); return o;
})";
        static const char* psBgraSrc = R"(
Texture2D imageTex:register(t0); SamplerState smp:register(s0);
float4 main(float4 p:SV_POSITION,float2 uv:TEXCOORD0):SV_TARGET { return imageTex.Sample(smp,uv); }
)";
        static const char* psNv12Src = R"(
Texture2DArray<float> yTex:register(t0); Texture2DArray<float2> uvTex:register(t1); SamplerState smp:register(s0);
float4 main(float4 p:SV_POSITION,float2 uv:TEXCOORD0):SV_TARGET {
 float y=yTex.Sample(smp,float3(uv,0)).r;
 float2 c=uvTex.Sample(smp,float3(uv,0)).rg- float2(0.5,0.5);
 float Y=1.16438356*(y-0.06274510);
 float3 rgb=float3(Y+1.79274107*c.y, Y-0.21324861*c.x-0.53290933*c.y, Y+2.11240179*c.x);
 return float4(saturate(rgb),1.0);
})";
        static const char* psNv12_2dSrc = R"(
Texture2D<float> yTex:register(t0); Texture2D<float2> uvTex:register(t1); SamplerState smp:register(s0);
float4 main(float4 p:SV_POSITION,float2 uv:TEXCOORD0):SV_TARGET {
 float y=yTex.Sample(smp,uv).r;
 float2 c=uvTex.Sample(smp,uv).rg-float2(0.5,0.5);
 float Y=1.16438356*(y-0.06274510);
 float3 rgb=float3(Y+1.79274107*c.y, Y-0.21324861*c.x-0.53290933*c.y, Y+2.11240179*c.x);
 return float4(saturate(rgb),1.0);
})";
        ID3DBlob *b=nullptr;
        if (!compile(vsSrc,"main","vs_4_0",&b)) return false;
        HRESULT hr=device_->CreateVertexShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&vs_); SafeRelease(b);
        if (FAILED(hr)) { error_="CreateVertexShader="+Hr(hr); return false; }
        if (!compile(psBgraSrc,"main","ps_4_0",&b)) return false;
        hr=device_->CreatePixelShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&psBgra_); SafeRelease(b);
        if (FAILED(hr)) { error_="CreatePixelShader(BGRA)="+Hr(hr); return false; }
        if (!compile(psNv12Src,"main","ps_4_0",&b)) return false;
        hr=device_->CreatePixelShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&psNv12_); SafeRelease(b);
        if (FAILED(hr)) { error_="CreatePixelShader(NV12 array)="+Hr(hr); return false; }
        if (!compile(psNv12_2dSrc,"main","ps_4_0",&b)) return false;
        hr=device_->CreatePixelShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&psNv12_2d_); SafeRelease(b);
        if (FAILED(hr)) { error_="CreatePixelShader(NV12 2D)="+Hr(hr); return false; }
        D3D11_SAMPLER_DESC ss{}; ss.Filter=D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        ss.AddressU=ss.AddressV=ss.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP; ss.MaxLOD=D3D11_FLOAT32_MAX;
        hr=device_->CreateSamplerState(&ss,&sampler_);
        if (FAILED(hr)) { error_="CreateSamplerState="+Hr(hr); return false; }
        return true;
    }
    void beginDraw(const RectI& r) {
        const float black[4]={0,0,0,1};
        context_->OMSetRenderTargets(1,&rtv_,nullptr);
        context_->ClearRenderTargetView(rtv_,black);
        D3D11_VIEWPORT vp{}; vp.TopLeftX=static_cast<float>(r.x); vp.TopLeftY=static_cast<float>(r.y);
        vp.Width=static_cast<float>(r.w); vp.Height=static_cast<float>(r.h); vp.MinDepth=0; vp.MaxDepth=1;
        context_->RSSetViewports(1,&vp);
        context_->IASetInputLayout(nullptr); context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context_->VSSetShader(vs_,nullptr,0); context_->PSSetSamplers(0,1,&sampler_);
    }
    void finishDraw() {
        ID3D11ShaderResourceView* nulls[2]={nullptr,nullptr};
        context_->PSSetShaderResources(0,2,nulls);
        HRESULT hr=swap_->Present(0,0);
        if (FAILED(hr)) error_="DXGI Present="+Hr(hr);
    }
    bool createBgraTexture() {
        if (bgTexture_) return true;
        D3D11_TEXTURE2D_DESC td{}; td.Width=srcW_; td.Height=srcH_; td.MipLevels=1; td.ArraySize=1;
        td.Format=DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count=1; td.Usage=D3D11_USAGE_DEFAULT;
        td.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        HRESULT hr=device_->CreateTexture2D(&td,nullptr,&bgTexture_);
        if (SUCCEEDED(hr)) hr=device_->CreateShaderResourceView(bgTexture_,nullptr,&bgSrv_);
        if (FAILED(hr)) { error_="BGRA texture/SRV="+Hr(hr); return false; }
        return true;
    }
    bool createNv12Views(ID3D11Texture2D* tex, UINT slice, ID3D11ShaderResourceView** y, ID3D11ShaderResourceView** uv) {
        D3D11_TEXTURE2D_DESC td{}; tex->GetDesc(&td);
        if (slice >= td.ArraySize) { error_="NV12 SRV slice is outside texture ArraySize"; return false; }
        D3D11_SHADER_RESOURCE_VIEW_DESC d{};
        if (td.ArraySize > 1) {
            d.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
            d.Texture2DArray.MostDetailedMip=0; d.Texture2DArray.MipLevels=1;
            d.Texture2DArray.FirstArraySlice=slice; d.Texture2DArray.ArraySize=1;
        } else {
            if (slice != 0) { error_="non-array NV12 texture requires slice 0"; return false; }
            d.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;
            d.Texture2D.MostDetailedMip=0; d.Texture2D.MipLevels=1;
        }
        d.Format=DXGI_FORMAT_R8_UNORM;
        HRESULT hr=device_->CreateShaderResourceView(tex,&d,y);
        if (FAILED(hr)) { error_="NV12 luma SRV R8_UNORM="+Hr(hr); return false; }
        d.Format=DXGI_FORMAT_R8G8_UNORM;
        hr=device_->CreateShaderResourceView(tex,&d,uv);
        if (FAILED(hr)) { SafeRelease(*y); error_="NV12 chroma SRV R8G8_UNORM="+Hr(hr); return false; }
        return true;
    }
    bool ensureNv12Slice(ID3D11Texture2D* tex, UINT slice, ID3D11ShaderResourceView** y,
                         ID3D11ShaderResourceView** uv, std::string& error) {
        D3D11_TEXTURE2D_DESC td{}; tex->GetDesc(&td);
        if (slice >= td.ArraySize) { error="AVFrame slice out of range"; return false; }
        if (decoderTexture_ != tex) {
            releaseViews(); decoderTexture_=tex; decoderTexture_->AddRef();
            yViews_.resize(td.ArraySize,nullptr); uvViews_.resize(td.ArraySize,nullptr);
        }
        if (!copyFallback_) {
            if (!yViews_[slice] || !uvViews_[slice]) {
                if (createNv12Views(tex,slice,&yViews_[slice],&uvViews_[slice])) {
                    if (!nv12ModeLogged_) { Log("D3D11 NV12 presentation=direct decoder texture array SRVs (R8 Y + R8G8 UV)"); nv12ModeLogged_=true; }
                    *y=yViews_[slice]; *uv=uvViews_[slice]; return true;
                }
                const std::string directSrvError=error_;
                SafeRelease(yViews_[slice]); SafeRelease(uvViews_[slice]);
                // Driver fallback: copy the selected decoder array slice into one app-owned NV12 texture.
                D3D11_TEXTURE2D_DESC cd{}; cd.Width=td.Width; cd.Height=td.Height; cd.MipLevels=1; cd.ArraySize=1;
                cd.Format=DXGI_FORMAT_NV12; cd.SampleDesc.Count=1; cd.Usage=D3D11_USAGE_DEFAULT;
                cd.BindFlags=D3D11_BIND_SHADER_RESOURCE;
                HRESULT chr=device_->CreateTexture2D(&cd,nullptr,&copyTexture_);
                if (FAILED(chr)) { error += " | CreateTexture2D(NV12 copy)="+Hr(chr); return false; }
                if (!createNv12Views(copyTexture_,0,&copyYView_,&copyUvView_)) { error=error_; return false; }
                copyFallback_=true;
                error_.clear();
                if (!nv12ModeLogged_) {
                    Log("D3D11 NV12 presentation=GPU CopySubresourceRegion fallback; direct SRV error="+directSrvError);
                    nv12ModeLogged_=true;
                }
            }
        }
        if (copyFallback_) {
            const UINT sub=D3D11CalcSubresource(0,slice,1);
            context_->CopySubresourceRegion(copyTexture_,0,0,0,0,tex,sub,nullptr);
            *y=copyYView_; *uv=copyUvView_;
            return true;
        }
        *y=yViews_[slice]; *uv=uvViews_[slice]; return true;
    }
    bool presentNv12(AVFrame* frame, std::string& error) {
        auto* tex=reinterpret_cast<ID3D11Texture2D*>(frame->data[0]);
        const UINT slice=static_cast<UINT>(reinterpret_cast<uintptr_t>(frame->data[1]));
        if (!tex) { error="AV_PIX_FMT_D3D11 frame has null data[0]"; return false; }
        ID3D11ShaderResourceView *y=nullptr,*uv=nullptr;
        if (!ensureNv12Slice(tex,slice,&y,&uv,error)) return false;
        beginDraw(FitRect(srcW_,srcH_,dstW_,dstH_));
        context_->PSSetShader(copyFallback_ ? psNv12_2d_ : psNv12_,nullptr,0);
        ID3D11ShaderResourceView* srvs[2]={y,uv}; context_->PSSetShaderResources(0,2,srvs);
        context_->Draw(3,0);
        finishDraw();
        if(!holdFrameUntilGpuDone(frame)){error="D3D11 event-query/frame-retain failed";return false;}
        return error_.empty();
    }
    bool presentSoftware(AVFrame* frame, std::string& error) {
        if (!createBgraTexture()) { error=error_; return false; }
        SwsContext* sws=sws_getCachedContext(sws_,frame->width,frame->height,
            static_cast<AVPixelFormat>(frame->format),frame->width,frame->height,AV_PIX_FMT_BGRA,
            SWS_BILINEAR,nullptr,nullptr,nullptr);
        if (!sws) { error="sws_getCachedContext failed"; return false; }
        sws_ = sws;
        const int* coeff=sws_getCoefficients(SWS_CS_ITU709);
        sws_setColorspaceDetails(sws_,coeff,0,coeff,1,0,1<<16,1<<16);
        if (bgra_.size() != static_cast<size_t>(frame->width)*frame->height*4)
            bgra_.resize(static_cast<size_t>(frame->width)*frame->height*4);
        uint8_t* dst[4]={bgra_.data(),nullptr,nullptr,nullptr};
        int lines[4]={frame->width*4,0,0,0};
        if(sws_scale(sws_,frame->data,frame->linesize,0,frame->height,dst,lines)<=0){error="sws_scale produced no output";return false;}
        context_->UpdateSubresource(bgTexture_,0,nullptr,bgra_.data(),frame->width*4,0);
        beginDraw(FitRect(srcW_,srcH_,dstW_,dstH_));
        context_->PSSetShader(psBgra_,nullptr,0); context_->PSSetShaderResources(0,1,&bgSrv_);
        context_->Draw(3,0); finishDraw();
        return error_.empty();
    }
    bool holdFrameUntilGpuDone(AVFrame* frame) {
        D3D11_QUERY_DESC qd{}; qd.Query=D3D11_QUERY_EVENT;
        ID3D11Query* q=nullptr;
        if (FAILED(device_->CreateQuery(&qd,&q))) return false;
        context_->End(q);
        AVFrame* clone=av_frame_clone(frame);
        if (!clone) { SafeRelease(q); return false; }
        pending_.push_back({q,clone});
        pollPending(false);
        return true;
    }
    void pollPending(bool force) {
        while (!pending_.empty()) {
            auto& p=pending_.front(); BOOL done=FALSE;
            HRESULT hr=context_->GetData(p.query,&done,sizeof(done),force?0:D3D11_ASYNC_GETDATA_DONOTFLUSH);
            if (FAILED(hr)) { SafeRelease(p.query); av_frame_free(&p.frame); pending_.pop_front(); continue; }
            if (hr==S_OK && done) { SafeRelease(p.query); av_frame_free(&p.frame); pending_.pop_front(); continue; }
            if (force || pending_.size()>kMaxPendingGpuFrames) { context_->Flush(); Sleep(0); continue; }
            break;
        }
    }
    SwsContext* sws_=nullptr;
    std::vector<uint8_t> bgra_;
};

class Dxva2Renderer final : public Renderer {
public:
    explicit Dxva2Renderer(AVDXVA2DeviceContext* hw, int w, int h) : hw_(hw), srcW_(w), srcH_(h) {
        if (!hw_ || !hw_->devmgr) { error_="FFmpeg DXVA2 device manager is null"; return; }
        HRESULT hr=hw_->devmgr->OpenDeviceHandle(&handle_);
        if (FAILED(hr)) { error_="OpenDeviceHandle="+Hr(hr); return; }
        IDirect3DDevice9* dev=nullptr;
        hr=hw_->devmgr->LockDevice(handle_,&dev,FALSE);
        if (FAILED(hr)) { error_="LockDevice="+Hr(hr); return; }
        device_=dev; // LockDevice returns a borrowed interface; keep it only while handle is locked.
        IDirect3DDevice9Ex* exDevice=nullptr;
        const HRESULT exHr=dev->QueryInterface(__uuidof(IDirect3DDevice9Ex),reinterpret_cast<void**>(&exDevice));
        if (FAILED(exHr)) {
            error_="FFmpeg DXVA2 created a classic D3D9 device, not D3D9Ex; strict DX9Ex benchmark pass refused (FFmpeg may have fallen back from CreateDeviceEx)";
            hw_->devmgr->UnlockDevice(handle_,FALSE); device_=nullptr; return;
        }
        Log("DXVA2 presenter device: confirmed IDirect3DDevice9Ex");
        SafeRelease(exDevice);
        if (!initVideoProcessor()) { hw_->devmgr->UnlockDevice(handle_,FALSE); device_=nullptr; return; }
        if (!initSwapchain()) { hw_->devmgr->UnlockDevice(handle_,FALSE); device_=nullptr; return; }
        hw_->devmgr->UnlockDevice(handle_,FALSE);
        device_=nullptr;
        ready_=true;
    }
    ~Dxva2Renderer() override {
        drain();
        SafeRelease(swap_); SafeRelease(processor_); SafeRelease(vps_);
        if (handle_ && hw_ && hw_->devmgr) { hw_->devmgr->CloseDeviceHandle(handle_); handle_=nullptr; }
    }
    bool ready() const { return ready_; }
    const std::string& error() const { return error_; }
    bool present(AVFrame* frame,std::string& error) override {
        if (!ready_) { error=error_; return false; }
        if (frame->format != AV_PIX_FMT_DXVA2_VLD || !frame->data[3]) { error="DXVA2 expected AV_PIX_FMT_DXVA2_VLD and frame->data[3]"; return false; }
        IDirect3DDevice9* dev=nullptr;
        HRESULT hr=hw_->devmgr->LockDevice(handle_,&dev,TRUE);
        if (FAILED(hr)) { error="DXVA2 LockDevice(frame)="+Hr(hr); return false; }
        IDirect3DSurface9* bb=nullptr;
        hr=swap_->GetBackBuffer(0,D3DBACKBUFFER_TYPE_MONO,&bb);
        if (SUCCEEDED(hr)) {
            const RectI r=FitRect(srcW_,srcH_,dstW_,dstH_);
            const RECT fullTarget{0,0,dstW_,dstH_};
            const RECT dst{r.x,r.y,r.x+r.w,r.y+r.h};
            DXVA2_VideoProcessBltParams params{};
            params.TargetFrame=static_cast<REFERENCE_TIME>(frameIndex_++ * 10000000.0 / 60.0);
            // Whole backbuffer is the target; the processor itself paints black letterbox bars.
            params.TargetRect=fullTarget;
            params.ConstrictionSize.cx=0; params.ConstrictionSize.cy=0;
            params.BackgroundColor={0x8000,0x8000,0x1000,0xFFFF};
            params.DestFormat.SampleFormat=DXVA2_SampleProgressiveFrame;
            params.DestFormat.NominalRange=DXVA2_NominalRange_0_255;
            params.DestFormat.VideoTransferMatrix=DXVA2_VideoTransferMatrix_BT709;
            params.DestFormat.VideoPrimaries=DXVA2_VideoPrimaries_BT709;
            params.DestFormat.VideoTransferFunction=DXVA2_VideoTransFunc_sRGB;
            params.Alpha.Value=1; params.Alpha.Fraction=0;
            DXVA2_VideoSample sample{};
            sample.Start=params.TargetFrame; sample.End=params.TargetFrame+166667;
            sample.SampleFormat.SampleFormat=DXVA2_SampleProgressiveFrame;
            sample.SampleFormat.VideoChromaSubsampling=DXVA2_VideoChromaSubsampling_MPEG2;
            sample.SampleFormat.NominalRange=DXVA2_NominalRange_16_235;
            sample.SampleFormat.VideoTransferMatrix=DXVA2_VideoTransferMatrix_BT709;
            sample.SampleFormat.VideoPrimaries=DXVA2_VideoPrimaries_BT709;
            sample.SampleFormat.VideoTransferFunction=DXVA2_VideoTransFunc_709;
            sample.SampleFormat.VideoLighting=DXVA2_VideoLighting_dim;
            sample.SrcSurface=reinterpret_cast<IDirect3DSurface9*>(frame->data[3]);
            sample.SrcRect={0,0,srcW_,srcH_}; sample.DstRect=dst;
            sample.PlanarAlpha.Value=1; sample.PlanarAlpha.Fraction=0;
            hr=processor_->VideoProcessBlt(bb,&params,&sample,1,nullptr);
        }
        if (SUCCEEDED(hr)) hr=swap_->Present(nullptr,nullptr,nullptr,nullptr,0);
        SafeRelease(bb);
        hw_->devmgr->UnlockDevice(handle_,FALSE);
        if (FAILED(hr)) { error="DXVA2 VideoProcessBlt/Present="+Hr(hr); return false; }
        if(!holdFrameUntilGpuDone(frame)){error="DXVA2 event-query/frame-retain failed";return false;}
        return true;
    }
    void drain() override {
        if (pending_.empty()) return;
        IDirect3DDevice9* dev=nullptr;
        const bool locked = hw_ && hw_->devmgr && handle_ &&
            SUCCEEDED(hw_->devmgr->LockDevice(handle_,&dev,TRUE));
        for (auto& p:pending_) {
            if (locked && p.query) {
                BOOL done=FALSE;
                while (p.query->GetData(&done,sizeof(done),D3DGETDATA_FLUSH)==S_FALSE) Sleep(1);
            }
            SafeRelease(p.query); av_frame_free(&p.frame);
        }
        pending_.clear();
        if (locked) hw_->devmgr->UnlockDevice(handle_,FALSE);
    }
private:
    struct Pending { IDirect3DQuery9* query=nullptr; AVFrame* frame=nullptr; };
    AVDXVA2DeviceContext* hw_=nullptr;
    HANDLE handle_=nullptr;
    IDirect3DDevice9* device_=nullptr;
    IDirectXVideoProcessorService* vps_=nullptr;
    IDirectXVideoProcessor* processor_=nullptr;
    IDirect3DSwapChain9* swap_=nullptr;
    D3DFORMAT outputFormat_=D3DFMT_X8R8G8B8;
    int srcW_=0,srcH_=0,dstW_=0,dstH_=0;
    uint64_t frameIndex_=0;
    bool ready_=false;
    std::string error_;
    std::deque<Pending> pending_;

    bool initVideoProcessor() {
        HRESULT hr=DXVA2CreateVideoService(device_,IID_IDirectXVideoProcessorService,reinterpret_cast<void**>(&vps_));
        if (FAILED(hr)) { error_="DXVA2CreateVideoService="+Hr(hr); return false; }
        DXVA2_VideoDesc vd{}; vd.SampleWidth=srcW_; vd.SampleHeight=srcH_; vd.Format=static_cast<D3DFORMAT>(MAKEFOURCC('N','V','1','2'));
        vd.SampleFormat.SampleFormat=DXVA2_SampleProgressiveFrame;
        vd.SampleFormat.VideoChromaSubsampling=DXVA2_VideoChromaSubsampling_MPEG2;
        vd.SampleFormat.NominalRange=DXVA2_NominalRange_16_235;
        vd.SampleFormat.VideoTransferMatrix=DXVA2_VideoTransferMatrix_BT709;
        vd.SampleFormat.VideoLighting=DXVA2_VideoLighting_dim;
        vd.SampleFormat.VideoPrimaries=DXVA2_VideoPrimaries_BT709;
        vd.SampleFormat.VideoTransferFunction=DXVA2_VideoTransFunc_709;
        vd.InputSampleFreq={60,1}; vd.OutputFrameFreq={60,1};
        UINT ng=0; GUID* guids=nullptr;
        hr=vps_->GetVideoProcessorDeviceGuids(&vd,&ng,&guids);
        if (FAILED(hr) || !guids || !ng) { error_="GetVideoProcessorDeviceGuids="+Hr(hr); if(guids)CoTaskMemFree(guids); return false; }
        GUID chosen{}; bool haveProgressive=false;
        for(UINT i=0;i<ng;++i) if(IsEqualGUID(guids[i],DXVA2_VideoProcProgressiveDevice)){chosen=guids[i];haveProgressive=true;break;}
        CoTaskMemFree(guids);
        if(!haveProgressive){error_="DXVA2 driver did not expose DXVA2_VideoProcProgressiveDevice";return false;}
        UINT nf=0; D3DFORMAT* formats=nullptr;
        hr=vps_->GetVideoProcessorRenderTargets(chosen,&vd,&nf,&formats);
        if (FAILED(hr) || !formats || !nf) { error_="GetVideoProcessorRenderTargets="+Hr(hr); if(formats)CoTaskMemFree(formats); return false; }
        bool found=false;
        for(UINT i=0;i<nf;++i) if(formats[i]==D3DFMT_X8R8G8B8 || formats[i]==D3DFMT_A8R8G8B8){outputFormat_=formats[i];found=true;break;}
        CoTaskMemFree(formats);
        if(!found){error_="DXVA2 VP has no X8R8G8B8/A8R8G8B8 output format";return false;}
        DXVA2_VideoProcessorCaps caps{};
        hr=vps_->GetVideoProcessorCaps(chosen,&vd,outputFormat_,&caps);
        if(FAILED(hr)){error_="GetVideoProcessorCaps="+Hr(hr);return false;}
        {
            std::ostringstream info;
            info << "DXVA2 VP caps operations=0x" << std::hex << caps.VideoProcessorOperations
                 << std::dec << " forward_refs=" << caps.NumForwardRefSamples
                 << " backward_refs=" << caps.NumBackwardRefSamples
                 << " input_pool=" << caps.InputPool;
            Log(info.str());
        }
        if (caps.NumForwardRefSamples != 0 || caps.NumBackwardRefSamples != 0) {
            error_="DXVA2 progressive processor requests reference samples; benchmark path supplies only the current frame";
            return false;
        }
        if ((caps.VideoProcessorOperations & DXVA2_VideoProcess_YUV2RGB) == 0) {
            error_="DXVA2 processor does not advertise YUV2RGB"; return false;
        }
        // The destination is borderless-fullscreen; require stretch only when letterbox fit changes size.
        RECT monitorRect{}; GetClientRect(g_hwnd,&monitorRect);
        const RectI scaleRect=FitRect(srcW_,srcH_,std::max<LONG>(1,monitorRect.right-monitorRect.left),std::max<LONG>(1,monitorRect.bottom-monitorRect.top));
        if ((scaleRect.w!=srcW_ && (caps.VideoProcessorOperations & DXVA2_VideoProcess_StretchX)==0) ||
            (scaleRect.h!=srcH_ && (caps.VideoProcessorOperations & DXVA2_VideoProcess_StretchY)==0)) {
            error_="DXVA2 processor does not advertise required stretch operation"; return false;
        }
        hr=vps_->CreateVideoProcessor(chosen,&vd,outputFormat_,0,&processor_);
        if(FAILED(hr)){error_="CreateVideoProcessor="+Hr(hr);return false;}
        return true;
    }
    bool initSwapchain() {
        RECT rc{};GetClientRect(g_hwnd,&rc);dstW_=std::max<LONG>(1,rc.right-rc.left);dstH_=std::max<LONG>(1,rc.bottom-rc.top);
        D3DPRESENT_PARAMETERS pp{};pp.BackBufferWidth=dstW_;pp.BackBufferHeight=dstH_;pp.BackBufferFormat=outputFormat_;
        pp.BackBufferCount=kSwapBufferCount;pp.MultiSampleType=D3DMULTISAMPLE_NONE;pp.SwapEffect=D3DSWAPEFFECT_DISCARD;
        pp.hDeviceWindow=g_hwnd;pp.Windowed=TRUE;pp.PresentationInterval=D3DPRESENT_INTERVAL_IMMEDIATE;
        HRESULT hr=device_->CreateAdditionalSwapChain(&pp,&swap_);
        if(FAILED(hr)){error_="CreateAdditionalSwapChain="+Hr(hr);return false;}
        return true;
    }
    bool holdFrameUntilGpuDone(AVFrame* frame) {
        IDirect3DDevice9* dev=nullptr;
        if(FAILED(hw_->devmgr->LockDevice(handle_,&dev,TRUE)))return false;
        IDirect3DQuery9* q=nullptr;
        bool ok=SUCCEEDED(dev->CreateQuery(D3DQUERYTYPE_EVENT,&q)) && q;
        if(ok) {
            q->Issue(D3DISSUE_END);
            AVFrame* clone=av_frame_clone(frame);
            if(clone)pending_.push_back({q,clone});else {SafeRelease(q);ok=false;}
        }
        pollPending(false);
        hw_->devmgr->UnlockDevice(handle_,FALSE);
        return ok;
    }
    void pollPending(bool force) {
        while(!pending_.empty()){
            auto& p=pending_.front();BOOL done=FALSE;
            HRESULT hr=p.query->GetData(&done,sizeof(done),force?D3DGETDATA_FLUSH:0);
            if(FAILED(hr)){SafeRelease(p.query);av_frame_free(&p.frame);pending_.pop_front();continue;}
            if(hr==S_OK&&done){SafeRelease(p.query);av_frame_free(&p.frame);pending_.pop_front();continue;}
            if(force||pending_.size()>kMaxPendingGpuFrames){Sleep(0);continue;}
            break;
        }
    }
};

struct Decoder {
    AVFormatContext* fmt=nullptr;
    AVCodecContext* codec=nullptr;
    AVBufferRef* hwDevice=nullptr;
    int streamIndex=-1;
    AVHWDeviceType hwType=AV_HWDEVICE_TYPE_NONE;
    enum AVPixelFormat wantedHwFmt=AV_PIX_FMT_NONE;
    static AVPixelFormat ChooseFormat(AVCodecContext* ctx,const AVPixelFormat* fmts){
        auto* self=static_cast<Decoder*>(ctx->opaque);
        for(const AVPixelFormat* p=fmts;*p!=AV_PIX_FMT_NONE;++p)if(*p==self->wantedHwFmt)return *p;
        return AV_PIX_FMT_NONE; // Never silently benchmark software under an HW backend label.
    }
    ~Decoder(){if(codec)avcodec_free_context(&codec);if(fmt)avformat_close_input(&fmt);if(hwDevice)av_buffer_unref(&hwDevice);}
    bool open(const std::wstring& path,const std::string& backend,std::string& err){
        const AVInputFormat* input=av_find_input_format("h264");
        std::string utf8=Narrow(path);
        int ret=avformat_open_input(&fmt,utf8.c_str(),input,nullptr);
        if(ret<0){err="avformat_open_input: "+AvErr(ret);return false;}
        ret=avformat_find_stream_info(fmt,nullptr);
        if(ret<0){err="avformat_find_stream_info: "+AvErr(ret);return false;}
        const AVCodec* dec=nullptr;
        streamIndex=av_find_best_stream(fmt,AVMEDIA_TYPE_VIDEO,-1,-1,&dec,0);
        if(streamIndex<0||!dec){err="No H.264 video stream: "+AvErr(streamIndex);return false;}
        codec=avcodec_alloc_context3(dec);if(!codec){err="avcodec_alloc_context3 failed";return false;}
        ret=avcodec_parameters_to_context(codec,fmt->streams[streamIndex]->codecpar);
        if(ret<0){err="avcodec_parameters_to_context: "+AvErr(ret);return false;}
        codec->thread_count=1;codec->thread_type=FF_THREAD_SLICE;codec->extra_hw_frames=8;
        if(backend=="d3d11va"||backend=="dxva2"){
            hwType=backend=="d3d11va"?AV_HWDEVICE_TYPE_D3D11VA:AV_HWDEVICE_TYPE_DXVA2;
            wantedHwFmt=backend=="d3d11va"?AV_PIX_FMT_D3D11:AV_PIX_FMT_DXVA2_VLD;
            ret=av_hwdevice_ctx_create(&hwDevice,hwType,nullptr,nullptr,0);
            if(ret<0){err="av_hwdevice_ctx_create("+backend+"): "+AvErr(ret);return false;}
            if(backend=="d3d11va"){
                auto* devCtx=reinterpret_cast<AVHWDeviceContext*>(hwDevice->data);
                auto* d3d=static_cast<AVD3D11VADeviceContext*>(devCtx->hwctx);
                d3d->BindFlags=D3D11_BIND_DECODER|D3D11_BIND_SHADER_RESOURCE;
            }
            codec->hw_device_ctx=av_buffer_ref(hwDevice);
            codec->opaque=this;codec->get_format=&ChooseFormat;
        }
        ret=avcodec_open2(codec,dec,nullptr);
        if(ret<0){err="avcodec_open2: "+AvErr(ret);return false;}
        return true;
    }
    static std::string AvErr(int e){char b[AV_ERROR_MAX_STRING_SIZE]{};av_strerror(e,b,sizeof(b));return b;}
};

std::string Fmt(double v,int n=3){std::ostringstream o;o<<std::fixed<<std::setprecision(n)<<v;return o.str();}

struct TestResult { std::string backend,affinity; FrameStats stats; bool ok=false; std::string error; };

bool RunPass(const std::wstring& path,const std::string& backend,const std::string& affinity,
             double paceFps,TestResult& out){
    out.backend=backend;out.affinity=affinity;
    Decoder dec;std::string err;
    Log("START backend="+backend+" affinity="+affinity+" pace="+(paceFps>0?Fmt(paceFps,1)+" fps":"UNPACED"));
    SetWindowTextW(g_hwnd,Widen("N3350 H.264 benchmark | "+backend+" | CPU "+affinity).c_str());
    if(!dec.open(path,backend,err)){out.error=err;return false;}
    Log("codec=h264 context_size="+std::to_string(dec.codec->width)+"x"+std::to_string(dec.codec->height)+
        " threads="+std::to_string(dec.codec->thread_count)+" hw_device="+
        std::string(backend=="sw"?"none":(backend=="dxva2"?"DXVA2":"D3D11VA")));
    std::unique_ptr<Renderer> renderer;
    auto makeRenderer=[&](AVFrame* f)->bool{
        if(backend=="dxva2"){
            auto* d=static_cast<AVDXVA2DeviceContext*>(reinterpret_cast<AVHWDeviceContext*>(dec.hwDevice->data)->hwctx);
            auto r=std::make_unique<Dxva2Renderer>(d,f->width,f->height);
            if(!r->ready()){err=r->error();return false;}renderer=std::move(r);
        } else if(backend=="d3d11va"){
            auto* d=static_cast<AVD3D11VADeviceContext*>(reinterpret_cast<AVHWDeviceContext*>(dec.hwDevice->data)->hwctx);
            auto r=std::make_unique<D3D11Renderer>(d->device,false,f->width,f->height);
            if(!r->ready()){err=r->error();return false;}renderer=std::move(r);
        } else {
            auto r=std::make_unique<D3D11Renderer>(nullptr,true,f->width,f->height);
            if(!r->ready()){err=r->error();return false;}renderer=std::move(r);
        }
        return true;
    };

    AVPacket* pkt=av_packet_alloc();AVFrame* frame=av_frame_alloc();
    if(!pkt||!frame){err="Could not allocate AVPacket/AVFrame";if(pkt)av_packet_free(&pkt);if(frame)av_frame_free(&frame);out.error=err;return false;}
    PdhGpuEngines gpu;HighResWaiter waiter;out.stats.timerHighRes=waiter.highRes();
    CpuSnapshot cpu0;
    int64_t nextDeadline=cpu0.qpc;
    int64_t lastGpuSample=cpu0.qpc;
    int64_t lastFrameQpc=0;
    auto consume=[&]()->bool{
        for(;;){
            const int64_t t0=g_qpc.now();
            int ret=avcodec_receive_frame(dec.codec,frame);
            if(ret==AVERROR(EAGAIN)||ret==AVERROR_EOF)return true;
            if(ret<0){err="avcodec_receive_frame: "+Decoder::AvErr(ret);return false;}
            if(!renderer){
                Log("decoded_frame="+std::to_string(frame->width)+"x"+std::to_string(frame->height)+
                    " format="+(av_get_pix_fmt_name(static_cast<AVPixelFormat>(frame->format))?
                    av_get_pix_fmt_name(static_cast<AVPixelFormat>(frame->format)):"unknown"));
                if(!makeRenderer(frame))return false;
            }
            if(!renderer->present(frame,err))return false;
            const int64_t t1=g_qpc.now();
            const double thisFrameMs=g_qpc.ms(t1-t0);
            if (out.stats.frames == 0) out.stats.firstFrameMs=thisFrameMs; // includes one-time renderer/shader/swapchain setup
            else out.stats.frameMs.push_back(thisFrameMs);
            ++out.stats.frames;
            if(out.stats.frames%120==0) Log("progress backend="+backend+" affinity="+affinity+" frames="+std::to_string(out.stats.frames));
            if(paceFps>0.0){
                const int64_t period=g_qpc.fromMs(1000.0/paceFps);
                nextDeadline+=period;
                if(t1>nextDeadline)++out.stats.misses;
                else waiter.waitUntil(nextDeadline);
            }
            if(lastFrameQpc) out.stats.frameIntervalMs.push_back(g_qpc.ms(t1-lastFrameQpc));
            lastFrameQpc=t1;
            if(t1-lastGpuSample>=g_qpc.fromMs(0.25*1000.0)){gpu.sample();lastGpuSample=t1;}
            av_frame_unref(frame);
            if(!PumpMessages())return false;
        }
    };
    int ret=0;
    while(!g_quit.load()&&(ret=av_read_frame(dec.fmt,pkt))>=0){
        if(pkt->stream_index==dec.streamIndex){
            int sr=avcodec_send_packet(dec.codec,pkt);
            if(sr==AVERROR(EAGAIN)){
                if(!consume()) { av_packet_unref(pkt); break; }
                sr=avcodec_send_packet(dec.codec,pkt);
            }
            // Pojedyncza uszkodzona AU nie może zabić całego biegu — pomijamy ją.
            if(sr<0){
                if(err.empty()) Log("skip invalid packet: "+Decoder::AvErr(sr));
                av_packet_unref(pkt);
                continue;
            }
            if(!consume())break;
        }
        av_packet_unref(pkt);
    }
    if(ret<0 && ret!=AVERROR_EOF && err.empty() && !g_quit.load())
        err="av_read_frame: "+Decoder::AvErr(ret);
    if(err.empty()&&!g_quit.load()){
        int fr=avcodec_send_packet(dec.codec,nullptr);
        if(fr==AVERROR(EAGAIN)){ if(!consume()) fr=AVERROR_EXTERNAL; else fr=avcodec_send_packet(dec.codec,nullptr); }
        if(fr<0&&fr!=AVERROR_EOF) err="decoder flush send: "+Decoder::AvErr(fr);
        else if(!consume()&&err.empty())err="flush failed";
    }
    if(renderer)renderer->drain();
    const CpuSnapshot cpu1;
    if(cpu1.qpc>cpu0.qpc)out.stats.wallSeconds=static_cast<double>(cpu1.qpc-cpu0.qpc)/g_qpc.freq.QuadPart;
    const uint64_t process100=FileTime100ns(cpu1.processKernel,cpu0.processKernel)+FileTime100ns(cpu1.processUser,cpu0.processUser);
    const uint64_t thread100=FileTime100ns(cpu1.threadKernel,cpu0.threadKernel)+FileTime100ns(cpu1.threadUser,cpu0.threadUser);
    const double processCpuSeconds=process100/10000000.0;
    const double threadCpuSeconds=thread100/10000000.0;
    if(out.stats.wallSeconds>0){
        out.stats.processCpuPctOneCore=100.0*processCpuSeconds/out.stats.wallSeconds;
        out.stats.processCpuPctWholeMachine=out.stats.processCpuPctOneCore/static_cast<double>(std::max(1u,g_logicalProcessors));
        out.stats.threadCpuPctOneCore=100.0*threadCpuSeconds/out.stats.wallSeconds;
    }
    out.stats.cpuCyclesPerFrame=out.stats.frames?static_cast<double>(cpu1.threadCycles-cpu0.threadCycles)/out.stats.frames:0.0;
    out.stats.decodeRenderCpuMs=out.stats.frames?1000.0*processCpuSeconds/out.stats.frames:0.0;
    out.stats.gpuCounterAvailable=gpu.available;
    out.stats.gpuVideoDecodeAvg=gpu.avg(gpu.decodeSum);out.stats.gpuVideoDecodeMax=gpu.decodeMax;
    out.stats.gpuVideoProcAvg=gpu.avg(gpu.videoProcSum);out.stats.gpuVideoProcMax=gpu.videoProcMax;
    out.stats.gpu3DAvg=gpu.avg(gpu.threeDSum);out.stats.gpu3DMax=gpu.threeDMax;
    out.stats.gpuCopyAvg=gpu.avg(gpu.copySum);out.stats.gpuCopyMax=gpu.copyMax;
    av_packet_free(&pkt);av_frame_free(&frame);
    if(renderer)renderer.reset();
    if(!err.empty()){out.error=err;return false;}
    if(g_quit.load()){out.error="cancelled by ESC";return false;}
    if(out.stats.frames==0){out.error="decoder produced zero frames";return false;}
    out.ok=true;return true;
}

void LogResult(const TestResult& r,double pace){
    Log("\n============================================================");
    Log("TEST backend="+r.backend+" affinity="+r.affinity+" pace="+(pace>0?Fmt(pace,1)+" fps":"UNPACED"));
    if(!r.ok){Log("RESULT=FAILED reason="+r.error);return;}
    const auto& s=r.stats;
    const double fps=s.wallSeconds>0?s.frames/s.wallSeconds:0.0;
    Log("frames="+std::to_string(s.frames)+" steady_timed_frames="+std::to_string(s.frameMs.size())+" wall_s="+Fmt(s.wallSeconds)+" actual_fps="+Fmt(fps));
    Log("first_frame_receive+renderer_init+present_ms="+Fmt(s.firstFrameMs));
    Log("steady_receive+render_ms p50="+Fmt(Percentile(s.frameMs,0.50))+" p95="+Fmt(Percentile(s.frameMs,0.95))+" p99="+Fmt(Percentile(s.frameMs,0.99))+" max="+Fmt(s.frameMs.empty()?0:*std::max_element(s.frameMs.begin(),s.frameMs.end())));
    Log("present_interval_ms p50="+Fmt(Percentile(s.frameIntervalMs,0.50))+" p95="+Fmt(Percentile(s.frameIntervalMs,0.95))+" p99="+Fmt(Percentile(s.frameIntervalMs,0.99)));
    Log("deadline_misses="+std::to_string(s.misses)+" timer_high_resolution="+(s.timerHighRes?"yes":"no/fallback"));
    Log("process_cpu_ms_per_frame="+Fmt(s.decodeRenderCpuMs)+" process_cpu_pct_one_core="+Fmt(s.processCpuPctOneCore)+" process_cpu_pct_machine_total="+Fmt(s.processCpuPctWholeMachine));
    Log("main_thread_cpu_pct_one_core="+Fmt(s.threadCpuPctOneCore)+" main_thread_cycles_per_frame="+Fmt(s.cpuCyclesPerFrame,0));
    if(s.gpuCounterAvailable){
        Log("GPU_engine_util_avg/max_sum_pct VideoDecode="+Fmt(s.gpuVideoDecodeAvg)+"/"+Fmt(s.gpuVideoDecodeMax)+
            " VideoProcessing="+Fmt(s.gpuVideoProcAvg)+"/"+Fmt(s.gpuVideoProcMax)+
            " 3D="+Fmt(s.gpu3DAvg)+"/"+Fmt(s.gpu3DMax)+" Copy="+Fmt(s.gpuCopyAvg)+"/"+Fmt(s.gpuCopyMax));
    } else Log("GPU_engine_util=unavailable (no matching PDH GPU Engine counters for this PID)");
}

} // namespace

int wmain(int argc,wchar_t** argv){
    const bool dpiAware=EnableDpiAwareness(); // must precede the file dialog and every HWND
    const HRESULT coHr=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    const bool coInitialized=(coHr==S_OK||coHr==S_FALSE);
    SetConsoleOutputCP(CP_UTF8);
    av_log_set_level(AV_LOG_WARNING);
    auto parsed=ParseArgs(argc,argv);if(!parsed)return 2;
    Options opt=*parsed;
    if(opt.file.empty())opt.file=BrowseFor264();
    if(opt.file.empty()){std::wcerr<<L"No .264 file selected.\n";return 2;}
    g_log.open(std::filesystem::path(opt.logPath),std::ios::out|std::ios::app);
    if(!g_log){std::wcerr<<L"Cannot open log file.\n";return 2;}
    Log("N3350 H.264 benchmark | " + Narrow(opt.file));
    Log("DPI awareness="+(dpiAware?std::string("Per-Monitor V2 / system-aware enabled"):std::string("SetProcessDpiAwarenessContext unavailable/failed; inspect actual window DPI")));
    Log("FFmpeg="+std::string(av_version_info()));
    SYSTEM_INFO si{};GetSystemInfo(&si);g_logicalProcessors=static_cast<unsigned>(std::max<DWORD>(1,si.dwNumberOfProcessors));
    Log("OS logical_processor_count="+std::to_string(g_logicalProcessors)+" (requested core0/core1 tests; process affinity masks all process threads)");
    Log("Present policy: DXGI Present(0,0) / D3D9 D3DPRESENT_INTERVAL_IMMEDIATE; WS_POPUP non-topmost; aspect-fit letterbox.");
    if(!CreateBorderlessWindow()){Log("Failed to create borderless window");return 3;}
    using GetDpiFn=UINT(WINAPI*)(HWND);auto getDpi=reinterpret_cast<GetDpiFn>(GetProcAddress(GetModuleHandleW(L"user32.dll"),"GetDpiForWindow"));
    RECT rc{};GetClientRect(g_hwnd,&rc);
    Log("window_client_px="+std::to_string(rc.right-rc.left)+"x"+std::to_string(rc.bottom-rc.top)+" dpi="+std::to_string(getDpi?getDpi(g_hwnd):96));
    Log("NOTE: process-wide CPU affinity changes are applied per pass; FFmpeg decoder thread_count=1.");
    Log("NOTE: frame percentiles exclude the first frame's one-time renderer initialization; process CPU/frame includes the whole measured pass.");
    std::vector<std::string> backends;
    if(opt.backend=="all")backends={"sw","dxva2","d3d11va"};else backends={opt.backend};
    std::vector<std::string> affinities;
    if(opt.affinity=="both")affinities={"0","1"};else affinities={opt.affinity};
    for(const auto& core:affinities){
        if(g_quit.load())break;
        if(core!="all"){
            const unsigned cpu=static_cast<unsigned>(std::stoi(core));
            AffinityScope scope;
            if(!scope.setCore(cpu)){Log("SKIP affinity core "+core+" (SetProcessAffinityMask failed or core unavailable)");continue;}
            Log("\n################ CPU CORE "+core+" ################");
            for(const auto& be:backends){
                if(g_quit.load())break;
                TestResult r;bool ok=RunPass(opt.file,be,core,opt.paceFps,r);if(!ok&&!r.ok&&r.error.empty())r.error="cancelled";
                LogResult(r,opt.paceFps);
            }
            // scope restores prior process mask at end of this block
        }else{
            Log("\n################ ALL ALLOWED CORES ################");
            for(const auto& be:backends){if(g_quit.load())break;TestResult r;RunPass(opt.file,be,"all",opt.paceFps,r);LogResult(r,opt.paceFps);}
        }
    }
    Log("\nBenchmark finished. ESC closes the fullscreen window.");
    if(g_hwnd)DestroyWindow(g_hwnd);
    g_hwnd=nullptr;
    if(coInitialized)CoUninitialize();
    return 0;
}
