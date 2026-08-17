#ifndef BYDA_STATS_REPOSITORY_HPP
#define BYDA_STATS_REPOSITORY_HPP

#include <cstdint>
#include <string>

#include "../parse/StatsCollector.hpp"
#include "SqliteRaii.hpp"

namespace byda {

struct RunInfo {
    std::string   startedAt;
    std::string   finishedAt;
    std::string   status = "COMPLETED";
    std::string   clientAddr;
    std::string   sourceName;
    std::uint64_t sourceBytes   = 0;
    std::uint64_t receivedBytes = 0;
    std::uint64_t durationMs    = 0;
    std::uint64_t peakRssKb     = 0;
    std::string   serverVersion = "1.0.0";
};

// Persists aggregates + anomalies. Never the raw log.
// Every public method reports failure by returning false; it never lets a DB
// problem propagate into the analysis path (design doc 9.8).
class StatsRepository {
public:
    StatsRepository() = default;

    bool open(const std::string& path);   // false -> caller runs in DB-disabled mode
    bool enabled() const noexcept { return static_cast<bool>(db_); }
    void close() noexcept { db_.reset(); }

    // Single short transaction at the end of the analysis.
    bool persist(const RunInfo& run, const StatsCollector& stats, std::int64_t& runIdOut);

    const std::string& lastError() const noexcept { return lastError_; }

private:
    void applyPragmas();
    void ensureSchema();

    DbHandle    db_;
    std::string lastError_;
};

} // namespace byda
#endif
