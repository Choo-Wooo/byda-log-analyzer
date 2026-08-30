// BYDA log analysis server (Linux, C++17).
// Streams a 500 MB upload through the parser without ever buffering the file.
#include <csignal>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#include "db/StatsRepository.hpp"
#include "net/Session.hpp"
#include "net/SessionRegistry.hpp"
#include "net/SocketIo.hpp"
#include "net/TcpListener.hpp"
#include "util/Logger.hpp"
#include "util/Metrics.hpp"
#include "util/Rss.hpp"
#include "util/ScopedThread.hpp"

namespace {

// --- tunables that used to be magic numbers -----------------------------------
constexpr int           ACCEPT_POLL_MS             = 500;
constexpr int           SHUTDOWN_JOIN_TIMEOUT_MS   = 5000;
constexpr int           METRICS_INTERVAL_MS        = 30000;
constexpr std::uint32_t ERR_SERVER_BUSY            = 503;
constexpr int           MIN_SESSIONS               = 1;
constexpr int           MAX_SESSIONS               = 4096;
constexpr int           MIN_IO_TIMEOUT_MS          = 1000;
constexpr int           MAX_IO_TIMEOUT_MS          = 3600000;
constexpr std::uint64_t LOG_MAX_FILE_BYTES         = 64ull * 1024 * 1024;
constexpr int           LOG_MAX_FILES              = 5;
constexpr mode_t        DB_DIR_MODE                = 0755;
constexpr mode_t        DAEMON_UMASK               = 027;

// The signal handler may only touch a lock-free atomic (async-signal-safety).
// This is a function-local static behind an accessor, not a mutable global.
std::atomic<bool>& shutdownFlag() noexcept {
    static std::atomic<bool> flag{false};
    return flag;
}

extern "C" void onSignal(int) { shutdownFlag().store(true, std::memory_order_release); }

struct options {
    std::uint16_t   port        = 9000;
    std::string     dbPath      = "/var/lib/byda/byda.db";
    std::string     logPath;
    byda::log_level  logLevel    = byda::log_level::info;
    bool            daemonize   = false;
    bool            noDb        = false;
    int             maxSessions = 8;
    int             ioTimeoutMs = 30000;
};

void usage(const char* argv0) {
    std::fprintf(stderr,
        "usage: %s [--port N] [--db PATH] [--no-db] [--log PATH] [--log-level L] [--daemon]\n"
        "          [--max-sessions N] [--io-timeout-ms N]\n"
        "  L = debug|info|warn|error\n", argv0);
}

// Hostile or fat-fingered input must produce a diagnostic, never a terminate()
// out of std::stoi (guideline 24: input validation is an error path, not a crash).
bool parseIntArg(const std::string& option, const std::string& text, int lo, int hi, int& out) {
    try {
        std::size_t consumed = 0;
        const long v = std::stol(text, &consumed);
        if (consumed != text.size() || v < lo || v > hi) throw std::out_of_range("range");
        out = static_cast<int>(v);
        return true;
    } catch (const std::exception&) {
        std::fprintf(stderr, "invalid value for %s: '%s' (expected %d..%d)\n",
                     option.c_str(), text.c_str(), lo, hi);
        return false;
    }
}

bool parseArgs(int argc, char** argv, options& o) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](std::string& out) {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", a.c_str());
                return false;
            }
            out = argv[++i];
            return true;
        };
        std::string v;
        int n = 0;
        if (a == "--port") {
            if (!next(v) || !parseIntArg(a, v, 1, 65535, n)) return false;
            o.port = static_cast<std::uint16_t>(n);
        } else if (a == "--db") {
            if (!next(v)) return false;
            o.dbPath = v;
        } else if (a == "--log") {
            if (!next(v)) return false;
            o.logPath = v;
        } else if (a == "--log-level") {
            if (!next(v)) return false;
            if (!byda::parseLogLevel(v, o.logLevel)) {
                std::fprintf(stderr, "invalid log level: %s\n", v.c_str());
                return false;
            }
        } else if (a == "--max-sessions") {
            if (!next(v) || !parseIntArg(a, v, MIN_SESSIONS, MAX_SESSIONS, o.maxSessions)) return false;
        } else if (a == "--io-timeout-ms") {
            if (!next(v) || !parseIntArg(a, v, MIN_IO_TIMEOUT_MS, MAX_IO_TIMEOUT_MS, o.ioTimeoutMs)) return false;
        } else if (a == "--no-db") {
            o.noDb = true;
        } else if (a == "--daemon") {
            o.daemonize = true;
        } else if (a == "--help" || a == "-h") {
            usage(argv[0]);
            return false;
        } else {
            std::fprintf(stderr, "unknown option: %s\n", a.c_str());
            usage(argv[0]);
            return false;
        }
    }
    return true;
}

