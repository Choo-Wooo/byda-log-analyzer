// Offline harness: parse a file, then persist aggregates + anomalies to SQLite.
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "../../Common/include/byda/Protocol.hpp"
#include "../src/db/StatsRepository.hpp"
#include "../src/parse/LineSplitter.hpp"
#include "../src/parse/StatsCollector.hpp"
#include "../src/util/Logger.hpp"

int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "usage: %s <logfile> <db>\n", argv[0]); return 2; }

    std::ifstream in(argv[1], std::ios::binary);
    if (!in) { std::fprintf(stderr, "cannot open %s\n", argv[1]); return 1; }

    byda::LineSplitter splitter;
    byda::StatsCollector stats;
    std::vector<char> buf(byda::kChunkSize);
    std::uint64_t lineNo = 0, offset = 0, total = 0;

    const std::string startedAt = byda::nowIso8601Utc();
    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::size_t n = static_cast<std::size_t>(in.gcount());
        if (n == 0) break;
        total += n;
        splitter.feed(std::string_view(buf.data(), n), [&](std::string_view l, bool) {
            stats.onLine(l, ++lineNo, offset);
            offset += l.size() + 1;
        });
    }
    splitter.flush([&](std::string_view l, bool) { stats.onLine(l, ++lineNo, offset); });

    byda::StatsRepository repo;
    if (!repo.open(argv[2])) { std::fprintf(stderr, "DB open failed: %s\n", repo.lastError().c_str()); return 3; }

    byda::RunInfo run;
    run.startedAt     = startedAt;
    run.finishedAt    = byda::nowIso8601Utc();
    run.clientAddr    = "local:0";
    run.sourceName    = argv[1];
    run.sourceBytes   = total;
    run.receivedBytes = total;

    std::int64_t runId = -1;
    const bool ok = repo.persist(run, stats, runId);
    std::fprintf(stderr, "[db] persist=%s run_id=%lld patterns=%zu\n",
                 ok ? "OK" : "FAIL", (long long)runId, stats.anomalies().size());
    return ok ? 0 : 4;
}
