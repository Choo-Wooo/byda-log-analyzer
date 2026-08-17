// Offline harness: runs the streaming parser over a local file.
// Used to validate parsing/statistics before the network layer exists.
#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "../../Common/include/byda/Protocol.hpp"
#include "../src/parse/LineSplitter.hpp"
#include "../src/parse/StatsCollector.hpp"

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: %s <logfile> [out.csv]\n", argv[0]); return 2; }

    std::ifstream in(argv[1], std::ios::binary);
    if (!in) { std::fprintf(stderr, "cannot open %s\n", argv[1]); return 1; }

    byda::LineSplitter splitter;
    byda::StatsCollector stats;
    std::vector<char> buf(byda::kChunkSize);

    std::uint64_t lineNo = 0, offset = 0, consumed = 0;
    const auto t0 = std::chrono::steady_clock::now();

    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::size_t n = static_cast<std::size_t>(in.gcount());
        if (n == 0) break;
        splitter.feed(std::string_view(buf.data(), n),
                      [&](std::string_view line, bool truncated) {
                          (void)truncated;
                          stats.onLine(line, ++lineNo, offset);
                          offset += line.size() + 1;
                      });
        consumed += n;
    }
    splitter.flush([&](std::string_view line, bool truncated) {
        (void)truncated;
        stats.onLine(line, ++lineNo, offset);
    });

    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0).count();

    std::string csv;
    stats.writeCsv(csv);
    if (argc >= 3) { std::ofstream o(argv[2], std::ios::binary); o.write(csv.data(), static_cast<std::streamsize>(csv.size())); }
    else          { std::fwrite(csv.data(), 1, csv.size(), stdout); }

    std::fprintf(stderr,
                 "[analyze] bytes=%llu lines=%llu valid=%llu anomalies=%llu patterns=%zu %lldms\n",
                 (unsigned long long)consumed, (unsigned long long)stats.totalLines(),
                 (unsigned long long)stats.validLines(), (unsigned long long)stats.anomalyLines(),
                 stats.anomalies().size(), (long long)ms);
    return 0;
}
