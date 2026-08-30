// Unit tests for the never-crash parser. Exercises every corruption family
// found in the real 500 MB log plus hostile synthetic input.
#include <string>
#include <vector>

#include "../src/parse/LogParser.hpp"
#include "../src/parse/StatsCollector.hpp"
#include "TestSupport.hpp"

using byda::parse_error;

namespace {

void expectError(const std::string& line, parse_error want, const char* what) {
    parse_error err = parse_error::ok;
    const auto r = byda::parseLine(line, err);
    byda_test::expect(!r.has_value() && err == want, what);
    if (err != want) {
        std::fprintf(stderr, "    got=%s want=%s line=[%s]\n", byda::toString(err),
                     byda::toString(want), line.c_str());
    }
}

const char* const VALID_LINE =
    "[2026-06-19_22:00:00.045000][7710][30482][1885246073] "
    "BYDA::RadarTrackNodeState: node_state_synced: nodeUID[47], rfLane[3], lockState[1->0]";

} // namespace

BYDA_TEST(TDD_parserAcceptsWellFormedLine) {
    parse_error err = parse_error::ok;
    const auto r = byda::parseLine(VALID_LINE, err);
    byda_test::expect(r.has_value(), "valid line parses");
    if (!r) return;
    byda_test::expect(r->module == "RadarTrackNodeState", "module extracted");
    byda_test::expectEq(r->hour, 22, "hour extracted");
    byda_test::expect(r->date == "2026-06-19", "date extracted");
}

BYDA_TEST(TDD_parserDetectsTheFourCorruptionFamilies) {
    expectError("2026-06-19_22:20:00.111111][7710][30482][1885246073] BYDA::HeadBraceLoss: raw[9]",
                parse_error::no_leading_bracket, "HeadBraceLoss detected");
    expectError("[2026-06-19_22:05:00.123456][7710][30482][1885246073 BYDA::OpenBraceLeak: rfLane[3]",
                parse_error::unclosed_bracket, "OpenBraceLeak detected");
    expectError("[2026-06-19_22:15:00.000000] !@#$RAW_FRAME_DECODE_FAILURE_GARBAGE_OCTETS%^&*()",
                parse_error::no_module_tag, "garbage octets detected");
    expectError("[2026-06-19_99:99:99.000000][1][2][3] BYDA::X: y",
                parse_error::bad_timestamp, "impossible timestamp detected");
}

BYDA_TEST(TDD_parserValidatesEveryTimestampField) {
    // Regression: only the hour used to be range-checked.
    expectError("[2026-06-19_22:71:00.000000][1][2][3] BYDA::X: y",
                parse_error::bad_timestamp, "minute out of range detected");
    expectError("[2026-06-19_22:00:99.000000][1][2][3] BYDA::X: y",
                parse_error::bad_timestamp, "second out of range detected");
    expectError("[2026-13-19_22:00:00.000000][1][2][3] BYDA::X: y",
                parse_error::bad_timestamp, "month out of range detected");
    expectError("[2026-06-19 22:00:00.000000][1][2][3] BYDA::X: y",
                parse_error::bad_timestamp, "wrong separator detected");
}

BYDA_TEST(TDD_numericExtractionAcceptsRealMeasurements) {
    double v = 0.0;
    parse_error err = parse_error::ok;
    const std::string spd =
        "[2026-06-19_22:00:00.309000][7710][30482][1885246073] "
        "BYDA::BeamSteerCtrlUnitImpl: unitAddr[4181], spd[137500.000000], advDelta[62750.000000]";
    byda_test::expect(byda::extractNumeric(spd, "spd", v, err) && v == 137500.0, "spd extracted");
}

BYDA_TEST(TDD_numericExtractionRejectsOutOfRangeAndGarbage) {
    double v = 0.0;
    parse_error err = parse_error::ok;
    const std::string huge =
        "[2026-06-19_22:25:00.999999][7710][30482][1885246073] "
        "BYDA::BeyondLimit: spd[888888888888888888888.88]";
    byda_test::expect(!byda::extractNumeric(huge, "spd", v, err) && err == parse_error::out_of_range,
                      "absurd spd rejected as OutOfRange");

    v = 0.0; err = parse_error::ok;
    const std::string bad =
        "[2026-06-19_22:10:00.654321][7710][30482][1885246073] "
        "BYDA::CorruptPayload: nodeUID[NONE], rfLane[X]";
    byda_test::expect(!byda::extractNumeric(bad, "nodeUID", v, err) && err == parse_error::bad_number,
                      "non-numeric field rejected as BadNumber");
}

