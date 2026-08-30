#include "StatsRepository.hpp"

#include <utility>

#include "../util/Logger.hpp"
#include "Schema.hpp"

namespace byda {
namespace {

void bindText(sqlite3_stmt* st, int idx, const std::string& v) {
    // SQLITE_TRANSIENT: sqlite copies the buffer, so our std::string may die freely.
    ::sqlite3_bind_text(st, idx, v.c_str(), static_cast<int>(v.size()), SQLITE_TRANSIENT);
}
void bindI64(sqlite3_stmt* st, int idx, std::uint64_t v) {
    ::sqlite3_bind_int64(st, idx, static_cast<sqlite3_int64>(v));
}

} // namespace

// SQLite tuning. The two numbers that matter are documented where they are set;
// both are chosen against the 50 MB memory budget, not by habit.
void StatsRepository::applyPragmas() {
    // cache_size = -2000 pins SQLite's page cache to 2 MB.
    // Without it the cache can grow tens of MB and break the 50 MB budget.
    execOrThrow(_db.get(),
                "PRAGMA journal_mode = WAL;"
                "PRAGMA synchronous  = NORMAL;"
                "PRAGMA cache_size   = -2000;"
                "PRAGMA temp_store   = MEMORY;"
                "PRAGMA busy_timeout = 3000;"
                "PRAGMA foreign_keys = ON;");
}

void StatsRepository::ensureSchema() {
    execOrThrow(_db.get(), SCHEMA_SQL);

    stmt_handle_t st = prepare(_db.get(), "PRAGMA user_version;");
    int current = 0;
    if (::sqlite3_step(st.get()) == SQLITE_ROW) current = ::sqlite3_column_int(st.get(), 0);
    if (current > 0 && current < SCHEMA_VERSION) {
        // SQLite 는 CHECK 제약을 테이블 재작성 없이 바꿀 수 없다. 기존 파일을 조용히
        // 재작성하지 않고, 무엇이 제한되는지 명시적으로 알린다.
        Logger::instance().warn("db", "schema_outdated",
                                "database schema v" + std::to_string(current) +
                                " < v" + std::to_string(SCHEMA_VERSION) +
                                ": CANCELLED/TIMEOUT 상태의 run 은 기록되지 않는다. "
                                "새 DB 파일을 사용하면 해소된다.");
    }
    if (current < SCHEMA_VERSION) {
        const std::string sql = "PRAGMA user_version = " + std::to_string(SCHEMA_VERSION) + ";";
        execOrThrow(_db.get(), sql.c_str());
    }
}

bool StatsRepository::open(const std::string& path) {
    std::lock_guard<std::mutex> lk(_mu);
    try {
        _db = openDatabase(path);
        applyPragmas();
        ensureSchema();
        Logger::instance().info("SQLite ready: " + path);
        return true;
    } catch (const DbError& e) {
        _lastError = e.what();
        _db.reset();
        Logger::instance().warn(std::string("SQLite disabled (analysis unaffected): ") + e.what());
        return false;
    } catch (const std::exception& e) {
        _lastError = e.what();
        _db.reset();
        Logger::instance().warn(std::string("SQLite disabled: ") + e.what());
        return false;
    }
}

bool StatsRepository::persist(const run_info& run, const StatsCollector& stats,
                              std::int64_t& runIdOut) {
    runIdOut = -1;
    // Whole transaction under one lock: see the class comment in the header.
    std::lock_guard<std::mutex> lk(_mu);
    if (!_db) return false;

    try {
        Transaction tx(_db.get());

        {
            stmt_handle_t st = prepare(_db.get(),
                "INSERT INTO runs(started_at,finished_at,status,client_addr,source_name,"
                "source_bytes,received_bytes,total_lines,valid_lines,anomaly_lines,"
                "duration_ms,peak_rss_kb,server_version) "
                "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)");
            bindText(st.get(), 1, run.startedAt);
            bindText(st.get(), 2, run.finishedAt);
            bindText(st.get(), 3, run.status);
            bindText(st.get(), 4, run.clientAddr);
            bindText(st.get(), 5, run.sourceName);
            bindI64 (st.get(), 6, run.sourceBytes);
            bindI64 (st.get(), 7, run.receivedBytes);
            bindI64 (st.get(), 8, stats.totalLines());
            bindI64 (st.get(), 9, stats.validLines());
            bindI64 (st.get(),10, stats.anomalyLines());
            bindI64 (st.get(),11, run.durationMs);
            bindI64 (st.get(),12, run.peakRssKb);
            bindText(st.get(),13, run.serverVersion);
            if (::sqlite3_step(st.get()) != SQLITE_DONE) {
                throw DbError(::sqlite3_errcode(_db.get()), ::sqlite3_errmsg(_db.get()));
            }
        }
        const std::int64_t runId = ::sqlite3_last_insert_rowid(_db.get());

        // ---- task 1: module x hour ----
        {
            stmt_handle_t st = prepare(_db.get(),
                "INSERT INTO module_hourly(run_id,bucket_utc,module,line_count) VALUES(?,?,?,?)");
            for (const auto& kv : stats.moduleHourly()) {
                const std::string& k = kv.first;         // "date|HH|module"
                const std::size_t p1 = k.find('|');
                const std::size_t p2 = k.find('|', p1 + 1);
                if (p1 == std::string::npos || p2 == std::string::npos) continue;
                const std::string bucket = k.substr(0, p1) + " " + k.substr(p1 + 1, p2 - p1 - 1) + ":00:00";
                const std::string module = k.substr(p2 + 1);

                ::sqlite3_reset(st.get());
                ::sqlite3_clear_bindings(st.get());
                ::sqlite3_bind_int64(st.get(), 1, runId);
                bindText(st.get(), 2, bucket);
                bindText(st.get(), 3, module);
                bindI64 (st.get(), 4, kv.second);
                if (::sqlite3_step(st.get()) != SQLITE_DONE) {
                    throw DbError(::sqlite3_errcode(_db.get()), ::sqlite3_errmsg(_db.get()));
                }
            }
        }

        // ---- task 2: speed stats (Welford state kept so runs stay mergeable) ----
        {
            stmt_handle_t st = prepare(_db.get(),
                "INSERT INTO speed_hourly(run_id,bucket_utc,sample_count,mean_spd,m2_spd,"
                "min_spd,max_spd,outlier_count) VALUES(?,?,?,?,?,?,?,?)");
            auto insertW = [&](const std::string& bucket, const welford& w) {
                ::sqlite3_reset(st.get());
                ::sqlite3_clear_bindings(st.get());
                ::sqlite3_bind_int64 (st.get(), 1, runId);
                bindText(st.get(), 2, bucket);
                bindI64 (st.get(), 3, w.count);
                ::sqlite3_bind_double(st.get(), 4, w.mean);
                ::sqlite3_bind_double(st.get(), 5, w.m2);
                if (w.count > 0) {
                    ::sqlite3_bind_double(st.get(), 6, w.minV);
                    ::sqlite3_bind_double(st.get(), 7, w.maxV);
                }
                bindI64(st.get(), 8, w.outliers);
                if (::sqlite3_step(st.get()) != SQLITE_DONE) {
                    throw DbError(::sqlite3_errcode(_db.get()), ::sqlite3_errmsg(_db.get()));
                }
            };
            insertW(std::string(), stats.speedTotal());     // '' == whole-run row
            for (const auto& kv : stats.speedHourly()) insertW(kv.first, kv.second);
        }

        // ---- anomalies: pattern dictionary + per-run events ----
        {
            stmt_handle_t up = prepare(_db.get(),
                "INSERT INTO anomaly_patterns(fingerprint,category,error_code,module,sample_text,"
                "sample_truncated,first_seen_at,last_seen_at,total_hits) VALUES(?,?,?,?,?,?,?,?,?) "
                "ON CONFLICT(fingerprint) DO UPDATE SET "
                "  last_seen_at = excluded.last_seen_at,"
                "  total_hits   = total_hits + excluded.total_hits");
            stmt_handle_t sel = prepare(_db.get(),
                "SELECT pattern_id FROM anomaly_patterns WHERE fingerprint = ?");
            stmt_handle_t ev = prepare(_db.get(),
                "INSERT INTO anomaly_events(run_id,pattern_id,hit_count,first_line_no,"
                "last_line_no,first_byte_off,log_ts) VALUES(?,?,?,?,?,?,?)");

            for (const auto& kv : stats.anomalies()) {
                const anomaly_accum& a = kv.second;

                ::sqlite3_reset(up.get());
                ::sqlite3_clear_bindings(up.get());
                bindText(up.get(), 1, a.fingerprint);
                bindText(up.get(), 2, std::string(toString(a.category)));
                bindText(up.get(), 3, std::string(toString(a.error)));
                if (a.module.empty()) ::sqlite3_bind_null(up.get(), 4);
                else                  bindText(up.get(), 4, a.module);
                bindText(up.get(), 5, a.sample);
                ::sqlite3_bind_int(up.get(), 6, a.truncated ? 1 : 0);
                bindText(up.get(), 7, run.startedAt);
                bindText(up.get(), 8, run.finishedAt);
                bindI64 (up.get(), 9, a.hits);
                if (::sqlite3_step(up.get()) != SQLITE_DONE) {
                    throw DbError(::sqlite3_errcode(_db.get()), ::sqlite3_errmsg(_db.get()));
                }

                ::sqlite3_reset(sel.get());
                ::sqlite3_clear_bindings(sel.get());
                bindText(sel.get(), 1, a.fingerprint);
                std::int64_t patternId = -1;
                if (::sqlite3_step(sel.get()) == SQLITE_ROW) {
                    patternId = ::sqlite3_column_int64(sel.get(), 0);
                }
                if (patternId < 0) continue;

                ::sqlite3_reset(ev.get());
                ::sqlite3_clear_bindings(ev.get());
                ::sqlite3_bind_int64(ev.get(), 1, runId);
                ::sqlite3_bind_int64(ev.get(), 2, patternId);
                bindI64(ev.get(), 3, a.hits);
                bindI64(ev.get(), 4, a.firstLine);
                bindI64(ev.get(), 5, a.lastLine);
                bindI64(ev.get(), 6, a.firstOffset);
                if (a.logTs.empty()) ::sqlite3_bind_null(ev.get(), 7);
                else                 bindText(ev.get(), 7, a.logTs);
                if (::sqlite3_step(ev.get()) != SQLITE_DONE) {
                    throw DbError(::sqlite3_errcode(_db.get()), ::sqlite3_errmsg(_db.get()));
                }
            }
        }

        // ---- parse error histogram ----
        {
            stmt_handle_t st = prepare(_db.get(),
                "INSERT INTO parse_errors(run_id,error_code,count) VALUES(?,?,?)");
            const auto& counts = stats.errorCounts();
            for (std::size_t i = 0; i < PARSE_ERROR_COUNT; ++i) {
                if (counts[i] == 0) continue;
                ::sqlite3_reset(st.get());
                ::sqlite3_clear_bindings(st.get());
                ::sqlite3_bind_int64(st.get(), 1, runId);
                bindText(st.get(), 2, std::string(toString(static_cast<parse_error>(i))));
                bindI64 (st.get(), 3, counts[i]);
                if (::sqlite3_step(st.get()) != SQLITE_DONE) {
                    throw DbError(::sqlite3_errcode(_db.get()), ::sqlite3_errmsg(_db.get()));
                }
            }
        }

        tx.commit();
        runIdOut = runId;
        return true;
    } catch (const std::exception& e) {
        _lastError = e.what();
        Logger::instance().warn(std::string("DB persist failed (result unaffected): ") + e.what());
        return false;   // Transaction dtor already rolled back
    }
}

} // namespace byda
