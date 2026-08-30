#include "Logger.hpp"

#include <array>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <functional>
#include <sstream>

namespace byda {
namespace {

constexpr char LEVEL_NAME_DEBUG[] = "DEBUG";

std::string threadTag() {
    // Cached per thread: formatting an id on every line would dominate the cost.
    static thread_local std::string tag = [] {
        const std::size_t h = std::hash<std::thread::id>{}(std::this_thread::get_id());
        std::array<char, 16> buf{};
        std::snprintf(buf.data(), buf.size(), "%04x", static_cast<unsigned>(h & 0xFFFFu));
        return std::string(buf.data());
    }();
    return tag;
}

} // namespace

const char* toString(log_level lv) noexcept {
    switch (lv) {
        case log_level::debug: return LEVEL_NAME_DEBUG;
        case log_level::info:  return "INFO ";
        case log_level::warn:  return "WARN ";
        default:              return "ERROR";
    }
}

bool parseLogLevel(const std::string& text, log_level& out) noexcept {
    if (text == "debug") { out = log_level::debug; return true; }
    if (text == "info")  { out = log_level::info;  return true; }
    if (text == "warn")  { out = log_level::warn;  return true; }
    if (text == "error") { out = log_level::error; return true; }
    return false;
}

Logger& Logger::instance() {
    static Logger inst;               // function-local static: no manual allocation
    return inst;
}

Logger::~Logger() { shutdown(); }

std::string nowIso8601Utc() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tmv{};
    ::gmtime_r(&t, &tmv);
    std::array<char, 32> buf{};
    const std::size_t n = std::strftime(buf.data(), buf.size(), "%Y-%m-%dT%H:%M:%SZ", &tmv);
    return std::string(buf.data(), n);
}

std::string nowIso8601UtcMillis() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        now.time_since_epoch()).count() % 1000;
    std::tm tmv{};
    ::gmtime_r(&t, &tmv);
    std::array<char, 40> buf{};
    const std::size_t n = std::strftime(buf.data(), buf.size(), "%Y-%m-%dT%H:%M:%S", &tmv);
    std::array<char, 8> frac{};
    std::snprintf(frac.data(), frac.size(), ".%03dZ", static_cast<int>(ms));
    return std::string(buf.data(), n) + frac.data();
}

bool Logger::initialize(const logger_config& cfg) {
    shutdown();                                   // idempotent re-initialization

    _level.store(cfg.level, std::memory_order_relaxed);
    _stderr.store(cfg.toStderr, std::memory_order_relaxed);

    bool fileOk = true;
    {
        std::lock_guard<std::mutex> lk(_sinkMu);
        _maxFileBytes = cfg.maxFileBytes;
        _maxFiles     = (cfg.maxFiles > 0) ? cfg.maxFiles : 1;
        _filePath     = cfg.filePath;
        _fileBytes    = 0;
        if (!_filePath.empty()) {
            _file.open(_filePath, std::ios::app);
            fileOk = static_cast<bool>(_file);
            if (fileOk) _fileBytes = static_cast<std::uint64_t>(_file.tellp());
        }
    }

    if (cfg.async) {
        std::lock_guard<std::mutex> lk(_queueMu);
        _stopping = false;
        _running  = true;
        _writer   = std::thread(&Logger::writerMain, this);
    }
    return fileOk;
}

void Logger::shutdown() noexcept {
    try {
        bool joinNeeded = false;
        {
            std::lock_guard<std::mutex> lk(_queueMu);
            if (_running) { _stopping = true; joinNeeded = true; }
        }
        if (joinNeeded) {
            _queueCv.notify_all();
            if (_writer.joinable()) _writer.join();
            std::lock_guard<std::mutex> lk(_queueMu);
            _running = false;
        }
        // Drain anything the writer did not get to, synchronously.
        std::deque<std::string> rest;
        {
            std::lock_guard<std::mutex> lk(_queueMu);
            rest.swap(_queue);
        }
        for (const std::string& l : rest) emit(l);

        std::lock_guard<std::mutex> lk(_sinkMu);
        if (_file.is_open()) { _file.flush(); _file.close(); }
    } catch (...) {
        // shutdown() is called from a destructor: never propagate.
    }
}

bool Logger::openFile(const std::string& path) {
    std::lock_guard<std::mutex> lk(_sinkMu);
    _filePath = path;
    _file.open(path, std::ios::app);
    if (!_file) return false;
    _fileBytes = static_cast<std::uint64_t>(_file.tellp());
    if (_maxFileBytes == 0) _maxFileBytes = 64ull * 1024 * 1024;
    if (_maxFiles < 1)      _maxFiles = 5;
    return true;
}

void Logger::rotateIfNeeded() {
    if (_filePath.empty() || _maxFileBytes == 0 || _fileBytes < _maxFileBytes) return;

    _file.flush();
    _file.close();
    // Retention: path.(n-1) is dropped, everything else shifts up by one.
    for (int i = _maxFiles - 1; i >= 1; --i) {
        const std::string from = (i == 1) ? _filePath : _filePath + "." + std::to_string(i - 1);
        const std::string to   = _filePath + "." + std::to_string(i);
        std::remove(to.c_str());
        std::rename(from.c_str(), to.c_str());
    }
    _file.open(_filePath, std::ios::trunc);
    _fileBytes = 0;
}

void Logger::emit(const std::string& line) {
    std::lock_guard<std::mutex> lk(_sinkMu);
    if (_stderr.load(std::memory_order_relaxed)) {
        std::fwrite(line.data(), 1, line.size(), stderr);
        std::fflush(stderr);
    }
    if (_file.is_open()) {
        _file << line;
        _file.flush();
        _fileBytes += line.size();
        rotateIfNeeded();
    }
}

void Logger::writerMain() {
    std::deque<std::string> batch;
    while (true) {
        {
            std::unique_lock<std::mutex> lk(_queueMu);
            _queueCv.wait(lk, [this] { return !_queue.empty() || _stopping; });
            if (_queue.empty() && _stopping) return;
            batch.swap(_queue);
        }
        for (const std::string& l : batch) emit(l);
        batch.clear();
    }
}

void Logger::log(log_level lv, std::string_view module, std::string_view event,
                 const std::string& msg) {
    if (static_cast<int>(lv) < static_cast<int>(_level.load(std::memory_order_relaxed))) return;

    std::string line;
    line.reserve(msg.size() + 96);
    line += nowIso8601UtcMillis();
    line += " [";
    line += toString(lv);
    line += "] [t:";
    line += threadTag();
    line += "] [";
    line.append(module.data(), module.size());
    line += '/';
    line.append(event.data(), event.size());
    line += "] ";
    line += msg;
    line += '\n';

    {
        std::unique_lock<std::mutex> lk(_queueMu);
        if (_running) {
            if (_queue.size() >= MAX_QUEUED_RECORDS) {
                _dropped.fetch_add(1, std::memory_order_relaxed);
                return;                            // bounded queue: never grow without limit
            }
            _queue.push_back(std::move(line));
            lk.unlock();
            _queueCv.notify_one();
            return;
        }
    }
    emit(line);                                    // synchronous fallback
}

bool Logger::allowSample(std::size_t bucket, std::uint64_t limit) {
    if (bucket >= SAMPLE_BUCKET_COUNT) return false;
    std::lock_guard<std::mutex> lk(_sampleMu);
    return ++_counters[bucket] <= limit;
}

} // namespace byda
