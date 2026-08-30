#include "Session.hpp"

#include <sys/socket.h>

#include <array>
#include <chrono>
#include <cstring>
#include <vector>

#include <byda/Protocol.hpp>
#include "../parse/LineSplitter.hpp"
#include "../parse/StatsCollector.hpp"
#include "../util/Logger.hpp"
#include "../util/Rss.hpp"
#include "SocketIo.hpp"

namespace byda {

// Everything needed to describe a run to the DB, filled in as the upload proceeds.
struct run_context {
    std::string   startedAt;
    std::string   name;
    std::uint64_t declared      = 0;
    std::uint64_t received      = 0;
    std::uint64_t durationMs    = 0;
};

namespace {

// Protocol-level error codes carried in the ERROR frame payload.
constexpr std::uint32_t ERR_BAD_REQUEST   = 400;
constexpr std::uint32_t ERR_IDLE_TIMEOUT  = 408;
constexpr std::uint32_t ERR_SERVER_BUSY   = 503;
constexpr std::uint32_t ERR_SHUTTING_DOWN = 503;

// UPLOAD_BEGIN payload layout: u32 nameLen | name | u64 totalSize
constexpr std::size_t UPLOAD_BEGIN_MIN_BYTES = 12;
constexpr std::size_t UPLOAD_BEGIN_NAME_OFF  = 4;
constexpr std::size_t PROGRESS_PAYLOAD_BYTES = 16;
constexpr std::size_t RESULT_BEGIN_BYTES     = 8;

std::string readString(const std::vector<char>& buf, std::size_t off, std::size_t len) {
    if (off + len > buf.size()) return std::string();
    return std::string(buf.data() + off, len);
}

} // namespace

Session::Session(UniqueFd fd, std::string peer, session_config cfg,
                 StatsRepository* repo, const std::atomic<bool>& shuttingDown,
                 ServerMetrics* metrics)
    : _fd(std::move(fd)), _peer(std::move(peer)), _cfg(cfg), _repo(repo), _metrics(metrics),
      _shuttingDown(shuttingDown) {}

void Session::requestCancel() noexcept {
    // Order matters: publish the flag first so the I/O helpers see it as soon as
    // shutdown() unblocks them.
    _cancel.store(true, std::memory_order_release);
    if (_fd.valid()) {
        // Wakes recv()/send() immediately with 0/ECONNRESET instead of waiting for
        // the receive timeout. The fd stays open and is closed by UniqueFd as usual.
        ::shutdown(_fd.get(), SHUT_RDWR);
    }
}

void Session::sendError(std::uint32_t code, const std::string& msg) {
    std::vector<char> payload(4 + msg.size());
    putU32(reinterpret_cast<unsigned char*>(payload.data()), code);
    if (!msg.empty()) std::memcpy(payload.data() + 4, msg.data(), msg.size());
    (void)sendFrame(_fd.get(), msg_type::error, payload.data(), payload.size(), _cancel);
}

bool Session::sendResult(const std::string& csv) {
    std::array<unsigned char, RESULT_BEGIN_BYTES> head{};
    putU64(head.data(), static_cast<std::uint64_t>(csv.size()));
    if (sendFrame(_fd.get(), msg_type::result_begin, head.data(), head.size(), _cancel) != io_result::ok) {
        return false;
    }
    std::size_t off = 0;
    while (off < csv.size()) {
        const std::size_t n = std::min(CHUNK_SIZE, csv.size() - off);
        if (sendFrame(_fd.get(), msg_type::result_chunk, csv.data() + off, n, _cancel) != io_result::ok) {
            return false;
        }
        off += n;
    }
    return sendFrame(_fd.get(), msg_type::result_end, nullptr, 0, _cancel) == io_result::ok;
}

// Receives UPLOAD_CHUNK frames and parses them on the fly. Returns why it stopped.
Session::upload_outcome Session::receiveStream(LineSplitter& splitter, StatsCollector& stats,
                                              std::uint64_t& received, std::uint64_t& lineNo) {
    std::vector<char> chunk(CHUNK_SIZE);
    auto lastProgress = std::chrono::steady_clock::now();

    while (true) {
        if (_cancel.load(std::memory_order_acquire)) return upload_outcome::cancelled;
        if (_shuttingDown.load(std::memory_order_acquire)) return upload_outcome::shutting_down;

        frame_header h;
        const io_result r = recvHeader(_fd.get(), h, _cancel);
        // requestCancel() shuts the socket down, so a cancelled read usually
        // surfaces as Closed/Error. The flag decides the classification.
        if (r != io_result::ok && _cancel.load(std::memory_order_acquire)) {
            return upload_outcome::cancelled;
        }
        if (r == io_result::cancelled) return upload_outcome::cancelled;
        if (r == io_result::timeout) {
            // A stalled client is not the same failure as a broken link: it is
            // still reachable, so tell it why the transfer is being dropped.
            Logger::instance().warn("net", "upload_idle_timeout",
                                    "[" + _peer + "] no data for " +
                                    std::to_string(_cfg.ioTimeoutMs) + "ms after " +
                                    std::to_string(received) + " bytes");
            sendError(ERR_IDLE_TIMEOUT, "upload idle timeout");
            return upload_outcome::idle_timeout;
        }
        if (r != io_result::ok) {
            // Peer vanished mid-transfer. Not a crash: unwind and free everything.
            Logger::instance().warn("net", "upload_link_lost",
                                    "[" + _peer + "] after " + std::to_string(received) +
                                    " bytes (" + toString(r) + ")");
            return upload_outcome::link_lost;
        }

        if (h.type == static_cast<std::uint16_t>(msg_type::upload_chunk)) {
            const std::size_t n = static_cast<std::size_t>(h.length);
            if (n > chunk.size()) chunk.resize(n);          // bounded by MAX_PAYLOAD
            if (n > 0) {
                const io_result br = recvExact(_fd.get(), chunk.data(), n, _cancel);
                if (br == io_result::cancelled) return upload_outcome::cancelled;
                if (br != io_result::ok) {
                    Logger::instance().warn("net", "upload_link_lost",
                                            "[" + _peer + "] link lost reading chunk body");
                    return upload_outcome::link_lost;
                }
            }
            received += n;
            if (_metrics != nullptr) _metrics->onBytes(n);

            // Parse while receiving: the file is never held in memory. The splitter
            // reports the true byte offset and whether the line had to be cut.
            splitter.feed(std::string_view(chunk.data(), n), [&](const split_line& l) {
                stats.onLine(l.text, ++lineNo, l.offset, l.truncated);
            });

            if (_cfg.sendProgress) {
                const auto now = std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastProgress)
                        .count() >= static_cast<long>(_cfg.progressIntervalMs)) {
                    lastProgress = now;
                    std::array<unsigned char, PROGRESS_PAYLOAD_BYTES> pr{};
                    putU64(pr.data(), received);
                    putU64(pr.data() + 8, lineNo);
                    const io_result pw =
                        sendFrame(_fd.get(), msg_type::progress, pr.data(), pr.size(), _cancel);
                    if (pw == io_result::cancelled) return upload_outcome::cancelled;
                    if (pw != io_result::ok) {
                        Logger::instance().warn("net", "progress_send_failed", "[" + _peer + "]");
                        return upload_outcome::link_lost;
                    }
                }
            }
            continue;
        }

