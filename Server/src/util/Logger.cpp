#include "Logger.hpp"

#include <array>
#include <chrono>
#include <ctime>

namespace byda {

Logger& Logger::instance() {
    static Logger inst;               // function-local static: no manual allocation
    return inst;
}

bool Logger::openFile(const std::string& path) {
    std::lock_guard<std::mutex> lk(mu_);
    file_.open(path, std::ios::app);
    return static_cast<bool>(file_);
}

namespace {
const char* levelName(LogLevel lv) noexcept {
    switch (lv) {
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info:  return "INFO ";
        case LogLevel::Warn:  return "WARN ";
        default:              return "ERROR";
    }
}
} // namespace

std::string nowIso8601Utc() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tmv{};
    ::gmtime_r(&t, &tmv);
    std::array<char, 32> buf{};
    const std::size_t n = std::strftime(buf.data(), buf.size(), "%Y-%m-%dT%H:%M:%SZ", &tmv);
    return std::string(buf.data(), n);
}

void Logger::log(LogLevel lv, const std::string& msg) {
    if (static_cast<int>(lv) < static_cast<int>(level_)) return;
    const std::string line = nowIso8601Utc() + " [" + levelName(lv) + "] " + msg + "\n";
    std::lock_guard<std::mutex> lk(mu_);
    if (stderr_) { std::fwrite(line.data(), 1, line.size(), stderr); std::fflush(stderr); }
    if (file_)   { file_ << line; file_.flush(); }
}

bool Logger::allowSample(std::size_t bucket, std::uint64_t limit) {
    if (bucket >= 16) return false;
    std::lock_guard<std::mutex> lk(mu_);
    return ++counters_[bucket] <= limit;
}

} // namespace byda