BYDA_TEST(TDD_numericExtractionRejectsStrtodExotica) {
    // Regression: strtod happily accepts hex, inf/nan and leading blanks, which
    // would have entered the statistics as real measurements.
    const char* const exotic[] = {
        "BYDA::X: spd[0x1A]", "BYDA::X: spd[inf]", "BYDA::X: spd[nan]",
        "BYDA::X: spd[  12.5]", "BYDA::X: spd[12.5.5]", "BYDA::X: spd[1e]",
    };
    for (const char* line : exotic) {
        double v = 0.0;
        parse_error err = parse_error::ok;
        byda_test::expect(!byda::extractNumeric(line, "spd", v, err) &&
                              err == parse_error::bad_number,
                          "exotic strtod input rejected");
    }
}

BYDA_TEST(TDD_numericExtractionTreatsUnderflowAsUsable) {
    // Regression: a denormal set ERANGE and was misreported as OutOfRange.
    double v = 1.0;
    parse_error err = parse_error::ok;
    const bool ok = byda::extractNumeric("BYDA::X: spd[1e-320]", "spd", v, err);
    byda_test::expect(ok, "denormal value is accepted");
    byda_test::expect(err == parse_error::ok, "denormal is not an anomaly");
}

BYDA_TEST(TDD_parserSurvivesHostileInput) {
    const std::vector<std::string> nasty = {
        "", " ", "\t", "[", "[]", "[[[[[[", "]]]]]]",
        "[2026-06-19_22:00:00.000000]",
        "[2026-06-19_22:00:00.000000][1][2][3]",
        "[not-a-timestamp][1][2][3] BYDA::X: y",
        "[2026-06-19_22:00:00.000000][a][b][c] BYDA::X: y",
        std::string(20000, 'A'),
        std::string("[2026-06-19_22:00:00.000000][1][2][3] BYDA::") + std::string(5000, 'M'),
        std::string("\x01\x02\x03\xff\xfe", 5),
    };
    for (const std::string& s : nasty) {
        parse_error err = parse_error::ok;
        (void)byda::parseLine(s, err);
        double v = 0.0;
        parse_error e2 = parse_error::ok;
        (void)byda::extractNumeric(s, "spd", v, e2);
    }
    byda_test::expect(true, "hostile input survived without crashing");
}

BYDA_TEST(TDD_statsCollectorAggregatesMixedStream) {
    byda::StatsCollector st;
    st.onLine("[2026-06-19_22:00:00.000000][1][2][3] BYDA::M: spd[100.0]", 1, 0);
    st.onLine("[2026-06-19_22:00:00.000000][1][2][3] BYDA::M: spd[200.0]", 2, 0);
    st.onLine("garbage", 3, 0);
    byda_test::expectEq(st.totalLines(), 3u, "total counted");
    byda_test::expectEq(st.anomalyLines(), 1u, "anomaly counted");
    byda_test::expectEq(st.speedTotal().count, 2u, "two speed samples");
    byda_test::expectEq(st.speedTotal().mean, 150.0, "mean is 150");
}

BYDA_TEST(TDD_statsCollectorRecordsTruncatedLineAsOversize) {
    byda::StatsCollector st;
    st.onLine("[2026-06-19_22:00:00.000000][1][2][3] BYDA::M: spd[100.0]", 1, 0, true);
    byda_test::expectEq(st.truncatedLines(), 1u, "truncated line counted");
    byda_test::expectEq(st.anomalyLines(), 1u, "truncated line is an anomaly");
    std::string csv;
    st.writeCsv(csv);
    byda_test::expect(csv.find("OVERSIZE") != std::string::npos, "OVERSIZE category emitted");
    byda_test::expect(csv.find("LineTooLong") != std::string::npos, "LineTooLong error emitted");
}

int main() { return byda_test::runAll("parser"); }