        if (h.type == static_cast<std::uint16_t>(msg_type::upload_end)) return upload_outcome::completed;

        Logger::instance().warn("proto", "unexpected_frame",
                                "[" + _peer + "] " + msgTypeName(h.type));
        sendError(ERR_BAD_REQUEST, "unexpected frame");
        return upload_outcome::protocol;
    }
}

// Best-effort persistence. Failures are counted and logged, never propagated:
// a DB problem must not change what the client receives (design doc 9.8).
void Session::persistRun(const std::string& status, const run_context& ctx,
                         const StatsCollector& stats) {
    if (_repo == nullptr || !_repo->enabled()) return;

    run_info run;
    run.startedAt     = ctx.startedAt;
    run.finishedAt    = nowIso8601Utc();
    run.status        = status;
    run.clientAddr    = _peer;
    run.sourceName    = ctx.name;
    run.sourceBytes   = ctx.declared;
    run.receivedBytes = ctx.received;
    run.durationMs    = ctx.durationMs;
    run.peakRssKb     = peakRssKb();

    std::int64_t runId = -1;
    if (_repo->persist(run, stats, runId)) {
        Logger::instance().info("db", "run_stored",
                                "[" + _peer + "] run_id=" + std::to_string(runId) +
                                " status=" + status);
    } else {
        if (_metrics != nullptr) _metrics->onDbFailure();
        Logger::instance().warn("db", "run_store_failed",
                                "[" + _peer + "] status=" + status + ": " + _repo->lastError());
    }
}

