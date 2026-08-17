// Unit tests for the never-crash parser. Exercises every corruption family
// found in the real 500 MB log plus hostile synthetic input.
#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

#include "../src/parse/LineSplitter.hpp"
#include "../src/parse/LogParser.hpp"
#include "../src/parse/StatsCollector.hpp"

namespace {

int g_failed = 0;

void check(bool cond, const char* what) {
    if (!cond) { std::fprintf(stderr, "FAIL: %s\n", what); ++g_failed; }
}

void expectError(const std::string& line, byda::ParseError want, const char* what) {
    byda::ParseError err = byda::ParseError::Ok;
    const auto r = byda::parseLine(line, err);
    check(!r.has_value() && err == want, what);
    if (err != want) {
        std::fprintf(stderr, "  got=%s want=%s line=[%s]\n",
                     byda::toString(err), byda::toString(want), line.c_str());
    }
}

} // namespace

int main() {
    using byda::ParseError;

    // ---- happy path ----
    {
        const std::string good =
            "[2026-06-19_22:00:00.045000][7710][30482][1885246073] "
            "BYDA::RadarTrackNodeState: node_state_synced: nodeUID[47], rfLane[3], lockState[1->0]";
        ParseError err = ParseError::Ok;
        const auto r = byda::parseLine(good, err);
        check(r.has_value(), "valid line parses");
        if (r) {
            check(r->module == "RadarTrackNodeState", "module extracted");
            check(r->hour == 22, "hour extracted");
            check(r->date == "2026-06-19", "date extracted");
        }
    }

    // ---- the four poison families from the real file ----
    expectError("2026-06-19_22:20:00.111111][7710][30482][1885246073] BYDA::HeadBraceLoss: raw[9]",
                ParseError::NoLeadingBracket, "HeadBraceLoss detected");

    expectError("[2026-06-19_22:05:00.123456][7710][30482][1885246073 BYDA::OpenBraceLeak: rfLane[3]",
                ParseError::UnclosedBracket, "OpenBraceLeak detected");

    expectError("[2026-06-19_22:15:00.000000] !@#$RAW_FRAME_DECODE_FAILURE_GARBAGE_OCTETS%^&*()",
                ParseError::NoModuleTag, "garbage octets detected");

    // ---- numeric extraction ----
    {
        double v = 0.0;
        ParseError err = ParseError::Ok;
        const std::string spd =
            "[2026-06-19_22:00:00.309000][7710][30482][1885246073] "
            "BYDA::BeamSteerCtrlUnitImpl: unitAddr[4181], spd[137500.000000], advDelta[62750.000000]";
        check(byda::extractNumeric(spd, "spd", v, err) && v == 137500.0, "spd extracted");

        const std::string huge =
            "[2026-06-19_22:25:00.999999][7710][30482][1885246073] "
            "BYDA::BeyondLimit: spd[888888888888888888888.88]";
        v = 0.0; err = ParseError::Ok;
        check(!byda::extractNumeric(huge, "spd", v, err) && err == ParseError::OutOfRange,
              "absurd spd rejected as OutOfRange");

        const std::string bad =
            "[2026-06-19_22:10:00.654321][7710][30482][1885246073] "
            "BYDA::CorruptPayload: nodeUID[NONE], rfLane[X]";
        v = 0.0; err = ParseError::Ok;
        check(!byda::extractNumeric(bad, "nodeUID", v, err) && err == ParseError::BadNumber,
              "non-numeric field rejected as BadNumber");
    }

    // ---- hostile input must not crash ----
    {
        const std::vector<std::string> nasty = {
            "", " ", "\t", "[", "[]", "[[[[[[", "]]]]]]",
            "[2026-06-19_22:00:00.000000]",
            "[2026-06-19_22:00:00.000000][1][2][3]",
            "[2026-06-19_99:99:99.000000][1][2][3] BYDA::X: y",
            "[not-a-timestamp][1][2][3] BYDA::X: y",
            "[2026-06-19_22:00:00.000000][a][b][c] BYDA::X: y",
            std::string(20000, 'A'),
            std::string("[2026-06-19_22:00:00.000000][1][2][3] BYDA::") + std::string(5000, 'M'),
            std::string("\x01\x02\x03\xff\xfe", 5),
        };
        for (const std::string& s : nasty) {
            ParseError err = ParseError::Ok;
            const auto r = byda::parseLine(s, err);
            (void)r;
            double v = 0.0;
            ParseError e2 = ParseError::Ok;
            (void)byda::extractNumeric(s, "spd", v, e2);
        }
        check(true, "hostile input survived without crashing");
    }

    // ---- line splitter across chunk boundaries ----
    {
        const std::string data = "line1\nline2\nline3";
        for (std::size_t split = 1; split < data.size(); ++split) {
            byda::LineSplitter sp;
            std::vector<std::string> got;
            auto sink = [&](std::string_view l, bool) { got.emplace_back(l); };
            sp.feed(std::string_view(data.data(), split), sink);
            sp.feed(std::string_view(data.data() + split, data.size() - split), sink);
            sp.flush(sink);
            check(got.size() == 3 && got[0] == "line1" && got[1] == "line2" && got[2] == "line3",
                  "splitter handles every boundary");
        }
    }

    // ---- runaway line is bounded, not fatal ----
    {
        byda::LineSplitter sp;
        std::size_t emitted = 0;
        auto sink = [&](std::string_view l, bool) { emitted += l.size(); };
        const std::string blob(100000, 'X');
        sp.feed(blob, sink);
        sp.flush(sink);
        check(emitted <= byda::LineSplitter::kMaxLine, "runaway line capped at kMaxLine");
    }

    // ---- statistics on a mixed stream ----
    {
        byda::StatsCollector st;
        st.onLine("[2026-06-19_22:00:00.000000][1][2][3] BYDA::M: spd[100.0]", 1, 0);
        st.onLine("[2026-06-19_22:00:00.000000][1][2][3] BYDA::M: spd[200.0]", 2, 0);
        st.onLine("garbage", 3, 0);
        check(st.totalLines() == 3, "total counted");
        check(st.anomalyLines() == 1, "anomaly counted");
        check(st.speedTotal().count == 2, "two speed samples");
        check(st.speedTotal().mean == 150.0, "mean is 150");
    }

    if (g_failed == 0) std::fprintf(stderr, "all parser tests passed\n");
    else               std::fprintf(stderr, "%d test(s) failed\n", g_failed);
    return g_failed == 0 ? 0 : 1;
}
