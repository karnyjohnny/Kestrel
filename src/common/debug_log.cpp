#include "common/debug_log.h"

#include <filesystem>
#include <fstream>
#include <unordered_map>

namespace kobuz {

DebugLog* DebugLog::instance_ = nullptr;

struct DebugLog::Impl {
    std::filesystem::path directory;
    std::unordered_map<std::string, std::ofstream> files;

    explicit Impl(std::string_view dir) : directory(dir) {
        std::error_code error;
        std::filesystem::create_directories(directory, error);
    }

    std::ofstream& file(std::string_view sink) {
        const std::string key(sink);
        auto it = files.find(key);
        if (it == files.end()) {
            auto stream = std::ofstream(directory / (key + ".log"), std::ios::app);
            it = files.emplace(key, std::move(stream)).first;
        }
        return it->second;
    }
};

DebugLog::DebugLog(std::string_view directory)
    : impl_(std::make_unique<Impl>(directory)),
      origin_(std::chrono::steady_clock::now()),
      last_(origin_) {
    instance_ = this;
}

DebugLog::~DebugLog() {
    if (instance_ == this) instance_ = nullptr;
}

void DebugLog::write(std::string_view sink, std::string_view message) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto now = std::chrono::steady_clock::now();
    const auto total = std::chrono::duration_cast<std::chrono::microseconds>(now - origin_).count();
    const auto delta = std::chrono::duration_cast<std::chrono::microseconds>(now - last_).count();
    last_ = now;
    const auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(
                           now.time_since_epoch()).count() % 1000000;
    auto& output = impl_->file(sink);
    output << total << ',' << nanos << ',' << delta << ' ' << message << '\n';
    output.flush();
}

}  // namespace kobuz
