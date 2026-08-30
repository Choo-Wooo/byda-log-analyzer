#!/usr/bin/env bash
# 대조군 A/B/C 와 본 구현을 같은 입력에 대해 실행하고 시간·피크 RSS 를 비교한다.
# 정의: Doc/memory_and_corruption_strategy.md  §0.1(peak RSS), §0.4(대조군)
#
#   scripts/baseline/run_baselines.sh [logfile]
#   기본 입력: Data/BYDA_Test_Log_500MB.log
set -u

HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "${HERE}/../.." && pwd)"
LOG="${1:-${REPO}/Data/BYDA_Test_Log_500MB.log}"
OUT="$(mktemp -d)"
trap 'rm -rf "${OUT}"' EXIT

[ -f "${LOG}" ] || { echo "input not found: ${LOG}"; exit 1; }
[ -x "${REPO}/build/byda_analyze" ] || { echo "build byda_analyze first: cmake --build build"; exit 1; }

echo "input : ${LOG} ($(stat -c%s "${LOG}") bytes)"
echo "flags : g++ -O2 -std=c++17"
echo

for name in a_full_buffer b_stream_string c_stream_view; do
    g++ -O2 -std=c++17 "${HERE}/baseline_${name}.cpp" -o "${OUT}/${name}" || exit 1
done

printf '%-46s %s\n' "구현" "시간 / 피크 RSS"
printf '%-46s %s\n' "----------------------------------------------" "----------------------"
/usr/bin/time -f "  time=%e s  peakRSS=%M kB" -o "${OUT}/ta" "${OUT}/a_full_buffer"   "${LOG}" >/dev/null
printf '%-46s%s\n' "대조군 A: 전체 버퍼링 + 라인별 std::string" "$(cat "${OUT}/ta")"
/usr/bin/time -f "  time=%e s  peakRSS=%M kB" -o "${OUT}/tb" "${OUT}/b_stream_string" "${LOG}" >/dev/null
printf '%-46s%s\n' "대조군 B: 스트리밍 + 라인별 std::string"     "$(cat "${OUT}/tb")"
/usr/bin/time -f "  time=%e s  peakRSS=%M kB" -o "${OUT}/tc" "${OUT}/c_stream_view"   "${LOG}" >/dev/null
printf '%-46s%s\n' "대조군 C: 스트리밍 + string_view"            "$(cat "${OUT}/tc")"
/usr/bin/time -f "  time=%e s  peakRSS=%M kB" -o "${OUT}/td" "${REPO}/build/byda_analyze" "${LOG}" "${OUT}/r.csv" >/dev/null 2>&1
printf '%-46s%s\n' "본 구현: 스트리밍+view+파싱+통계+CSV"        "$(cat "${OUT}/td")"

echo
echo "주의: 대조군 A/B/C 는 파싱·통계를 수행하지 않는다. 시간 비교는 A 와의 비교에서만"
echo "      의미가 있으며, B↔C 차이는 라인별 힙 할당 비용만 격리한 값이다."
