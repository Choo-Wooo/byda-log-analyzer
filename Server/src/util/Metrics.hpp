/**
 * @file Metrics.hpp
 * @brief Process-wide operational counters (guideline 33: a service must be observable).
 * Every field is an atomic counter written by session threads and read by the
 * accept loop, so no lock is needed and no reader can block a session.
 */
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>

namespace byda {

/// @brief Lock-free operational counters exposed in the periodic metrics log line.
class ServerMetrics {
public:
    void onAccepted() noexcept { _sessionsAccepted.fetch_add(1, std::memory_order_relaxed);
                                 _sessionsActive.fetch_add(1, std::memory_order_relaxed); }
    void onSessionEnd() noexcept { _sessionsActive.fetch_sub(1, std::memory_order_relaxed); }
    void onRejected() noexcept { _sessionsRejected.fetch_add(1, std::memory_order_relaxed); }
    void onBytes(std::uint64_t n) noexcept { _bytesReceived.fetch_add(n, std::memory_order_relaxed); }

    void onRunCompleted(std::uint64_t anomalies) noexcept {
        _runsCompleted.fetch_add(1, std::memory_order_relaxed);
        _anomalyLines.fetch_add(anomalies, std::memory_order_relaxed);
        // release: pairs with the acquire in snapshot(), so a reader that sees the
        // timestamp also sees the counters updated above.
        _lastSuccessEpochSec.store(nowEpochSec(), std::memory_order_release);
    }
    void onRunFailed() noexcept { _runsFailed.fetch_add(1, std::memory_order_relaxed); }
    void onDbFailure() noexcept { _dbFailures.fetch_add(1, std::memory_order_relaxed); }
    void onDroppedPatterns(std::uint64_t n) noexcept {
        _droppedPatterns.fetch_add(n, std::memory_order_relaxed);
    }

    std::uint64_t activeSessions() const noexcept {
        return _sessionsActive.load(std::memory_order_relaxed);
    }

    /// @brief One line, greppable, stable key=value order.
    std::string snapshot() const {
        const std::int64_t last = _lastSuccessEpochSec.load(std::memory_order_acquire);
        std::string s;
        s += "active="        + std::to_string(_sessionsActive.load(std::memory_order_relaxed));
        s += " accepted="     + std::to_string(_sessionsAccepted.load(std::memory_order_relaxed));
        s += " rejected="     + std::to_string(_sessionsRejected.load(std::memory_order_relaxed));
        s += " completed="    + std::to_string(_runsCompleted.load(std::memory_order_relaxed));
        s += " failed="       + std::to_string(_runsFailed.load(std::memory_order_relaxed));
        s += " db_failures="  + std::to_string(_dbFailures.load(std::memory_order_relaxed));
        s += " bytes="        + std::to_string(_bytesReceived.load(std::memory_order_relaxed));
        s += " anomaly_lines="    + std::to_string(_anomalyLines.load(std::memory_order_relaxed));
        s += " dropped_patterns=" + std::to_string(_droppedPatterns.load(std::memory_order_relaxed));
        s += " last_success_age_s=" +
             (last == 0 ? std::string("never") : std::to_string(nowEpochSec() - last));
        return s;
    }

private:
    static std::int64_t nowEpochSec() noexcept {
        return std::chrono::duration_cast<std::chrono::seconds>(
                   std::chrono::system_clock::now().time_since_epoch()).count();
    }

    std::atomic<std::uint64_t> _sessionsAccepted{0};
    std::atomic<std::uint64_t> _sessionsRejected{0};
    std::atomic<std::uint64_t> _sessionsActive{0};
    std::atomic<std::uint64_t> _runsCompleted{0};
    std::atomic<std::uint64_t> _runsFailed{0};
    std::atomic<std::uint64_t> _dbFailures{0};
    std::atomic<std::uint64_t> _bytesReceived{0};
    std::atomic<std::uint64_t> _anomalyLines{0};
    std::atomic<std::uint64_t> _droppedPatterns{0};
    std::atomic<std::int64_t>  _lastSuccessEpochSec{0};
};

} // namespace byda
