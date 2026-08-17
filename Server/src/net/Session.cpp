#include "Session.hpp"

#include <chrono>
#include <vector>

#include "../../../Common/include/byda/Protocol.hpp"
#include "../parse/LineSplitter.hpp"
#include "../parse/StatsCollector.hpp"
#include "../util/Logger.hpp"
#include "../util/Rss.hpp"
#include "SocketIo.hpp"

namespace byda {
namespace {

std::string readString(const std::vector<char>& buf, std::size_t off, std::size_t len) {
    if (off + len > buf.size()) return std::string();
    return std::string(buf.data() + off, len);
}

} // namespace

Session::Session(UniqueFd fd, std::string peer, SessionConfig cfg,
                 StatsRepository* repo, const std::atomic<bool>& shuttingDown)
    : fd_(std::move(fd)), peer_(std::move(peer)), cfg_(cfg), repo_(repo),
      shuttingDown_(shuttingDown) {}

void Session::sendError(std::uint32_t code, const std::string& msg) {
    std::vector<char> payload(4 + msg.size());
    putU32(reinterpret_cast<unsigned char*>(payload.data()), code);
    if (!msg.empty()) std::memcpy(payload.data() + 4, msg.data(), msg.size());
    (void)sendFrame(fd_.get(), MsgType::Error, payload.data(), payload.size(), cancel_);
}

bool Session::sendResult(const std::string& csv) {
    std::array<unsigned char, 8> head{};
    putU64(head.data(), static_cast<std::uint64_t>(csv.size()));
    if (sendFrame(fd_.get(), MsgType::ResultBegin, head.data(), head.size(), cancel_) != IoResult::Ok) {
        return false;
    }
    std::size_t off = 0;
    while (off < csv.size()) {
        const std::size_t n = std::min(kChunkSize, csv.size() - off);
        if (sendFrame(fd_.get(), MsgType::ResultChunk, csv.data() + off, n, cancel_) != IoResult::Ok) {
            return false;
        }
        off += n;
    }
    return sendFrame(fd_.get(), MsgType::ResultEnd, nullptr, 0, cancel_) == IoResult::Ok;
}

bool Session::handleUpload(const FrameHeader& begin) {
    // ---- UPLOAD_BEGIN payload: u32 nameLen | name | u64 totalSize ----
    std::vector<char> head(static_cast<std::size_t>(begin.length));
    if (!head.empty() &&
        recvExact(fd_.get(), head.data(), head.size(), cancel_) != IoResult::Ok) {
        return false;
    }
    if (head.size() < 12) { sendError(400, "malformed UPLOAD_BEGIN"); return false; }

    const std::uint32_t nameLen =
        getU32(reinterpret_cast<const unsigned char*>(head.data()));
    if (static_cast<std::size_t>(nameLen) + 12 > head.size()) {
        sendError(400, "bad name length");
        return false;
    }
    const std::string name = readString(head, 4, nameLen);
    const std::uint64_t declared =
        getU64(reinterpret_cast<const unsigned char*>(head.data()) + 4 + nameLen);

    Logger::instance().info("[" + peer_ + "] upload begin: " + name + " (" +
                            std::to_string(declared) + " bytes)");

    const std::string startedAt = nowIso8601Utc();
    const auto t0 = std::chrono::steady_clock::now();

    LineSplitter   splitter;
    StatsCollector stats;
    std::vector<char> chunk(kChunkSize);

    std::uint64_t received = 0, lineNo = 0, offset = 0;
    auto lastProgress = std::chrono::steady_clock::now();
    bool complete = false;

    while (true) {
        if (shuttingDown_.load(std::memory_order_relaxed)) {
            Logger::instance().warn("[" + peer_ + "] aborted: server shutting down");
            return false;
        }

        FrameHeader h;
        const IoResult r = recvHeader(fd_.get(), h, cancel_);
        if (r != IoResult::Ok) {
            // Peer vanished mid-transfer. Not a crash: unwind and free everything.
            Logger::instance().warn("[" + peer_ + "] link lost during upload after " +
                                    std::to_string(received) + " bytes (" + toString(r) + ")");
            return false;
        }

        if (h.type == static_cast<std::uint16_t>(MsgType::UploadChunk)) {
            const std::size_t n = static_cast<std::size_t>(h.length);
            if (n > chunk.size()) chunk.resize(n);          // bounded by kMaxPayload
            if (n > 0 && recvExact(fd_.get(), chunk.data(), n, cancel_) != IoResult::Ok) {
                Logger::instance().warn("[" + peer_ + "] link lost reading chunk body");
                return false;
            }
            received += n;

            // Parse while receiving: the file is never held in memory.
            splitter.feed(std::string_view(chunk.data(), n), [&](std::string_view line, bool) {
                stats.onLine(line, ++lineNo, offset);
                offset += line.size() + 1;
            });

            if (cfg_.sendProgress) {
                const auto now = std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastProgress)
                        .count() >= static_cast<long>(cfg_.progressIntervalMs)) {
                    lastProgress = now;
                    std::array<unsigned char, 16> pr{};
                    putU64(pr.data(), received);
                    putU64(pr.data() + 8, lineNo);
                    if (sendFrame(fd_.get(), MsgType::Progress, pr.data(), pr.size(), cancel_) !=
                        IoResult::Ok) {
                        Logger::instance().warn("[" + peer_ + "] progress send failed");
                        return false;
                    }
                }
            }
            continue;
        }

