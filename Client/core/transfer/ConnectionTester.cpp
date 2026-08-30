#include "ConnectionTester.hpp"

#include <chrono>

#include "../net/Socket.hpp"

namespace byda {

ConnectionTester::~ConnectionTester() {
    // Cancel first: connectTo() polls the flag, so the join below is bounded by one
    // poll slice instead of by the connect timeout.
    cancel();
    if (_worker.joinable()) _worker.join();
}

bool ConnectionTester::start(const std::string& host, std::uint16_t port, int timeoutMs) {
    if (_status.load(std::memory_order_acquire) == connection_status::testing) return false;
    if (_worker.joinable()) _worker.join();      // reap the previous probe

    _cancel.store(false, std::memory_order_release);
    _status.store(connection_status::testing, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(_mu);
        _message = "Connecting to " + host + ":" + std::to_string(port) + " ...";
    }
    _worker = std::thread(&ConnectionTester::probe, this, host, port, timeoutMs);
    return true;
}

std::string ConnectionTester::message() const {
    std::lock_guard<std::mutex> lk(_mu);
    return _message;
}

void ConnectionTester::probe(std::string host, std::uint16_t port, int timeoutMs) {
    const auto t0 = std::chrono::steady_clock::now();

    NetStack net;                                 // WSAStartup/WSACleanup on Windows
    std::string err;
    UniqueSocket sock = connectTo(host, port, timeoutMs, err, &_cancel);

    const auto ms = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count());
    _latencyMs.store(ms, std::memory_order_relaxed);

    if (!sock) {
        {
            std::lock_guard<std::mutex> lk(_mu);
            _message = err.empty() ? ("Cannot reach " + host + ":" + std::to_string(port)) : err;
        }
        _status.store(connection_status::failed, std::memory_order_release);
        return;
    }

    // Close immediately: the server recognises a data-less connection as a probe.
    sock.shutdownBoth();
    sock.reset();

    {
        std::lock_guard<std::mutex> lk(_mu);
        _message = "Reachable: " + host + ":" + std::to_string(port) +
                   " (" + std::to_string(ms) + " ms)";
    }
    _status.store(connection_status::ok, std::memory_order_release);
}

} // namespace byda
