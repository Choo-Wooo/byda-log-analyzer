#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "../net/Socket.hpp"
#include "TransferState.hpp"

namespace byda {

/// @brief Everything the worker needs: endpoint, file, timeouts, retry and size limits.
struct transfer_config {
    std::string   host = "127.0.0.1";
    std::uint16_t port = 9000;
    std::string   filePath;
    int connectTimeoutMs = 5000;
    int ioTimeoutMs      = 15000;

    /**
     * @brief Reconnect policy for the connect phase (the protocol has no resume, so a
     * transfer that already started is not retried).
     */
    int analysisTimeoutMs = 600000;  // how long the server may stay silent while parsing
    int connectAttempts  = 3;        // 1 == no retry
    int backoffBaseMs    = 200;
    int backoffMaxMs     = 5000;

    /**
     * @brief Upper bound for a server result. Protects against a hostile/corrupt
     * RESULT_BEGIN size driving an unbounded reserve().
     */
    std::uint64_t maxResultBytes = 256ull * 1024 * 1024;
};

/**
 * @brief Drives the whole upload -> analyze -> download flow on a worker thread.
 * The caller (UI or CLI) only ever reads atomics from state().
 *
 * Thread safety: start()/cancel()/wait() are called from the owner thread, the
 * worker owns everything else. _csv is written by the worker and read by the
 * owner, so it is guarded by _csvMu - the phase atomic alone would not establish
 * the required happens-before for a std::string.
 */
class TransferClient {
public:
    TransferClient();
    ~TransferClient();

    TransferClient(const TransferClient&)            = delete;
    TransferClient& operator=(const TransferClient&) = delete;

    /// @brief Starts the worker thread. Returns immediately.
    /// @param cfg transfer parameters, copied into the worker
    /// @return false when a transfer is already running
    bool start(const transfer_config& cfg);
    void cancel() noexcept;                  // wakes blocking I/O, not just a flag
    bool running() const noexcept { return _running.load(std::memory_order_acquire); }
    void wait();                             // joins the worker (CLI convenience)

    TransferState&       state() noexcept       { return _state; }
    const TransferState& state() const noexcept { return _state; }

    std::string resultCsv() const;            // copy: the worker may still own _csv
    std::size_t resultSize() const;
    bool saveResultTo(const std::string& path) const;

private:
    void workerMain(transfer_config cfg);
    void runTransfer(const transfer_config& cfg);   // may throw; workerMain contains it
    void publishSocket(socket_t s) noexcept;  // makes the socket cancellable
    void clearSocket() noexcept;

    TransferState     _state;
    mutable std::mutex _csvMu;
    std::string       _csv;
    std::thread       _worker;
    std::atomic<bool> _running{false};

    mutable std::mutex _sockMu;
    socket_t           _activeSocket = BYDA_INVALID_SOCKET;
};

} // namespace byda
