#ifndef BYDA_SESSION_HPP
#define BYDA_SESSION_HPP

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include "../db/StatsRepository.hpp"
#include "UniqueFd.hpp"

namespace byda {

struct SessionConfig {
    int  ioTimeoutMs   = 30000;
    bool sendProgress  = true;
    std::uint32_t progressIntervalMs = 1000;
};

// Handles exactly one client connection: receive -> parse on the fly -> reply CSV.
// The 500 MB payload is never buffered: it is consumed 64 KB at a time.
class Session {
public:
    Session(UniqueFd fd, std::string peer, SessionConfig cfg,
            StatsRepository* repo, const std::atomic<bool>& shuttingDown);

    Session(const Session&)            = delete;
    Session& operator=(const Session&) = delete;

    void run();   // never throws; logs and returns on any failure

private:
    bool handleUpload(const struct FrameHeader& begin);
    bool sendResult(const std::string& csv);
    void sendError(std::uint32_t code, const std::string& msg);

    UniqueFd          fd_;
    std::string       peer_;
    SessionConfig     cfg_;
    StatsRepository*  repo_ = nullptr;              // non-owning; may be null
    const std::atomic<bool>& shuttingDown_;
    std::atomic<bool> cancel_{false};
};

} // namespace byda
#endif
