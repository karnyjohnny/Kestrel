// Debug telemetry w formacie zgodnym z probe_kit/telemetry_dump:
//   t_us,t_ns,dt_us <message>
// Kazdy sink to osobny plik, zapis strumieniowy (bez buforowania calosci).
#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>

namespace kobuz {

class DebugLog {
public:
    explicit DebugLog(std::string_view directory);
    ~DebugLog();
    DebugLog(const DebugLog&) = delete;
    DebugLog& operator=(const DebugLog&) = delete;

    void write(std::string_view sink, std::string_view message);
    static DebugLog* instance() noexcept { return instance_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::mutex mutex_;
    std::chrono::steady_clock::time_point origin_;
    std::chrono::steady_clock::time_point last_;
    static DebugLog* instance_;
};

// Makro wygody: KLOG("signaling", "PLAY status=" << status)
#define KLOG(sink, message)                                                        \
    do {                                                                           \
        if (kobuz::DebugLog::instance() != nullptr) {                              \
            std::ostringstream klog_stream__;                                       \
            klog_stream__ << message;                                               \
            kobuz::DebugLog::instance()->write(sink, klog_stream__.str());           \
        }                                                                           \
    } while (0)

}  // namespace kobuz
