// Line splitting is where byte accounting and the OVERSIZE verdict are decided,
// so it gets its own suite: boundaries, CRLF, offsets, truncation.
#include <string>
#include <vector>

#include "../src/parse/LineSplitter.hpp"
#include "TestSupport.hpp"

using byda::LineSplitter;
using byda::split_line;

namespace {

struct captured {
    std::string   text;
    bool          truncated;
    std::uint64_t offset;
};

std::vector<captured> split(const std::string& data, std::size_t chunkSize) {
    LineSplitter sp;
    std::vector<captured> out;
    auto sink = [&](const split_line& l) {
        out.push_back(captured{std::string(l.text), l.truncated, l.offset});
    };
    for (std::size_t at = 0; at < data.size(); at += chunkSize) {
        sp.feed(std::string_view(data.data() + at, std::min(chunkSize, data.size() - at)), sink);
    }
    sp.flush(sink);
    return out;
}

} // namespace

BYDA_TEST(TDD_splitterHandlesEveryChunkBoundary) {
    const std::string data = "line1\nline2\nline3";
    for (std::size_t chunk = 1; chunk <= data.size(); ++chunk) {
        const auto got = split(data, chunk);
        byda_test::expect(got.size() == 3 && got[0].text == "line1" && got[1].text == "line2" &&
                              got[2].text == "line3",
                          "three lines survive any chunk size");
    }
}

BYDA_TEST(TDD_splitterReportsExactByteOffsets) {
    // CRLF line endings used to be invisible to the offset accounting.
    const std::string data = "aaa\r\nbb\r\nc\r\n";
    for (std::size_t chunk = 1; chunk <= data.size(); ++chunk) {
        const auto got = split(data, chunk);
        byda_test::expect(got.size() == 3, "three CRLF lines");
        if (got.size() != 3) continue;
        byda_test::expectEq(got[0].offset, 0u, "first line starts at 0");
        byda_test::expectEq(got[1].offset, 5u, "second line starts after CRLF");
        byda_test::expectEq(got[2].offset, 9u, "third line starts after CRLF");
        byda_test::expect(got[0].text == "aaa" && got[1].text == "bb" && got[2].text == "c",
                          "CR is trimmed from the payload");
    }
}

BYDA_TEST(TDD_splitterFlagsOversizeLineInsideOneChunk) {
    // Regression: a line longer than MAX_LINE that arrived whole in one chunk was
    // reported as a normal line, so LineTooLong could never be produced.
    const std::string data = std::string(LineSplitter::MAX_LINE + 100, 'A') + "\nshort\n";
    const auto got = split(data, data.size());
    byda_test::expect(got.size() == 2, "two lines emitted");
    if (got.size() < 2) return;
    byda_test::expect(got[0].truncated, "oversize line is flagged truncated");
    byda_test::expectEq(got[0].text.size(), LineSplitter::MAX_LINE, "payload is capped");
    byda_test::expect(!got[1].truncated, "the following line is not flagged");
    byda_test::expectEq(got[1].offset, LineSplitter::MAX_LINE + 101, "offset skips the long line");
}

BYDA_TEST(TDD_splitterFlagsOversizeLineAcrossChunks) {
    const std::string data = std::string(LineSplitter::MAX_LINE + 100, 'B') + "\n";
    const auto got = split(data, 1000);
    byda_test::expect(got.size() == 1 && got[0].truncated, "straddling oversize line is flagged");
    byda_test::expect(got.empty() || got[0].text.size() <= LineSplitter::MAX_LINE,
                      "payload stays bounded");
}

BYDA_TEST(TDD_splitterBoundsRunawayLineWithoutNewline) {
    const std::string blob(100000, 'X');
    const auto got = split(blob, 4096);
    byda_test::expect(got.size() == 1, "one flushed line");
    if (got.empty()) return;
    byda_test::expect(got[0].text.size() <= LineSplitter::MAX_LINE, "runaway line capped");
    byda_test::expect(got[0].truncated, "runaway line reported as truncated");
}

int main() { return byda_test::runAll("splitter"); }
