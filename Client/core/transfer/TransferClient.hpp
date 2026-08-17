#ifndef BYDA_TRANSFER_CLIENT_HPP
#define BYDA_TRANSFER_CLIENT_HPP

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

#include "TransferState.hpp"

namespace byda {

struct TransferConfig {
    std::string   host = "127.0.0.1";
    std::uint16_t port = 9000;
    std::string   filePath;
    int connectTimeoutMs = 5000;
    int ioTimeoutMs      = 15000;
};

// Drives the whole upload -> analyze -> download flow on a worker thread.
// The caller (UI or CLI) only ever reads atomics from state().
class TransferClient {
public:
    TransferClient();
    ~TransferClient();

    TransferClient(const TransferClient&)            = delete;
    TransferClient& operator=(const TransferClient&) = delete;

    bool start(const TransferConfig& cfg);   // returns immediately
    void cancel() noexcept;
    bool running() const noexcept { return running_.load(std::memory_order_acquire); }
    void wait();                             // joins the worker (CLI convenience)

    TransferState&       state() noexcept       { return state_; }
    const TransferState& state() const noexcept { return state_; }

    const std::string& resultCsv() const noexcept { return csv_; }
    bool saveResultTo(const std::string& path) const;

private:
    void workerMain(TransferConfig cfg);

    TransferState     state_;
    std::string       csv_;
    std::thread       worker_;
    std::atomic<bool> running_{false};
};

} // namespace byda
#endif
