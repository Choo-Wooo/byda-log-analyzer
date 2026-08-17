#include "ConnectionTester.hpp"

#include <chrono>

#include "../net/Socket.hpp"

namespace byda {

ConnectionTester::~ConnectionTester() {
    if (worker_.joinable()) worker_.join();
}

bool ConnectionTester::start(const std::string& host, std::uint16_t port, int timeoutMs) {
    if (status_.load(std::memory_order_acquire) == Status::Testing) return false;
    if (worker_.joinable()) worker_.join();      // reap the previous probe

    status_.store(Status::Testing, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(mu_);
        message_ = "Connecting to " + host + ":" + std::to_string(port) + " ...";
    }
    worker_ = std::thread(&ConnectionTester::probe, this, host, port, timeoutMs);
    return true;
}

std::string ConnectionTester::message() const {
    std::lock_guard<std::mutex> lk(mu_);
    return message_;
}

void ConnectionTester::probe(std::string host, std::uint16_t port, int timeoutMs) {
    const auto t0 = std::chrono::steady_clock::now();

    NetStack net;                                 // WSAStartup/WSACleanup on Windows
    std::string err;
    UniqueSocket sock = connectTo(host, port, timeoutMs, err);

    const auto ms = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count());
    latencyMs_.store(ms, std::memory_order_relaxed);

    if (!sock) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            message_ = err.empty() ? ("Cannot reach " + host + ":" + std::to_string(port)) : err;
        }
        status_.store(Status::Failed, std::memory_order_release);
        return;
    }

    // Close immediately: the server recognises a data-less connection as a probe.
    sock.shutdownBoth();
    sock.reset();

    {
        std::lock_guard<std::mutex> lk(mu_);
        message_ = "Reachable: " + host + ":" + std::to_string(port) +
                   " (" + std::to_string(ms) + " ms)";
    }
    status_.store(Status::Ok, std::memory_order_release);
}

} // namespace byda
