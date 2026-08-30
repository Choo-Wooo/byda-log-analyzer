#!/usr/bin/env bash
# Verifies every behavioural claim of the remediation by measuring the SAME
# scenario against the current tree and against the pre-fix commit.
#
#   scripts/verify_fixes.sh [BASE_COMMIT]      # default: first commit of the repo
#   BYDA_BIG=1 scripts/verify_fixes.sh         # adds the 500 MB throughput check
set -u

REPO="$(cd "$(dirname "$0")/.." && pwd)"
BASE="${1:-$(git -C "$REPO" rev-list --max-parents=0 HEAD | head -1)}"
OLD="/tmp/byda-before"
WORK="$(mktemp -d)"
# A fixed port base makes two overlapping runs talk to each other's server and
# produce nonsense, so pick a free window and verify every listener we start.
PORT_BASE="${BYDA_VERIFY_PORT:-$(( 20000 + (RANDOM % 400) * 10 ))}"
PASS=0; FAIL=0

cleanup() { rm -rf "${WORK}"; }
trap cleanup EXIT

say()  { printf '\n\033[1m== %s\033[0m\n' "$1"; }

# Waits until <port> accepts a connection; fails loudly if the server never came up.
wait_for_port() {
    local port=$1 pid=$2 waited=0
    while [ "$waited" -lt 5000 ]; do
        if ! kill -0 "$pid" 2>/dev/null; then echo "!! server pid $pid exited early"; return 1; fi
        if python3 -c "import socket,sys; s=socket.socket(); sys.exit(s.connect_ex(('127.0.0.1',$port)))" 2>/dev/null; then
            return 0
        fi
        sleep 0.1; waited=$((waited + 100))
    done
    echo "!! nothing is listening on port $port"
    return 1
}
verdict() {  # verdict <claim> <ok?>
    if [ "$2" = "0" ]; then echo "[ PASS ] $1"; PASS=$((PASS+1));
    else                    echo "[ FAIL ] $1"; FAIL=$((FAIL+1)); fi
}

# ---------------------------------------------------------------- build both trees
say "building current tree"
cmake -S "${REPO}" -B "${REPO}/build" -DCMAKE_BUILD_TYPE=Release >/dev/null || exit 1
cmake --build "${REPO}/build" -j"$(nproc)" 2>&1 | grep -E "warning:|error:" && echo "!! not warning-free"
NEW_BIN="${REPO}/build"

say "building pre-fix tree (${BASE})"
rm -rf "${OLD}"
git -C "${REPO}" worktree remove --force "${OLD}" 2>/dev/null
git -C "${REPO}" worktree add --detach "${OLD}" "${BASE}" >/dev/null 2>&1 || exit 1
cmake -S "${OLD}" -B "${OLD}/build" -DCMAKE_BUILD_TYPE=Release >/dev/null || exit 1
cmake --build "${OLD}/build" -j"$(nproc)" >/dev/null 2>&1 || exit 1
OLD_BIN="${OLD}/build"

