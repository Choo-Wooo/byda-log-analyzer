#ifndef BYDA_STATS_COLLECTOR_HPP
#define BYDA_STATS_COLLECTOR_HPP

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>

#include "LogParser.hpp"
#include "ParseError.hpp"

namespace byda {

// Welford online mean/variance: numerically stable over millions of samples
// and mergeable across runs (see design doc 3.6 / 9.3).
struct Welford {
    std::uint64_t count = 0;
    double mean = 0.0;
    double m2   = 0.0;
    double minV = 0.0;
    double maxV = 0.0;
    std::uint64_t outliers = 0;

    void add(double x) noexcept {
        if (count == 0) { minV = maxV = x; }
        else { if (x < minV) minV = x; if (x > maxV) maxV = x; }
        ++count;
        const double delta = x - mean;
        mean += delta / static_cast<double>(count);
        m2   += delta * (x - mean);
    }
    double variance() const noexcept {
        return (count > 1) ? m2 / static_cast<double>(count - 1) : 0.0;
    }
    double stddev() const noexcept;
};

struct AnomalyAccum {
    std::string   fingerprint;
    std::string   sample;
    bool          truncated = false;
    AnomalyCategory category = AnomalyCategory::Unknown;
    ParseError    error = ParseError::Ok;
    std::string   module;          // empty when unknown
    std::uint64_t hits = 0;
    std::uint64_t firstLine = 0;
    std::uint64_t lastLine  = 0;
    std::uint64_t firstOffset = 0;
    std::string   logTs;
};

class StatsCollector {
public:
    // Bounds memory even for pathological input (design doc 9.6).
    static constexpr std::size_t kMaxDistinctPatterns = 1000;

    void onLine(std::string_view line, std::uint64_t lineNo, std::uint64_t byteOffset);

    // --- accessors ---
    std::uint64_t totalLines()   const noexcept { return totalLines_; }
    std::uint64_t validLines()   const noexcept { return validLines_; }
    std::uint64_t anomalyLines() const noexcept { return anomalyLines_; }
    std::uint64_t emptyLines()   const noexcept { return emptyLines_; }

    const std::map<std::string, std::uint64_t>& moduleHourly() const noexcept { return moduleHourly_; }
    const std::map<std::string, Welford>&       speedHourly()  const noexcept { return speedHourly_; }
    const Welford&                              speedTotal()   const noexcept { return speedTotal_; }
    const std::unordered_map<std::string, AnomalyAccum>& anomalies() const noexcept { return anomalies_; }
    const std::array<std::uint64_t, kParseErrorCount>& errorCounts() const noexcept { return errorCounts_; }
    std::uint64_t droppedPatterns() const noexcept { return droppedPatterns_; }

    // Serializes the full report (design doc 3.8). Appends to out.
    void writeCsv(std::string& out) const;

private:
    void recordAnomaly(std::string_view line, ParseError err, std::string_view module,
                       std::uint64_t lineNo, std::uint64_t byteOffset,
                       std::string_view logTs);

    std::uint64_t totalLines_   = 0;
    std::uint64_t validLines_   = 0;
    std::uint64_t anomalyLines_ = 0;
    std::uint64_t emptyLines_   = 0;

    // key: "date|HH|module" - ordered map keeps CSV output deterministic.
    std::map<std::string, std::uint64_t> moduleHourly_;
    std::map<std::string, Welford>       speedHourly_;   // key: "date HH:00:00"
    Welford                              speedTotal_;

    std::unordered_map<std::string, AnomalyAccum> anomalies_;
    std::uint64_t droppedPatterns_ = 0;

    std::array<std::uint64_t, kParseErrorCount> errorCounts_{};
};

} // namespace byda
#endif
