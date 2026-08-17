// Lightweight, non-blocking reachability probe used by the "Connect" button.
// A bare TCP connect (then immediate close) is enough to prove the server is
// reachable; the server logs such probes at debug level instead of warning.
#ifndef BYDA_CONNECTION_TESTER_HPP
#define BYDA_CONNECTION_TESTER_HPP

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace byda {

class ConnectionTester {
public:
    enum class Status { Idle, Testing, Ok, Failed };

    ConnectionTester() = default;
    ~ConnectionTester();                       // joins the worker (RAII)

    ConnectionTester(const ConnectionTester&)            = delete;
    ConnectionTester& operator=(const ConnectionTester&) = delete;

    // Returns false if a probe is already in flight. Never blocks.
    bool start(const std::string& host, std::uint16_t port, int timeoutMs = 3000);

    Status status() const noexcept { return status_.load(std::memory_order_acquire); }
    bool   busy()   const noexcept { return status() == Status::Testing; }

    std::string message() const;               // human readable result
    std::uint64_t latencyMs() const noexcept { return latencyMs_.load(std::memory_order_relaxed); }

private:
    void probe(std::string host, std::uint16_t port, int timeoutMs);

    std::atomic<Status>        status_{Status::Idle};
    std::atomic<std::uint64_t> latencyMs_{0};
    std::thread                worker_;
    mutable std::mutex         mu_;
    std::string                message_;
};

} // namespace byda
#endif