// Classic double-fork daemonization; no manual memory involved.
// stdin/stdout/stderr are re-pointed at /dev/null so a daemon can never write to
// a terminal that no longer exists (and so --daemon without --log is harmless).
bool daemonize() {
    const pid_t p1 = ::fork();
    if (p1 < 0) return false;
    if (p1 > 0) ::_exit(0);
    if (::setsid() < 0) return false;
    const pid_t p2 = ::fork();
    if (p2 < 0) return false;
    if (p2 > 0) ::_exit(0);
    ::umask(DAEMON_UMASK);
    if (::chdir("/") != 0) return false;

    const int devNull = ::open("/dev/null", O_RDWR);
    if (devNull < 0) return false;
    ::dup2(devNull, STDIN_FILENO);
    ::dup2(devNull, STDOUT_FILENO);
    ::dup2(devNull, STDERR_FILENO);
    if (devNull > STDERR_FILENO) ::close(devNull);
    return true;
}

std::string parentDir(const std::string& path) {
    const std::size_t s = path.find_last_of('/');
    return (s == std::string::npos) ? std::string(".") : path.substr(0, s);
}

// Tells a rejected client why it was dropped instead of closing silently.
void rejectClient(const byda::UniqueFd& fd, const std::string& reason) {
    static const std::atomic<bool> neverCancelled{false};
    std::string payload(4 + reason.size(), '\0');
    byda::putU32(reinterpret_cast<unsigned char*>(&payload[0]), ERR_SERVER_BUSY);
    std::memcpy(&payload[4], reason.data(), reason.size());
    (void)byda::sendFrame(fd.get(), byda::msg_type::error, payload.data(), payload.size(),
                          neverCancelled);
}

} // namespace

