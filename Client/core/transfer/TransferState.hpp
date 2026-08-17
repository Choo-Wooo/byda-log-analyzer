#ifndef BYDA_TRANSFER_STATE_HPP
#define BYDA_TRANSFER_STATE_HPP

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace byda {

enum class Phase { Idle, Connecting, Uploading, Analyzing, Downloading, Done, Failed, Cancelled };

const char* toString(Phase p) noexcept;

// Everything the UI needs, published as atomics so the render thread never blocks.
struct TransferState {
    std::atomic<Phase>         phase{Phase::Idle};
    std::atomic<std::uint64_t> bytesSent{0};
    std::atomic<std::uint64_t> bytesTotal{0};
    std::atomic<std::uint64_t> csvReceived{0};
    std::atomic<std::uint64_t> csvTotal{0};
    std::atomic<std::uint64_t> serverLines{0};
    std::atomic<std::uint64_t> serverAnomalies{0};
    std::atomic<std::uint64_t> elapsedMs{0};
    std::atomic<bool>          cancelRequested{false};

    void log(const std::string& msg);
    std::vector<std::string> snapshotLog() const;

    std::string lastError() const;
    void setLastError(const std::string& e);

    void reset();

private:
    static constexpr std::size_t kMaxLogLines = 500;
    mutable std::mutex      mu_;
    std::deque<std::string> messages_;
    std::string             lastError_;
};

} // namespace byda
#endif
