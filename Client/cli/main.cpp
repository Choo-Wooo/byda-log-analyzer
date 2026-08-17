// Headless client. Same core as the GUI, so the protocol path is identical.
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "../core/transfer/ConnectionTester.hpp"
#include "../core/transfer/TransferClient.hpp"

namespace {

void usage(const char* a0) {
    std::fprintf(stderr,
        "usage: %s --file PATH [--host H] [--port N] [--out result.csv]\n"
        "          [--io-timeout-ms N] [--cancel-after-ms N] [--quiet]\n"
        "       %s --test-connection [--host H] [--port N]\n", a0, a0);
}

std::string human(std::uint64_t b) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(b) / (1024.0 * 1024.0));
    return std::string(buf);
}

} // namespace

int main(int argc, char** argv) {
    byda::TransferConfig cfg;
    std::string out = "result.csv";
    int cancelAfterMs = 0;
    bool quiet = false;
    bool testOnly = false;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](std::string& v) { if (i + 1 >= argc) return false; v = argv[++i]; return true; };
        std::string v;
        if      (a == "--file"            && next(v)) cfg.filePath    = v;
        else if (a == "--host"            && next(v)) cfg.host        = v;
        else if (a == "--port"            && next(v)) cfg.port        = static_cast<std::uint16_t>(std::stoul(v));
        else if (a == "--out"             && next(v)) out             = v;
        else if (a == "--io-timeout-ms"   && next(v)) cfg.ioTimeoutMs = std::stoi(v);
        else if (a == "--cancel-after-ms" && next(v)) cancelAfterMs   = std::stoi(v);
        else if (a == "--quiet")                      quiet           = true;
        else if (a == "--test-connection")            testOnly        = true;
        else { usage(argv[0]); return 2; }
    }

    // Reachability check only: same code path the GUI "Connect" button uses.
    if (testOnly) {
        byda::ConnectionTester tester;
        tester.start(cfg.host, cfg.port, 3000);
        while (tester.busy()) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const bool ok = (tester.status() == byda::ConnectionTester::Status::Ok);
        std::fprintf(stderr, "[cli] %s: %s\n", ok ? "OK" : "FAIL", tester.message().c_str());
        return ok ? 0 : 1;
    }

    if (cfg.filePath.empty()) { usage(argv[0]); return 2; }

    byda::TransferClient client;
    if (!client.start(cfg)) { std::fprintf(stderr, "already running\n"); return 1; }

    const auto t0 = std::chrono::steady_clock::now();
    byda::Phase last = byda::Phase::Idle;

    while (client.running()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

        if (cancelAfterMs > 0 &&
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count() >= cancelAfterMs) {
            std::fprintf(stderr, "[cli] requesting cancel\n");
            client.cancel();
            cancelAfterMs = 0;
        }

        const byda::Phase p = client.state().phase.load();
        const std::uint64_t sent  = client.state().bytesSent.load();
        const std::uint64_t total = client.state().bytesTotal.load();

        if (!quiet && p == byda::Phase::Uploading && total > 0) {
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

    const byda::Phase p = client.state().phase.load();
    if (p != byda::Phase::Done) {
        std::fprintf(stderr, "[cli] finished as %s: %s\n",
                     byda::toString(p), client.state().lastError().c_str());
        return (p == byda::Phase::Cancelled) ? 3 : 1;
    }

    if (!client.saveResultTo(out)) {
        std::fprintf(stderr, "[cli] cannot write %s\n", out.c_str());
        return 1;
    }
    std::fprintf(stderr, "[cli] wrote %s (%zu bytes) in %llu ms\n", out.c_str(),
                 client.resultCsv().size(),
                 static_cast<unsigned long long>(client.state().elapsedMs.load()));
    return 0;
}
