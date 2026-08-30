#pragma once
#include <cstdint>
#include <mutex>
#include <string>

#include "../parse/StatsCollector.hpp"
#include "SqliteRaii.hpp"

namespace byda {

/// @brief Descriptive metadata of one analysis run, persisted next to the aggregates.
struct run_info {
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

/**
 * @brief Persists aggregates + anomalies. Never the raw log.
 * Every public method reports failure by returning false; it never lets a DB
 * problem propagate into the analysis path (design doc 9.8).
 *
 * Thread safety: one instance is shared by every session thread, so all access to
 * the sqlite connection (and to _lastError) is serialized by _mu. Serialization is
 * required, not merely defensive: sqlite's own FULLMUTEX makes a single call safe
 * but does NOT make our multi-statement transaction atomic - two concurrent
 * persists on one connection would nest BEGIN IMMEDIATE and read each other's
 * sqlite3_last_insert_rowid(). A run inserts a few thousand rows in a few ms, so
 * the contention cost is irrelevant compared to the correctness it buys.
 */
class StatsRepository {
public:
    StatsRepository() = default;

    /// @brief Opens (or creates) the database and applies schema + pragmas.
    /// @param path file path; its parent directory must exist
    /// @return false when persistence is unavailable; the caller keeps analysing
    bool open(const std::string& path);
    bool enabled() const noexcept {
        std::lock_guard<std::mutex> lk(_mu);
        return static_cast<bool>(_db);
    }
    void close() noexcept {
        std::lock_guard<std::mutex> lk(_mu);
        _db.reset();
    }

    /// @brief Single short transaction at the end of the analysis.
    /// @brief Stores one run and its aggregates in a single transaction.
    /// @param run      run metadata
    /// @param stats    aggregates to persist
    /// @param runIdOut row id of the inserted run, -1 on failure
    /// @return false on any DB error; the analysis result is unaffected
    bool persist(const run_info& run, const StatsCollector& stats, std::int64_t& runIdOut);

    std::string lastError() const {
        std::lock_guard<std::mutex> lk(_mu);
        return _lastError;
    }

private:
    void applyPragmas();      // callers hold _mu
    void ensureSchema();      // callers hold _mu

    mutable std::mutex _mu;
    db_handle_t    _db;
    std::string _lastError;
};

} // namespace byda
