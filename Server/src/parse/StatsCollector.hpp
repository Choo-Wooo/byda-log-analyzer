#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>

#include "LogParser.hpp"
#include "ParseError.hpp"

namespace byda {

/**
 * @brief Welford online mean/variance: numerically stable over millions of samples
 * and mergeable across runs (see design doc 3.6 / 9.3).
 */
struct welford {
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

/// @brief Accumulated evidence for one distinct anomaly fingerprint.
struct anomaly_accum {
    std::string   fingerprint;
    std::string   sample;
    bool          truncated = false;
    anomaly_category category = anomaly_category::unknown;
    parse_error    error = parse_error::ok;
    std::string   module;          // empty when unknown
    std::uint64_t hits = 0;
    std::uint64_t firstLine = 0;
    std::uint64_t lastLine  = 0;
    std::uint64_t firstOffset = 0;
    std::string   logTs;
};

/// @brief Streaming aggregator: module/hour counts, speed statistics and anomalies.
class StatsCollector {
public:
    /// @brief Bounds memory even for pathological input (design doc 9.6).
    static constexpr std::size_t MAX_DISTINCT_PATTERNS = 1000;
    /**
     * @brief Hostile input must not be able to grow the aggregation maps without limit.
     * 24 h x 366 d of buckets is far beyond any real log, yet keeps the maps small.
     */
    static constexpr std::size_t MAX_SPEED_BUCKETS  = 8784;
    static constexpr std::size_t MAX_MODULE_BUCKETS = 50000;

    /**
     * @brief truncated == true means the line exceeded LineSplitter::MAX_LINE and was cut;
     * it is recorded as an OVERSIZE anomaly instead of being parsed.
     */
    /// @param line       line payload, without the newline
    /// @param lineNo     1-based line number, used in anomaly evidence
    /// @param byteOffset byte offset of the line in the original stream
    /// @param truncated  true when the line exceeded LineSplitter::MAX_LINE
    void onLine(std::string_view line, std::uint64_t lineNo, std::uint64_t byteOffset,
                bool truncated = false);

    /// @brief --- accessors ---
    std::uint64_t totalLines()   const noexcept { return _totalLines; }
    std::uint64_t validLines()   const noexcept { return _validLines; }
    std::uint64_t anomalyLines() const noexcept { return _anomalyLines; }
    std::uint64_t emptyLines()   const noexcept { return _emptyLines; }

    const std::map<std::string, std::uint64_t>& moduleHourly() const noexcept { return _moduleHourly; }
    const std::map<std::string, welford>&       speedHourly()  const noexcept { return _speedHourly; }
    const welford&                              speedTotal()   const noexcept { return _speedTotal; }
    const std::unordered_map<std::string, anomaly_accum>& anomalies() const noexcept { return _anomalies; }
    const std::array<std::uint64_t, PARSE_ERROR_COUNT>& errorCounts() const noexcept { return _errorCounts; }
    std::uint64_t droppedPatterns() const noexcept { return _droppedPatterns; }
    std::uint64_t droppedBuckets()  const noexcept { return _droppedBuckets; }
    std::uint64_t truncatedLines()  const noexcept { return _truncatedLines; }

    /// @brief Serializes the full report (design doc 3.8). Appends to out.
    void writeCsv(std::string& out) const;

private:
    void     bumpModuleBucket(const std::string& key);
    welford* speedBucket(const std::string& key);   // nullptr once the cap is hit
    void recordAnomaly(std::string_view line, parse_error err, std::string_view module,
                       std::uint64_t lineNo, std::uint64_t byteOffset,
                       std::string_view logTs);

    std::uint64_t _totalLines   = 0;
    std::uint64_t _validLines   = 0;
    std::uint64_t _anomalyLines = 0;
    std::uint64_t _emptyLines   = 0;

    /// @brief key: "date|HH|module" - ordered map keeps CSV output deterministic.
    std::map<std::string, std::uint64_t> _moduleHourly;
    std::map<std::string, welford>       _speedHourly;   // key: "date HH:00:00"
    welford                              _speedTotal;

    std::unordered_map<std::string, anomaly_accum> _anomalies;
    std::uint64_t _droppedPatterns = 0;
    std::uint64_t _droppedBuckets  = 0;
    std::uint64_t _truncatedLines  = 0;

    std::array<std::uint64_t, PARSE_ERROR_COUNT> _errorCounts{};
};

} // namespace byda