bool Session::handleUpload(const frame_header& begin) {
    std::vector<char> head(static_cast<std::size_t>(begin.length));
    if (!head.empty()) {
        const io_result r = recvExact(_fd.get(), head.data(), head.size(), _cancel);
        if (r != io_result::ok) return false;
    }
    if (head.size() < UPLOAD_BEGIN_MIN_BYTES) {
        sendError(ERR_BAD_REQUEST, "malformed UPLOAD_BEGIN");
        return false;
    }

    const std::uint32_t nameLen =
        getU32(reinterpret_cast<const unsigned char*>(head.data()));
    if (static_cast<std::size_t>(nameLen) + UPLOAD_BEGIN_MIN_BYTES > head.size()) {
        sendError(ERR_BAD_REQUEST, "bad name length");
        return false;
    }

    run_context ctx;
    ctx.name      = readString(head, UPLOAD_BEGIN_NAME_OFF, nameLen);
    ctx.declared  = getU64(reinterpret_cast<const unsigned char*>(head.data()) +
                           UPLOAD_BEGIN_NAME_OFF + nameLen);
    ctx.startedAt = nowIso8601Utc();

    Logger::instance().info("upload", "begin",
                            "[" + _peer + "] " + ctx.name + " (" +
                            std::to_string(ctx.declared) + " bytes)");

    const auto t0 = std::chrono::steady_clock::now();
    LineSplitter   splitter;
    StatsCollector stats;
    std::uint64_t  lineNo = 0;

    const upload_outcome outcome = receiveStream(splitter, stats, ctx.received, lineNo);
    ctx.durationMs = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count());

    if (outcome != upload_outcome::completed) {
        // A failed run is still evidence: record it so an operator can see that the
        // transfer existed and how far it got (guideline 33).
        const char* status = "FAILED";
        switch (outcome) {
            case upload_outcome::cancelled:    status = "CANCELLED"; break;
            case upload_outcome::idle_timeout:  status = "TIMEOUT";   break;
            case upload_outcome::shutting_down: status = "ABORTED";   break;
            default:                          status = "FAILED";    break;
        }
        if (outcome == upload_outcome::shutting_down) {
            Logger::instance().warn("upload", "aborted", "[" + _peer + "] server shutting down");
            sendError(ERR_SHUTTING_DOWN, "server shutting down");
        }
        if (_metrics != nullptr) _metrics->onRunFailed();
        persistRun(status, ctx, stats);
        return false;
    }

    splitter.flush([&](const split_line& l) {
        stats.onLine(l.text, ++lineNo, l.offset, l.truncated);
    });

    Logger::instance().info(
        "parse", "run_done",
        "[" + _peer + "] parsed " + std::to_string(stats.totalLines()) + " lines, " +
        std::to_string(stats.anomalyLines()) + " anomalies (" +
        std::to_string(stats.anomalies().size()) + " patterns, " +
        std::to_string(stats.truncatedLines()) + " oversize) in " +
        std::to_string(ctx.durationMs) + "ms");

    std::string csv;
    stats.writeCsv(csv);

    persistRun("COMPLETED", ctx, stats);
    if (_metrics != nullptr) {
        _metrics->onRunCompleted(stats.anomalyLines());
        _metrics->onDroppedPatterns(stats.droppedPatterns());
    }

    return sendResult(csv);
}

void Session::run() {
    try {
        setRecvTimeout(_fd.get(), _cfg.ioTimeoutMs);
        setSendTimeout(_fd.get(), _cfg.ioTimeoutMs);

        frame_header h;
        const io_result r = recvHeader(_fd.get(), h, _cancel);
        if (r != io_result::ok) {
            // A peer that connects and closes without sending anything is almost
            // always a liveness probe (container HEALTHCHECK, load balancer, port
            // scanner). Keep it out of the warning stream so real client failures
            // stay visible.
            if (r == io_result::closed || r == io_result::cancelled) {
                Logger::instance().debug("net", "probe", "[" + _peer + "] no data (" +
                                                          toString(r) + ")");
            } else {
                Logger::instance().warn("net", "handshake_failed",
                                        "[" + _peer + "] " + toString(r));
            }
            return;
        }
        if (h.type != static_cast<std::uint16_t>(msg_type::upload_begin)) {
            sendError(ERR_BAD_REQUEST, "expected UPLOAD_BEGIN");
            return;
        }
        if (!handleUpload(h)) {
            Logger::instance().info("session", "ended_without_result", "[" + _peer + "]");
            return;
        }
        Logger::instance().info("session", "result_delivered", "[" + _peer + "]");
    } catch (const std::exception& e) {
        // A session must never take the daemon down.
        Logger::instance().error("session", "exception", "[" + _peer + "] " + e.what());
    } catch (...) {
        Logger::instance().error("session", "exception", "[" + _peer + "] unknown");
    }
    // _fd closes here through UniqueFd, on every path above.
}

} // namespace byda
