#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

namespace byda {

/// @brief Severity levels, ordered from most to least verbose.
enum class log_level { debug, info, warn, error };

const char* toString(log_level lv) noexcept;
bool parseLogLevel(const std::string& text, log_level& out) noexcept;

/**
 * @brief Startup contract for the logger (guideline 19-21): the caller states the sinks,
 * the level, and the retention policy once, explicitly, before anything logs.
 */
struct logger_config {
    std::string   filePath;                       // empty -> no file sink
    log_level      level        = log_level::info;
    bool          toStderr     = true;
    bool          async        = true;            // off-load formatting I/O to a writer thread
    std::uint64_t maxFileBytes = 64ull * 1024 * 1024;
    int           maxFiles     = 5;               // path, path.1 ... path.(maxFiles-1)
};

/**
 * @brief Thread-safe logger with two-axis tagging (module + event), millisecond
 * timestamps, thread ids, size-based rotation with retention, and an explicit
 * initialize()/shutdown() lifecycle.
 *
 * Line format:
 *   2026-08-30T15:04:05.123Z [INFO ] [t:1a2b] [net/upload_begin] message
 */
class Logger {
public:
    static Logger& instance();

    bool initialize(const logger_config& cfg);
    void shutdown() noexcept;                     // flushes and stops the writer thread

    void setLevel(log_level lv) noexcept { _level.store(lv, std::memory_order_relaxed); }
    log_level level() const noexcept { return _level.load(std::memory_order_relaxed); }
    void setStderr(bool on) noexcept { _stderr.store(on, std::memory_order_relaxed); }
    bool openFile(const std::string& path);       // convenience: file sink only

    void log(log_level lv, std::string_view module, std::string_view event,
             const std::string& msg);

    void debug(std::string_view m, std::string_view e, const std::string& msg) { log(log_level::debug, m, e, msg); }
    void info (std::string_view m, std::string_view e, const std::string& msg) { log(log_level::info,  m, e, msg); }
    void warn (std::string_view m, std::string_view e, const std::string& msg) { log(log_level::warn,  m, e, msg); }
    void error(std::string_view m, std::string_view e, const std::string& msg) { log(log_level::error, m, e, msg); }

    /// @brief Untagged convenience overloads for call sites where a tag adds nothing.
    void debug(const std::string& msg) { log(log_level::debug, "app", "-", msg); }
    void info (const std::string& msg) { log(log_level::info,  "app", "-", msg); }
    void warn (const std::string& msg) { log(log_level::warn,  "app", "-", msg); }
    void error(const std::string& msg) { log(log_level::error, "app", "-", msg); }

    /// @brief Rate limiting for repeated corrupt-line reports (design doc 3.6).
    bool allowSample(std::size_t bucket, std::uint64_t limit);

    /**
     * @brief Records dropped because the async queue was full: a real symptom, so it is
     * observable instead of silent.
     */
    std::uint64_t droppedRecords() const noexcept {
        return _dropped.load(std::memory_order_relaxed);
    }

private:
    Logger() = default;
    ~Logger();
    Logger(const Logger&)            = delete;
    Logger& operator=(const Logger&) = delete;

    void writerMain();
    void emit(const std::string& line);           // sink write, holds _sinkMu
    void rotateIfNeeded();                        // caller holds _sinkMu

    static constexpr std::size_t MAX_QUEUED_RECORDS = 8192;
    static constexpr std::size_t SAMPLE_BUCKET_COUNT = 16;

    std::atomic<log_level> _level{log_level::info};
    std::atomic<bool>     _stderr{true};

    std::mutex    _sinkMu;
    std::ofstream _file;
    std::string   _filePath;
    std::uint64_t _fileBytes    = 0;
    std::uint64_t _maxFileBytes = 0;
    int           _maxFiles     = 1;

    std::mutex              _queueMu;
    std::condition_variable _queueCv;
    std::deque<std::string> _queue;
    std::thread             _writer;
    bool                    _running = false;
    bool                    _stopping = false;
    std::atomic<std::uint64_t> _dropped{0};

    std::mutex    _sampleMu;
    std::uint64_t _counters[SAMPLE_BUCKET_COUNT]{};
};

std::string nowIso8601Utc();          // second resolution, used for DB timestamps
std::string nowIso8601UtcMillis();    // millisecond resolution, used for log lines

} // namespace byda
