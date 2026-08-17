#!/usr/bin/env bash
# Prints everything worth knowing about a BYDA stats database.
#
#   ./scripts/db_report.sh [path-to.db]         local file (default ./byda.db)
#   ./scripts/db_report.sh --docker             read the DB out of the compose volume
set -u

DB="${1:-./byda.db}"
TMP=""

if [ "$DB" = "--docker" ]; then
    VOL="$(docker volume ls --format '{{.Name}}' | grep -m1 'byda-db' || true)"
    if [ -z "$VOL" ]; then
        echo "no byda-db volume found (is the stack up?)" >&2
        exit 1
    fi
    TMP="$(mktemp -d)"
    # Copy out rather than query in place: the server may hold a WAL lock.
    docker run --rm -v "$VOL":/db -v "$TMP":/host ubuntu:20.04 \
        sh -c 'cp /db/byda.db* /host/ 2>/dev/null' || true
    DB="$TMP/byda.db"
    echo "# source: docker volume $VOL"
fi

if [ ! -f "$DB" ]; then
    echo "database not found: $DB" >&2
    echo "hint: start the server with --db ./byda.db (the default path needs root)" >&2
    exit 1
fi

command -v sqlite3 >/dev/null || { echo "sqlite3 CLI not installed" >&2; exit 1; }

q() { sqlite3 -header -column "$DB" "$1"; }

echo "=============================================================="
echo " BYDA database report : $DB"
echo " size                 : $(stat -c%s "$DB") bytes"
echo " schema version       : $(sqlite3 "$DB" 'PRAGMA user_version;')"
echo " integrity            : $(sqlite3 "$DB" 'PRAGMA integrity_check;')"
echo "=============================================================="

echo
echo "--- analysis runs -------------------------------------------"
q "SELECT run_id, started_at, total_lines, valid_lines, anomaly_lines,
          anomaly_pct, duration_ms, received_mb, mb_per_sec
   FROM v_run_summary ORDER BY run_id;"

echo
echo "--- anomaly patterns (deduplicated across ALL runs) ----------"
q "SELECT pattern_id, category, error_code, IFNULL(module,'-') AS module,
          total_hits, first_seen_at
   FROM anomaly_patterns ORDER BY total_hits DESC;"

echo
echo "--- speed statistics (task 2) -------------------------------"
q "SELECT run_id, sample_count, mean_spd, outlier_count
   FROM speed_hourly WHERE bucket_utc = '' ORDER BY run_id;"

echo
echo "--- module x hour, top 5 of the latest run (task 1) ----------"
q "SELECT bucket_utc, module, line_count FROM module_hourly
   WHERE run_id = (SELECT MAX(run_id) FROM runs)
   ORDER BY line_count DESC LIMIT 5;"

echo
echo "--- row counts ----------------------------------------------"
q "SELECT (SELECT COUNT(*) FROM runs)             AS runs,
          (SELECT COUNT(*) FROM module_hourly)    AS module_hourly,
          (SELECT COUNT(*) FROM speed_hourly)     AS speed_hourly,
          (SELECT COUNT(*) FROM anomaly_patterns) AS patterns,
          (SELECT COUNT(*) FROM anomaly_events)   AS events,
          (SELECT COUNT(*) FROM parse_errors)     AS parse_errors;"

echo
echo "--- consistency check ---------------------------------------"
q "SELECT r.run_id,
          r.valid_lines                                   AS runs_valid_lines,
          (SELECT SUM(line_count) FROM module_hourly m
            WHERE m.run_id = r.run_id)                    AS module_hourly_sum,
          CASE WHEN r.valid_lines =
                    (SELECT SUM(line_count) FROM module_hourly m
                      WHERE m.run_id = r.run_id)
               THEN 'MATCH' ELSE 'MISMATCH' END           AS verdict
   FROM runs r ORDER BY r.run_id;"

[ -n "$TMP" ] && rm -rf "$TMP"
exit 0