        if (h.type == static_cast<std::uint16_t>(MsgType::UploadEnd)) { complete = true; break; }

        Logger::instance().warn("[" + peer_ + "] unexpected frame " + msgTypeName(h.type));
        sendError(400, "unexpected frame");
        return false;
    }

    if (!complete) return false;

    splitter.flush([&](std::string_view line, bool) { stats.onLine(line, ++lineNo, offset); });

    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0).count();

    Logger::instance().info(
        "[" + peer_ + "] parsed " + std::to_string(stats.totalLines()) + " lines, " +
        std::to_string(stats.anomalyLines()) + " anomalies (" +
        std::to_string(stats.anomalies().size()) + " patterns) in " + std::to_string(ms) + "ms");

    std::string csv;
    stats.writeCsv(csv);

    // Persistence is best-effort and must never affect the client response.
    if (repo_ != nullptr && repo_->enabled()) {
        RunInfo run;
        run.startedAt     = startedAt;
        run.finishedAt    = nowIso8601Utc();
        run.status        = "COMPLETED";
        run.clientAddr    = peer_;
        run.sourceName    = name;
        run.sourceBytes   = declared;
        run.receivedBytes = received;
        run.durationMs    = static_cast<std::uint64_t>(ms);
        run.peakRssKb     = peakRssKb();
        std::int64_t runId = -1;
        if (repo_->persist(run, stats, runId)) {
            Logger::instance().info("[" + peer_ + "] stored as run_id=" + std::to_string(runId));
        }
    }

    return sendResult(csv);
}

void Session::run() {
    try {
        setRecvTimeout(fd_.get(), cfg_.ioTimeoutMs);
        setSendTimeout(fd_.get(), cfg_.ioTimeoutMs);

        FrameHeader h;
        const IoResult r = recvHeader(fd_.get(), h, cancel_);
        if (r != IoResult::Ok) {
            // A peer that connects and closes without sending anything is almost
            // always a liveness probe (container HEALTHCHECK, load balancer, port
            // scanner). Keep it out of the warning stream so real client failures
            // stay visible.
            if (r == IoResult::Closed) {
                Logger::instance().debug("[" + peer_ + "] probe connection (no data)");
            } else {
                Logger::instance().warn("[" + peer_ + "] handshake failed: " + toString(r));
            }
            return;
        }
        if (h.type != static_cast<std::uint16_t>(MsgType::UploadBegin)) {
            sendError(400, "expected UPLOAD_BEGIN");
            return;
        }
        if (!handleUpload(h)) {
            Logger::instance().info("[" + peer_ + "] session ended without result");
            return;
        }
        Logger::instance().info("[" + peer_ + "] result delivered");
    } catch (const std::exception& e) {
        // A session must never take the daemon down.
        Logger::instance().error("[" + peer_ + "] exception: " + std::string(e.what()));
    } catch (...) {
        Logger::instance().error("[" + peer_ + "] unknown exception");
    }
    // fd_ closes here through UniqueFd, on every path above.
}

} // namespace byda
