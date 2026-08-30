#pragma once
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace byda {

/// @brief Lifecycle of one transfer, as shown to the user.
enum class phase { idle, connecting, uploading, analyzing, downloading, done, failed, cancelled };

const char* toString(phase p) noexcept;

/// @brief Everything the UI needs, published as atomics so the render thread never blocks.
struct TransferState {
    std::atomic<phase>         _phase{phase::idle};
    std::atomic<std::uint64_t> _bytesSent{0};
    std::atomic<std::uint64_t> _bytesTotal{0};
    std::atomic<std::uint64_t> _csvReceived{0};
    std::atomic<std::uint64_t> _csvTotal{0};
    std::atomic<std::uint64_t> _serverLines{0};
    std::atomic<std::uint64_t> _serverAnomalies{0};
    std::atomic<std::uint64_t> _elapsedMs{0};
    std::atomic<bool>          _cancelRequested{false};

    void log(const std::string& msg);
    std::vector<std::string> snapshotLog() const;

    std::string lastError() const;
    void setLastError(const std::string& e);

    void reset();

private:
    static constexpr std::size_t MAX_LOG_LINES = 500;
    mutable std::mutex      _mu;
    std::deque<std::string> _messages;
    std::string             _lastError;
};

} // namespace byda