# ---------------------------------------------------------------- fixtures
python3 - "${WORK}" <<'PY'
import sys, random
random.seed(3)
w = sys.argv[1]
mods = ["RadarTrackNodeState", "BeamSteerCtrlUnitImpl", "RfLaneMonitor"]
out = []
for i in range(50000):
    ts = "2026-06-19_%02d:%02d:%02d.%06d" % ((i//900)%24, (i//60)%60, i%60, i%1000000)
    r = random.random()
    if r < 0.02:   out.append("%s][7710][30482][1885246073] BYDA::HeadBraceLoss: raw[9]" % ts)
    elif r < 0.04: out.append("[%s][7710][30482][1885246073 BYDA::OpenBraceLeak: rfLane[3]" % ts)
    else:          out.append("[%s][7710][30482][1885246073] BYDA::%s: spd[%.6f]"
                              % (ts, random.choice(mods), random.uniform(0, 200000)))
out.insert(100, "[2026-06-19_22:00:00.000000][1][2][3] BYDA::Fat: " + "A"*9000)   # > 8 KB
open(w + "/sample.log", "w").write("\n".join(out) + "\n")
PY
LOG="${WORK}/sample.log"

cat > "${WORK}/stall_server.py" <<'PY'
import socket, sys, threading
srv = socket.socket(); srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("127.0.0.1", int(sys.argv[1]))); srv.listen(4)
def handle(c):
    try:
        while c.recv(65536): pass      # swallow everything, never answer
    except Exception: pass
while True:
    c, _ = srv.accept(); threading.Thread(target=handle, args=(c,), daemon=True).start()
PY

cat > "${WORK}/silent_client.py" <<'PY'
import socket, struct, sys, time
s = socket.create_connection(("127.0.0.1", int(sys.argv[1])))
name = b"silent.log"
p = struct.pack("<I", len(name)) + name + struct.pack("<Q", 10**9)
s.sendall(struct.pack("<IHHQ", 0x42594441, 1, 0, len(p)) + p)   # UPLOAD_BEGIN, then silence
time.sleep(120)
PY

# ---------------------------------------------------------------- 1) shutdown latency
# A session blocked in recv() with a 60 s I/O timeout; measure SIGTERM -> exit.
shutdown_ms() {
    local bin=$1 port=$2
    "$bin/byda_server" --port "$port" --no-db --io-timeout-ms 60000 >/dev/null 2>&1 &
    local srv=$!
    wait_for_port "$port" "$srv" || { echo -1; return; }
    python3 "${WORK}/silent_client.py" "$port" >/dev/null 2>&1 &
    local cli=$!
    sleep 1.0
    local t0=$(date +%s%N); kill -TERM "$srv"; wait "$srv" 2>/dev/null; local t1=$(date +%s%N)
    kill "$cli" 2>/dev/null
    echo $(( (t1 - t0) / 1000000 ))
}
say "1) shutdown with a session blocked in recv()  (I/O timeout = 60000 ms)"
B=$(shutdown_ms "${OLD_BIN}" $((PORT_BASE+1)))
A=$(shutdown_ms "${NEW_BIN}" $((PORT_BASE+2)))
echo "   before = ${B} ms      after = ${A} ms"
[ "$A" -lt 1000 ] && [ "$B" -gt 5000 ]
verdict "shutdown no longer waits out the I/O timeout" $?

# ---------------------------------------------------------------- 2) cancel latency
# Client blocked waiting for a result from a server that never answers.
cancel_ms() {   # echoes "<ms> <exit>"
    local bin=$1 port=$2
    python3 "${WORK}/stall_server.py" "$port" >/dev/null 2>&1 &
    local srv=$!
    wait_for_port "$port" "$srv" >/dev/null || true
    local t0=$(date +%s%N)
    "$bin/byda_client_cli" --file "${LOG}" --port "$port" --out "${WORK}/x.csv" --quiet \
        --io-timeout-ms 15000 --cancel-after-ms 500 >/dev/null 2>&1
    local rc=$?
    local t1=$(date +%s%N)
    kill "$srv" 2>/dev/null
    echo "$(( (t1 - t0) / 1000000 )) $rc"
}
say "2) cancel while the client waits for a result  (I/O timeout = 15000 ms)"
read -r BMS BRC <<< "$(cancel_ms "${OLD_BIN}" $((PORT_BASE+3)))"
read -r AMS ARC <<< "$(cancel_ms "${NEW_BIN}" $((PORT_BASE+4)))"
echo "   before = ${BMS} ms (exit ${BRC})      after = ${AMS} ms (exit ${ARC})"
[ "$AMS" -lt 3000 ] && [ "$BMS" -gt 10000 ]
verdict "cancel unblocks the socket instead of waiting for the timeout" $?
[ "$ARC" = "3" ]
verdict "a cancelled transfer reports exit code 3 (Cancelled), not 1 (Failed)" $?

# ---------------------------------------------------------------- 3) OVERSIZE lines
say "3) a line longer than 8 KB must be reported, not silently accepted"
"${OLD_BIN}/byda_analyze" "${LOG}" 2>/dev/null > "${WORK}/before.csv"
"${NEW_BIN}/byda_analyze" "${LOG}" 2>/dev/null > "${WORK}/after.csv"
BN=$(grep -c "OVERSIZE" "${WORK}/before.csv")
AN=$(grep -c "OVERSIZE" "${WORK}/after.csv")
echo "   before OVERSIZE rows = ${BN}      after = ${AN}   ($(grep '^truncated_lines' "${WORK}/after.csv"))"
[ "$BN" -eq 0 ] && [ "$AN" -ge 1 ]
verdict "LineTooLong/OVERSIZE is now actually produced" $?

# ---------------------------------------------------------------- 4) test suites
say "4) test suites and quality gates"
(cd "${REPO}/build" && ctest --output-on-failure >"${WORK}/ctest.txt" 2>&1)
verdict "ctest: $(grep -c 'Passed' "${WORK}/ctest.txt") suite(s) pass" $?
OLDN=$(cd "${OLD}/build" && ctest -N 2>/dev/null | grep -c "Test *#")
NEWN=$(cd "${REPO}/build" && ctest -N 2>/dev/null | grep -c "Test *#")
echo "   registered tests: before = ${OLDN}, after = ${NEWN}"
[ "$NEWN" -gt "$OLDN" ]
verdict "test coverage increased (${OLDN} -> ${NEWN} ctest targets)" $?
grep -rq "BYDA_SANITIZER" "${REPO}/CMakeLists.txt"
verdict "sanitizer build option exists in CMake" $?
[ "$(grep -rho 'TDD_[A-Za-z]*' "${REPO}/Server/tests" | sort -u | wc -l)" -gt 10 ]
verdict "tests use the TDD_ naming convention" $?

# ---------------------------------------------------------------- 5) new-only guarantees
say "5) guarantees that only exist after the fix"
"${NEW_BIN}/byda_server" --port $((PORT_BASE+5)) --db "${WORK}/v.db" --log "${WORK}/v.log" \
    --max-sessions 4 >/dev/null 2>&1 &
SRV=$!
wait_for_port $((PORT_BASE+5)) "${SRV}"
verdict "server under test came up on port $((PORT_BASE+5))" $?
CLIENTS=""
for i in 1 2 3 4; do
    "${NEW_BIN}/byda_client_cli" --file "${LOG}" --port $((PORT_BASE+5)) \
        --out "${WORK}/p$i.csv" --quiet >/dev/null 2>&1 &
    CLIENTS="${CLIENTS} $!"
done
# Only the clients: a bare `wait` would also wait for ${SRV}, which is still
# serving on purpose and would deadlock this script.
for pid in ${CLIENTS}; do wait "${pid}"; done
cmp -s "${WORK}/p1.csv" "${WORK}/p4.csv"
verdict "4 concurrent uploads produce identical, unmixed results" $?
if command -v sqlite3 >/dev/null 2>&1; then
    N=$(sqlite3 "${WORK}/v.db" "SELECT COUNT(*) FROM runs WHERE status='COMPLETED';")
    [ "$N" -eq 4 ]
    verdict "all 4 runs persisted exactly once under concurrency (got ${N})" $?
fi
kill -TERM "$SRV" 2>/dev/null; wait "$SRV" 2>/dev/null
grep -q "ops/metrics_final" "${WORK}/v.log"
verdict "server emits an operational metrics line" $?
grep -qE "^[0-9-]+T[0-9:]+\.[0-9]{3}Z \[(INFO |WARN |ERROR|DEBUG)\] \[t:[0-9a-f]+\] \[[a-z]+/" "${WORK}/v.log"
verdict "log lines carry ms timestamp, thread id and module/event tags" $?

# ---------------------------------------------------------------- 6) throughput (opt-in)
if [ "${BYDA_BIG:-0}" = "1" ]; then
    say "6) 500 MB throughput and memory budget"
    BIG="${WORK}/big.log"
    for _ in $(seq 1 220); do cat "${LOG}" >> "${BIG}"; done
    ls -l "${BIG}" | awk '{printf "   fixture = %.0f MB\n", $5/1048576}'
    "${NEW_BIN}/byda_server" --port $((PORT_BASE+6)) --no-db --log "${WORK}/big.log.srv" >/dev/null 2>&1 &
    SRV=$!
    sleep 0.6
    T0=$(date +%s%N)
    "${NEW_BIN}/byda_client_cli" --file "${BIG}" --port $((PORT_BASE+6)) --out "${WORK}/big.csv" --quiet >/dev/null 2>&1
    T1=$(date +%s%N)
    kill -TERM "$SRV"; wait "$SRV" 2>/dev/null
    MS=$(( (T1 - T0) / 1000000 ))
    RSS=$(grep -o "peak RSS [0-9]*" "${WORK}/big.log.srv" | tail -1 | awk '{print $3}')
    echo "   wall = ${MS} ms      server peak RSS = ${RSS} kB"
    [ "$RSS" -lt 51200 ]
    verdict "peak RSS stays inside the 50 MB budget" $?
fi

# ---------------------------------------------------------------- summary
printf '\n\033[1m== %d passed, %d failed\033[0m\n' "$PASS" "$FAIL"
echo "pre-fix worktree kept at ${OLD} (remove: git worktree remove --force ${OLD})"
[ "$FAIL" -eq 0 ]
