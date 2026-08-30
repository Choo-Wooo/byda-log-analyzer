#!/usr/bin/env bash
# End-to-end test: a real server process, a real CLI client, and the failure paths
# that only exist between two processes (cancel, reject, shutdown-under-load).
set -u

BIN_DIR="${BYDA_BIN_DIR:-$(cd "$(dirname "$0")/../build" && pwd)}"
SERVER="${BIN_DIR}/byda_server"
CLIENT="${BIN_DIR}/byda_client_cli"
WORK="$(mktemp -d)"
PORT="${BYDA_TEST_PORT:-19511}"
# Sanitizer builds add tens of MB of shadow memory, so the RSS budget is an input.
RSS_BUDGET_KB="${BYDA_RSS_BUDGET_KB:-51200}"
FAILURES=0

cleanup() {
    [ -n "${SRV_PID:-}" ] && kill -KILL "${SRV_PID}" 2>/dev/null
    rm -rf "${WORK}"
}
trap cleanup EXIT

check() {  # check <description> <exit-code>
    if [ "${2:-1}" = "0" ]; then
        echo "[ ok ] $1"
    else
        echo "[FAIL] $1"
        FAILURES=$((FAILURES + 1))
    fi
}

[ -x "${SERVER}" ] || { echo "missing ${SERVER}"; exit 1; }
[ -x "${CLIENT}" ] || { echo "missing ${CLIENT}"; exit 1; }

