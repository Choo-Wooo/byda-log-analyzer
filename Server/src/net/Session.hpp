#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include "../db/StatsRepository.hpp"
#include "../util/Metrics.hpp"
#include "UniqueFd.hpp"

namespace byda {

/// @brief Per-session tunables (I/O timeout, progress reporting).
struct session_config {
    int  ioTimeoutMs   = 30000;
    bool sendProgress  = true;
    std::uint32_t progressIntervalMs = 1000;
};

/**
 * @brief Handles exactly one client connection: receive -> parse on the fly -> reply CSV.
 * The 500 MB payload is never buffered: it is consumed 64 KB at a time.
 *
 * Lifetime/threading: the object is owned by a std::shared_ptr, the session thread
 * holds one reference and the accept loop keeps a weak reference so it can call
 * requestCancel() during shutdown. requestCancel() is the only method that may be
 * called from another thread.
 */
class Session {
public:
    Session(UniqueFd fd, std::string peer, session_config cfg,
            StatsRepository* repo, const std::atomic<bool>& shuttingDown,
            ServerMetrics* metrics = nullptr);

    Session(const Session&)            = delete;
    Session& operator=(const Session&) = delete;

    void run();   // never throws; logs and returns on any failure

    /**
     * @brief Thread-safe. Sets the cancel flag AND shuts the socket down, which is what
     * actually wakes a thread blocked in recv()/send(): the flag alone would only
     * be observed after the SO_RCVTIMEO expires (guideline 13.4).
     */
    void requestCancel() noexcept;

    bool cancelled() const noexcept { return _cancel.load(std::memory_order_acquire); }
    const std::string& peer() const noexcept { return _peer; }

private:
    enum class upload_outcome { completed, link_lost, idle_timeout, cancelled, shutting_down, protocol };

    bool handleUpload(const struct frame_header& begin);
    upload_outcome receiveStream(class LineSplitter& splitter, class StatsCollector& stats,
                                std::uint64_t& received, std::uint64_t& lineNo);
    bool sendResult(const std::string& csv);
    void sendError(std::uint32_t code, const std::string& msg);
    void persistRun(const std::string& status, const struct run_context& ctx,
                    const class StatsCollector& stats);

    UniqueFd          _fd;
    std::string       _peer;
    session_config     _cfg;
    StatsRepository*  _repo    = nullptr;           // non-owning; may be null
    ServerMetrics*    _metrics = nullptr;           // non-owning; may be null
    const std::atomic<bool>& _shuttingDown;
    std::atomic<bool> _cancel{false};
};

} // namespace byda
