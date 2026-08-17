#ifndef BYDA_LOGGER_HPP
#define BYDA_LOGGER_HPP

#include <cstdio>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>

namespace byda {

enum class LogLevel { Debug, Info, Warn, Error };

// Thread-safe, allocation-light logger. Writes to stderr and/or a file.
class Logger {
public:
    static Logger& instance();

    void setLevel(LogLevel lv) noexcept { level_ = lv; }
    bool openFile(const std::string& path);   // false if not writable
    void setStderr(bool on) noexcept { stderr_ = on; }

    void log(LogLevel lv, const std::string& msg);

    void debug(const std::string& m) { log(LogLevel::Debug, m); }
    void info (const std::string& m) { log(LogLevel::Info,  m); }
    void warn (const std::string& m) { log(LogLevel::Warn,  m); }
    void error(const std::string& m) { log(LogLevel::Error, m); }

    // Rate limiting for repeated corrupt-line reports (design doc 3.6).
    bool allowSample(std::size_t bucket, std::uint64_t limit);

private:
    Logger() = default;

    std::mutex    mu_;
    std::ofstream file_;
    LogLevel      level_  = LogLevel::Info;
    bool          stderr_ = true;
    std::uint64_t counters_[16]{};
};

std::string nowIso8601Utc();

} // namespace byda
#endif