int main(int argc, char** argv) {
    options opt;
    if (!parseArgs(argc, argv, opt)) return 2;

    // EPIPE is reported through send()'s return value instead of killing us.
    std::signal(SIGPIPE, SIG_IGN);
    std::signal(SIGINT,  onSignal);
    std::signal(SIGTERM, onSignal);

    if (opt.daemonize && !daemonize()) {
        std::fprintf(stderr, "daemonize failed\n");
        return 1;
    }

    byda::logger_config logCfg;
    logCfg.filePath     = opt.logPath;
    logCfg.level        = opt.logLevel;
    logCfg.toStderr     = !opt.daemonize;
    logCfg.async        = true;
    logCfg.maxFileBytes = LOG_MAX_FILE_BYTES;
    logCfg.maxFiles     = LOG_MAX_FILES;

    auto& log = byda::Logger::instance();
    const bool logReady = log.initialize(logCfg);
    if (!logReady && !opt.logPath.empty()) {
        std::fprintf(stderr, "warning: cannot open log file %s\n", opt.logPath.c_str());
    }
    // Explicit teardown of the logger, after every other subsystem has stopped.
    struct LoggerGuard {
        ~LoggerGuard() { byda::Logger::instance().shutdown(); }
    } loggerGuard;

    log.info("app", "starting", "byda_server port=" + std::to_string(opt.port));

    byda::StatsRepository repo;
    if (!opt.noDb) {
        ::mkdir(parentDir(opt.dbPath).c_str(), DB_DIR_MODE);   // best effort
        if (!repo.open(opt.dbPath)) {
            log.warn("db", "disabled", "continuing without persistence: " + repo.lastError());
        }
    } else {
        log.info("db", "disabled", "persistence disabled by --no-db");
    }

    byda::TcpListener listener;
    if (!listener.listen(opt.port)) return 1;
    log.info("net", "listening", "0.0.0.0:" + std::to_string(opt.port));

    byda::ServerMetrics    metrics;
    byda::SessionRegistry  registry;
    byda::CountingSemaphore slots(opt.maxSessions);
    std::deque<byda::ScopedThread> workers;
    auto lastMetrics = std::chrono::steady_clock::now();

    std::atomic<bool>& shuttingDown = shutdownFlag();

    while (!shuttingDown.load(std::memory_order_acquire)) {
        std::string peer;
        byda::UniqueFd client = listener.accept(peer, ACCEPT_POLL_MS);

        // Reap only threads that have actually finished: popping a running one
        // would block the accept loop on an unbounded join.
        while (!workers.empty() && workers.front().finished()) workers.pop_front();

        const auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastMetrics).count() >=
            METRICS_INTERVAL_MS) {
            lastMetrics = now;
            log.info("ops", "metrics",
                     metrics.snapshot() + " threads=" + std::to_string(workers.size()) +
                     " log_dropped=" + std::to_string(log.droppedRecords()) +
                     " rss_peak_kb=" + std::to_string(byda::peakRssKb()));
        }

        if (!client) continue;

        if (!slots.tryAcquire()) {
            metrics.onRejected();
            log.warn("net", "rejected", "[" + peer + "] session limit reached");
            rejectClient(client, "server busy: session limit reached");
            continue;   // client fd closes right here via RAII
        }

        byda::session_config cfg;
        cfg.ioTimeoutMs = opt.ioTimeoutMs;

        auto session = std::make_shared<byda::Session>(
            std::move(client), peer, cfg, repo.enabled() ? &repo : nullptr, shuttingDown,
            &metrics);
        registry.add(session);
        metrics.onAccepted();

        log.debug("net", "accepted", "[" + peer + "]");
        workers.emplace_back([session, &slots, &metrics]() mutable {
            // Thread entry point: nothing may escape from here (guideline 24.4).
            byda::SemaphoreGuard guard(slots);
            try {
                session->run();
            } catch (const std::exception& e) {
                byda::Logger::instance().error("session", "thread_exception", e.what());
            } catch (...) {
                byda::Logger::instance().error("session", "thread_exception", "unknown");
            }
            metrics.onSessionEnd();
        });
    }

    log.info("app", "shutdown", "draining sessions");
    listener.stop();
    slots.stop();

    // Cancellation first: this shuts every session socket down so a thread blocked
    // in recv() returns now instead of after the I/O timeout.
    const std::size_t poked = registry.cancelAll();
    if (poked > 0) log.info("app", "shutdown", "cancelled " + std::to_string(poked) + " session(s)");

    std::size_t stragglers = 0;
    for (byda::ScopedThread& t : workers) {
        if (!t.joinFor(SHUTDOWN_JOIN_TIMEOUT_MS)) ++stragglers;
    }
    if (stragglers > 0) {
        // Bounded wait expired. Detaching is not an option (the thread observes
        // objects that are about to die), so the escalation is: report loudly,
        // then block - but the operator now has evidence instead of a silent hang.
        log.error("app", "shutdown_timeout",
                  std::to_string(stragglers) + " session(s) did not stop within " +
                  std::to_string(SHUTDOWN_JOIN_TIMEOUT_MS) + "ms; waiting");
    }
    workers.clear();   // ScopedThread dtors join whatever is left

    log.info("ops", "metrics_final", metrics.snapshot());
    log.info("app", "stopped", "peak RSS " + std::to_string(byda::peakRssKb()) + " kB");
    return 0;
}