# ---- fixture: a log with every corruption family + one oversize line ----------
LOG="${WORK}/sample.log"
python3 - "$LOG" <<'PY'
import sys, random
random.seed(11)
mods = ["RadarTrackNodeState", "BeamSteerCtrlUnitImpl", "RfLaneMonitor"]
out = []
for i in range(20000):
    ts = "2026-06-19_%02d:%02d:%02d.%06d" % ((i // 900) % 24, (i // 60) % 60, i % 60, i % 1000000)
    r = random.random()
    if r < 0.02:   out.append("%s][7710][30482][1885246073] BYDA::HeadBraceLoss: raw[9]" % ts)
    elif r < 0.04: out.append("[%s][7710][30482][1885246073 BYDA::OpenBraceLeak: rfLane[3]" % ts)
    elif r < 0.05: out.append("[%s] !@#$RAW_FRAME_DECODE_FAILURE_GARBAGE_OCTETS%%^&*()" % ts)
    elif r < 0.06: out.append("[%s][7710][30482][1885246073] BYDA::CorruptPayload: nodeUID[NONE], rfLane[X]" % ts)
    else:
        out.append("[%s][7710][30482][1885246073] BYDA::%s: unitAddr[4181], spd[%.6f]"
                   % (ts, random.choice(mods), random.uniform(0, 200000)))
out.insert(500, "[2026-06-19_22:00:00.000000][1][2][3] BYDA::Fat: " + "A" * 9000)
open(sys.argv[1], "w").write("\n".join(out) + "\n")
PY

BIG="${WORK}/big.log"
# Big enough that a 100 ms cancel window always lands mid-transfer.
for _ in $(seq 1 40); do cat "${LOG}" >> "${BIG}"; done

# ---- start the server --------------------------------------------------------
"${SERVER}" --port "${PORT}" --db "${WORK}/byda.db" --log "${WORK}/server.log" \
            --max-sessions 2 --io-timeout-ms 10000 >/dev/null 2>&1 &
SRV_PID=$!
sleep 0.6
kill -0 "${SRV_PID}" 2>/dev/null
check "server starts and stays up" $?

# ---- 1. reachability probe ---------------------------------------------------
"${CLIENT}" --test-connection --port "${PORT}" >/dev/null 2>&1
check "connection probe succeeds" $?

# ---- 2. happy path -----------------------------------------------------------
"${CLIENT}" --file "${LOG}" --port "${PORT}" --out "${WORK}/result.csv" --quiet >/dev/null 2>&1
check "upload + analyze + download succeeds" $?
grep -q "^total_lines,20001$" "${WORK}/result.csv"
check "every line is accounted for" $?
grep -q "^truncated_lines,1$" "${WORK}/result.csv"
check "the oversize line is reported (not silently accepted)" $?
grep -q "OVERSIZE" "${WORK}/result.csv"
check "OVERSIZE anomaly reaches the report" $?

# ---- 3. deterministic output -------------------------------------------------
"${CLIENT}" --file "${LOG}" --port "${PORT}" --out "${WORK}/result2.csv" --quiet >/dev/null 2>&1
cmp -s "${WORK}/result.csv" "${WORK}/result2.csv"
check "the same input produces byte-identical output" $?

# ---- 4. persistence ----------------------------------------------------------
if command -v sqlite3 >/dev/null 2>&1; then
    RUNS=$(sqlite3 "${WORK}/byda.db" "SELECT COUNT(*) FROM runs WHERE status='COMPLETED';")
    [ "${RUNS}" -ge 2 ]
    check "completed runs are persisted (${RUNS})" $?
else
    echo "[skip] sqlite3 CLI not installed"
fi

# ---- 5. connect failure is reported, not hung --------------------------------
START=$(date +%s%N)
"${CLIENT}" --test-connection --host 127.0.0.1 --port 1 >/dev/null 2>&1
RC=$?
ELAPSED=$(( ($(date +%s%N) - START) / 1000000 ))
[ "${RC}" -ne 0 ] && [ "${ELAPSED}" -lt 10000 ]
check "unreachable port fails fast (${ELAPSED}ms)" $?

# ---- 6. cancellation during a large upload -----------------------------------
START=$(date +%s%N)
"${CLIENT}" --file "${BIG}" --port "${PORT}" --out "${WORK}/cancel.csv" --quiet \
            --io-timeout-ms 30000 --cancel-after-ms 100 >/dev/null 2>&1
RC=$?
ELAPSED=$(( ($(date +%s%N) - START) / 1000000 ))
[ "${RC}" -eq 3 ]
check "cancel reports the Cancelled exit code" $?
[ "${ELAPSED}" -lt 5000 ]
check "cancel returns in ${ELAPSED}ms, not after the I/O timeout" $?

# ---- 7. concurrent uploads ---------------------------------------------------
"${CLIENT}" --file "${LOG}" --port "${PORT}" --out "${WORK}/c1.csv" --quiet >/dev/null 2>&1 &
P1=$!
"${CLIENT}" --file "${LOG}" --port "${PORT}" --out "${WORK}/c2.csv" --quiet >/dev/null 2>&1 &
P2=$!
wait $P1; R1=$?
wait $P2; R2=$?
[ "${R1}" -eq 0 ] && [ "${R2}" -eq 0 ]
check "two concurrent uploads both succeed" $?
cmp -s "${WORK}/c1.csv" "${WORK}/c2.csv"
check "concurrent results are not mixed up" $?

# ---- 8. shutdown while an upload is in flight --------------------------------
"${CLIENT}" --file "${BIG}" --port "${PORT}" --out "${WORK}/inflight.csv" --quiet \
            --io-timeout-ms 30000 >/dev/null 2>&1 &
CLI_PID=$!
sleep 0.7
START=$(date +%s%N)
kill -TERM "${SRV_PID}"
wait "${SRV_PID}" 2>/dev/null
ELAPSED=$(( ($(date +%s%N) - START) / 1000000 ))
[ "${ELAPSED}" -lt 5000 ]
check "server drains and exits in ${ELAPSED}ms with a transfer in flight" $?
wait "${CLI_PID}" 2>/dev/null
SRV_PID=""

grep -q "peak RSS" "${WORK}/server.log"
check "server reports its peak RSS on exit" $?
RSS=$(grep -o "peak RSS [0-9]*" "${WORK}/server.log" | tail -1 | awk '{print $3}')
[ -n "${RSS}" ] && [ "${RSS}" -lt "${RSS_BUDGET_KB}" ]
check "peak RSS ${RSS} kB stays inside the ${RSS_BUDGET_KB} kB budget" $?

echo "---------------------------------------------"
if [ "${FAILURES}" -eq 0 ]; then
    echo "integration: all checks passed"
    exit 0
fi
echo "integration: ${FAILURES} check(s) failed"
echo "--- server log ---"
tail -40 "${WORK}/server.log"
exit 1
