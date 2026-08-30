// Headless client. Same core as the GUI, so the protocol path is identical.
#include <atomic>
#include <csignal>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <thread>

#include "../core/transfer/ConnectionTester.hpp"
#include "../core/transfer/TransferClient.hpp"

namespace {

constexpr int POLL_INTERVAL_MS         = 100;
constexpr int PROBE_POLL_INTERVAL_MS   = 20;
constexpr int PROBE_TIMEOUT_MS         = 3000;
constexpr int EXIT_OK                  = 0;
constexpr int EXIT_FAILED              = 1;
constexpr int EXIT_USAGE               = 2;
constexpr int EXIT_CANCELLED           = 3;
constexpr double BYTES_PER_MB          = 1024.0 * 1024.0;

// Set from a signal handler, so it must stay a lock-free atomic. Wrapped in an
// accessor to avoid a mutable namespace-scope variable (guideline 2.4/2.5).
std::atomic<bool>& interruptFlag() noexcept {
    static std::atomic<bool> flag{false};
    return flag;
}

extern "C" void onSignal(int) { interruptFlag().store(true, std::memory_order_release); }

void usage(const char* a0) {
    std::fprintf(stderr,
        "usage: %s --file PATH [--host H] [--port N] [--out result.csv]\n"
        "          [--io-timeout-ms N] [--connect-timeout-ms N] [--attempts N]\n"
        "          [--cancel-after-ms N] [--quiet]\n"
        "       %s --test-connection [--host H] [--port N]\n", a0, a0);
}

std::string human(std::uint64_t b) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(b) / BYTES_PER_MB);
    return std::string(buf);
}

// std::stoi throws on garbage input; a CLI must report that, not terminate.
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

} // namespace

int main(int argc, char** argv) {
    byda::transfer_config cfg;
    std::string out = "result.csv";
    int cancelAfterMs = 0;
    bool quiet = false;
    bool testOnly = false;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](std::string& v) {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", a.c_str());
                return false;
            }
            v = argv[++i];
            return true;
        };
        std::string v;
        int n = 0;
        if (a == "--file") {
            if (!next(v)) return EXIT_USAGE;
            cfg.filePath = v;
        } else if (a == "--host") {
            if (!next(v)) return EXIT_USAGE;
            cfg.host = v;
        } else if (a == "--port") {
            if (!next(v) || !parseIntArg(a, v, 1, 65535, n)) return EXIT_USAGE;
            cfg.port = static_cast<std::uint16_t>(n);
        } else if (a == "--out") {
            if (!next(v)) return EXIT_USAGE;
            out = v;
        } else if (a == "--io-timeout-ms") {
            if (!next(v) || !parseIntArg(a, v, 100, 3600000, cfg.ioTimeoutMs)) return EXIT_USAGE;
        } else if (a == "--connect-timeout-ms") {
            if (!next(v) || !parseIntArg(a, v, 100, 600000, cfg.connectTimeoutMs)) return EXIT_USAGE;
        } else if (a == "--attempts") {
            if (!next(v) || !parseIntArg(a, v, 1, 10, cfg.connectAttempts)) return EXIT_USAGE;
        } else if (a == "--cancel-after-ms") {
            if (!next(v) || !parseIntArg(a, v, 1, 3600000, cancelAfterMs)) return EXIT_USAGE;
        } else if (a == "--quiet") {
            quiet = true;
        } else if (a == "--test-connection") {
            testOnly = true;
        } else if (a == "--help" || a == "-h") {
            usage(argv[0]);
            return EXIT_OK;
        } else {
            std::fprintf(stderr, "unknown option: %s\n", a.c_str());
            usage(argv[0]);
            return EXIT_USAGE;
        }
    }

    // Ctrl-C / docker stop must cancel the transfer and unwind through RAII
    // instead of killing the process mid-write (guideline 22).
    std::signal(SIGINT,  onSignal);
    std::signal(SIGTERM, onSignal);
#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);
#endif
    std::atomic<bool>& interrupted = interruptFlag();

    // Reachability check only: same code path the GUI "Connect" button uses.
    if (testOnly) {
        byda::ConnectionTester tester;
        tester.start(cfg.host, cfg.port, PROBE_TIMEOUT_MS);
        while (tester.busy()) {
            if (interrupted.load(std::memory_order_acquire)) tester.cancel();
            std::this_thread::sleep_for(std::chrono::milliseconds(PROBE_POLL_INTERVAL_MS));
        }
        const bool ok = (tester.status() == byda::ConnectionTester::connection_status::ok);
        std::fprintf(stderr, "[cli] %s: %s\n", ok ? "OK" : "FAIL", tester.message().c_str());
        return ok ? EXIT_OK : EXIT_FAILED;
    }

    if (cfg.filePath.empty()) { usage(argv[0]); return EXIT_USAGE; }

    byda::TransferClient client;
    if (!client.start(cfg)) { std::fprintf(stderr, "already running\n"); return EXIT_FAILED; }

    const auto t0 = std::chrono::steady_clock::now();
    byda::phase last = byda::phase::idle;
    bool cancelRequested = false;

    while (client.running()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(POLL_INTERVAL_MS));

        const long elapsed = static_cast<long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count());

        if (!cancelRequested && interrupted.load(std::memory_order_acquire)) {
            std::fprintf(stderr, "\n[cli] signal received, cancelling\n");
            client.cancel();
            cancelRequested = true;
        }
        if (!cancelRequested && cancelAfterMs > 0 && elapsed >= cancelAfterMs) {
            std::fprintf(stderr, "[cli] requesting cancel\n");
            client.cancel();
            cancelRequested = true;
        }

        const byda::phase p = client.state()._phase.load(std::memory_order_acquire);
        const std::uint64_t sent  = client.state()._bytesSent.load(std::memory_order_relaxed);
        const std::uint64_t total = client.state()._bytesTotal.load(std::memory_order_relaxed);

        if (!quiet && p == byda::phase::uploading && total > 0) {
            std::fprintf(stderr, "\r[cli] upload %5.1f%% (%s / %s)   ",
                         100.0 * static_cast<double>(sent) / static_cast<double>(total),
                         human(sent).c_str(), human(total).c_str());
            std::fflush(stderr);
        }
        if (p != last) {
            if (!quiet) std::fprintf(stderr, "\n[cli] phase -> %s\n", byda::toString(p));
            last = p;
        }
    }
    client.wait();

    for (const std::string& m : client.state().snapshotLog()) {
        std::fprintf(stderr, "[cli] %s\n", m.c_str());
    }

    const byda::phase p = client.state()._phase.load(std::memory_order_acquire);
    if (p != byda::phase::done) {
        std::fprintf(stderr, "[cli] finished as %s: %s\n",
                     byda::toString(p), client.state().lastError().c_str());
        return (p == byda::phase::cancelled) ? EXIT_CANCELLED : EXIT_FAILED;
    }

    if (!client.saveResultTo(out)) {
        std::fprintf(stderr, "[cli] cannot write %s\n", out.c_str());
        return EXIT_FAILED;
    }
    std::fprintf(stderr, "[cli] wrote %s (%zu bytes) in %llu ms\n", out.c_str(),
                 client.resultSize(),
                 static_cast<unsigned long long>(
                     client.state()._elapsedMs.load(std::memory_order_relaxed)));
    return EXIT_OK;
}
