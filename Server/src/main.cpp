// BYDA log analysis server (Linux, C++17).
// Streams a 500 MB upload through the parser without ever buffering the file.
#include <csignal>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <atomic>
#include <cstdio>

#include <unistd.h>
#include <sys/stat.h>

#include "db/StatsRepository.hpp"
#include "net/Session.hpp"
#include "net/TcpListener.hpp"
#include "util/Logger.hpp"
#include "util/Rss.hpp"
#include "util/ScopedThread.hpp"

namespace {

std::atomic<bool> g_shutdown{false};

extern "C" void onSignal(int) { g_shutdown.store(true, std::memory_order_relaxed); }

struct Options {
    std::uint16_t port        = 9000;
    std::string   dbPath      = "/var/lib/byda/byda.db";
    std::string   logPath;
    bool          daemonize   = false;
    bool          noDb        = false;
    int           maxSessions = 8;
    int           ioTimeoutMs = 30000;
};

void usage(const char* argv0) {
    std::fprintf(stderr,
        "usage: %s [--port N] [--db PATH] [--no-db] [--log PATH] [--daemon]\n"
        "          [--max-sessions N] [--io-timeout-ms N]\n", argv0);
}

bool parseArgs(int argc, char** argv, Options& o) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](std::string& out) {
            if (i + 1 >= argc) return false;
            out = argv[++i];
            return true;
        };
        std::string v;
        if      (a == "--port"          && next(v)) o.port        = static_cast<std::uint16_t>(std::stoul(v));
        else if (a == "--db"            && next(v)) o.dbPath      = v;
        else if (a == "--log"           && next(v)) o.logPath     = v;
        else if (a == "--max-sessions"  && next(v)) o.maxSessions = std::stoi(v);
        else if (a == "--io-timeout-ms" && next(v)) o.ioTimeoutMs = std::stoi(v);
        else if (a == "--no-db")                    o.noDb        = true;
        else if (a == "--daemon")                   o.daemonize   = true;
        else if (a == "--help" || a == "-h")      { usage(argv[0]); return false; }
        else { std::fprintf(stderr, "unknown option: %s\n", a.c_str()); usage(argv[0]); return false; }
    }
    return true;
}

// Classic double-fork daemonization; no manual memory involved.
bool daemonize() {
    const pid_t p1 = ::fork();
    if (p1 < 0) return false;
    if (p1 > 0) ::_exit(0);
    if (::setsid() < 0) return false;
    const pid_t p2 = ::fork();
    if (p2 < 0) return false;
    if (p2 > 0) ::_exit(0);
    ::umask(027);
    if (::chdir("/") != 0) return false;
    ::close(STDIN_FILENO);
    return true;
}

std::string parentDir(const std::string& path) {
    const std::size_t s = path.find_last_of('/');
    return (s == std::string::npos) ? std::string(".") : path.substr(0, s);
}

} // namespace

int main(int argc, char** argv) {
    Options opt;
    if (!parseArgs(argc, argv, opt)) return 2;

    // EPIPE is reported through send()'s return value instead of killing us.
    std::signal(SIGPIPE, SIG_IGN);
    std::signal(SIGINT,  onSignal);
    std::signal(SIGTERM, onSignal);

    if (opt.daemonize && !daemonize()) {
        std::fprintf(stderr, "daemonize failed\n");
        return 1;
    }

    auto& log = byda::Logger::instance();
    if (!opt.logPath.empty()) {
        if (!log.openFile(opt.logPath)) {
            std::fprintf(stderr, "warning: cannot open log file %s\n", opt.logPath.c_str());
        }
        if (opt.daemonize) log.setStderr(false);
    }
    log.info("byda_server starting (port=" + std::to_string(opt.port) + ")");

    byda::StatsRepository repo;
    if (!opt.noDb) {
        ::mkdir(parentDir(opt.dbPath).c_str(), 0755);   // best effort
        if (!repo.open(opt.dbPath)) {
            log.warn("continuing without persistence");
        }
    } else {
        log.info("persistence disabled by --no-db");
    }

    byda::TcpListener listener;
    if (!listener.listen(opt.port)) return 1;
    log.info("listening on 0.0.0.0:" + std::to_string(opt.port));

    byda::CountingSemaphore slots(opt.maxSessions);
    std::deque<byda::ScopedThread> workers;

    while (!g_shutdown.load(std::memory_order_relaxed)) {
        std::string peer;
        byda::UniqueFd client = listener.accept(peer, 500);

        // Reap threads that already finished so the deque cannot grow forever.
        while (workers.size() > static_cast<std::size_t>(opt.maxSessions) * 4) {
            workers.pop_front();
        }

        if (!client) continue;

        if (!slots.tryAcquire()) {
            log.warn("[" + peer + "] rejected: session limit reached");
            continue;   // client fd closes right here via RAII
        }

        byda::SessionConfig cfg;
        cfg.ioTimeoutMs = opt.ioTimeoutMs;

        auto session = std::make_unique<byda::Session>(
            std::move(client), peer, cfg, repo.enabled() ? &repo : nullptr, g_shutdown);

        log.debug("[" + peer + "] accepted");
        workers.emplace_back([s = std::move(session), &slots]() mutable {
            byda::SemaphoreGuard guard(slots);
            s->run();
        });
    }

    log.info("shutdown requested; draining sessions");
    listener.stop();
    workers.clear();   // ScopedThread dtors join every session thread

    log.info("peak RSS " + std::to_string(byda::peakRssKb()) + " kB");
    log.info("byda_server stopped");
    return 0;
}
