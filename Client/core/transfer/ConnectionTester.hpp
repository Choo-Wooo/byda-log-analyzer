/**
 * @file ConnectionTester.hpp
 * @brief Lightweight, non-blocking reachability probe used by the "Connect" button.
 * A bare TCP connect (then immediate close) is enough to prove the server is
 * reachable; the server logs such probes at debug level instead of warning.
 */
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace byda {

/// @brief Background reachability probe backing the GUI 'Connect' button.
class ConnectionTester {
public:
    static constexpr int DEFAULT_PROBE_TIMEOUT_MS = 3000;

    enum class connection_status { idle, testing, ok, failed };

    ConnectionTester() = default;
    ~ConnectionTester();                       // joins the worker (RAII)

    ConnectionTester(const ConnectionTester&)            = delete;
    ConnectionTester& operator=(const ConnectionTester&) = delete;

    /// @brief Returns false if a probe is already in flight. Never blocks.
    bool start(const std::string& host, std::uint16_t port,
               int timeoutMs = DEFAULT_PROBE_TIMEOUT_MS);

    /**
     * @brief Aborts an in-flight probe. Safe to call from any thread; the probe returns
     * within one poll slice instead of waiting out the connect timeout.
     */
    void cancel() noexcept { _cancel.store(true, std::memory_order_release); }

    connection_status status() const noexcept { return _status.load(std::memory_order_acquire); }
    bool   busy()   const noexcept { return status() == connection_status::testing; }

    std::string message() const;               // human readable result
    std::uint64_t latencyMs() const noexcept { return _latencyMs.load(std::memory_order_relaxed); }

private:
    void probe(std::string host, std::uint16_t port, int timeoutMs);

    std::atomic<connection_status>        _status{connection_status::idle};
    std::atomic<bool>          _cancel{false};
    std::atomic<std::uint64_t> _latencyMs{0};
    std::thread                _worker;
    mutable std::mutex         _mu;
    std::string                _message;
};

} // namespace byda
