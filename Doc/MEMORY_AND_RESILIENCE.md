# 메모리 최적화와 훼손 데이터 처리

> 과제의 두 핵심 항목에 대한 설계 근거·구현·실측 결과 정리.
> 모든 수치는 이 저장소의 코드로 직접 측정한 값이며, 하단 §8에 재현 명령을 붙였다.
>
> - 측정 환경: Ubuntu 20.04 (WSL2), GCC 9.4.0 `-O2`, SQLite 3.31.1
- 파일 위치에 따른 I/O 차이가 있어 두 경우를 구분해 표기한다:
  `/mnt/c`(Windows 드라이브 마운트) vs 네이티브 ext4(`/tmp`)
> - 측정 대상: `Data/BYDA_Test_Log_500MB.log` (506,286,814 B / 3,483,528 lines)

---

## 0. 측정 용어와 측정 방법 정의

표에 나오는 모든 수치가 무엇을 잰 값인지 먼저 정의한다. 정의가 다르면 같은 프로그램도
전혀 다른 숫자가 나오기 때문에, 이 문서의 모든 비교는 아래 정의를 고정한 상태에서 수행했다.

### 0.1 Peak RSS (피크 상주 메모리)

**RSS(Resident Set Size)** 는 프로세스가 실제로 물리 메모리(RAM)에 올려둔 바이트 수다.
**Peak RSS** 는 프로세스가 살아 있는 동안 기록한 RSS의 **최댓값**이다.

평균값이나 종료 시점 값이 아니라 최댓값을 쓰는 이유는, 메모리 예산이 **최악의 순간**에
의해 결정되기 때문이다. 1초 동안만 1.5 GB를 쓰고 즉시 반납해도 그 1초에 스왑이 시작되거나
OOM Killer가 프로세스를 죽인다. "이 프로그램에 최소 몇 MB를 보장해야 하는가"에 답하는 값이
peak RSS다.

비슷한 지표를 쓰지 않은 이유:

| 지표 | 의미 | 이 문서에서 쓰지 않는 이유 |
|---|---|---|
| **RSS** | 실제 RAM 점유량 | ← 채택 |
| VSZ (virtual size) | 가상 주소공간 예약량 | 스레드 스택·mmap 예약이 포함되어 실제 사용량보다 훨씬 크게 나온다 |
| heap 할당 총량 | `new`/`malloc` 누적량 | 이미 해제된 양도 포함되고, 반대로 커널이 잡아준 페이지는 빠진다 |
| 종료 시점 메모리 | 마지막 순간의 값 | 최악 구간을 놓친다 |

**측정 방법 (두 경로를 교차 검증)**

1. 프로세스 자신이 보고 — `Server/src/util/Rss.hpp` 가 `/proc/self/status` 의 `VmHWM`
   (커널이 유지하는 High Water Mark = 그 프로세스의 peak RSS)을 읽어 종료 로그에 남긴다.
   ```
   [app/stopped] peak RSS 4328 kB
   ```
2. 외부에서 측정 — GNU time 이 `wait4()`의 `ru_maxrss` 를 읽어 보고한다.
   ```bash
   /usr/bin/time -v ./build/byda_analyze <file> out.csv | grep "Maximum resident"
   #   Maximum resident set size (kbytes): 3788
   ```

두 값은 같은 커널 통계를 서로 다른 경로로 읽은 것이다(`VmHWM` 은 `/proc` 파일, `ru_maxrss` 는
`wait4()` 의 리소스 사용량 구조체). 이 문서에서 **서버 프로세스의 수치는 자체 보고값**을,
**오프라인 하네스·대조군·클라이언트의 수치는 GNU time 값**을 사용했다. 어느 쪽도 추정치가 아니며,
같은 조건을 반복 실행했을 때의 편차는 수백 kB 수준이다(페이지 캐시 상태에 따른 변동).

**단위**: 이 문서의 `kB` 는 `/proc` 과 GNU time 의 표기를 그대로 따른 **KiB(1024 B)** 다.
`3,788 kB ≈ 3.7 MiB` 로 읽으면 된다.

**주의**: peak RSS 는 프로세스 단위 값이다. 서버 수치는 *서버 프로세스만*, 클라이언트 수치는
*클라이언트 프로세스만* 잰 것이며 합산값이 아니다.

### 0.2 시간

| 용어 | 정의 |
|---|---|
| **종단간(end-to-end) 시간** | 클라이언트 프로세스의 wall clock 시간. 파일 열기 → 업로드 → 서버 분석 → CSV 수신 → 파일 저장까지 전부 포함 |
| **파일→CSV 시간** | `byda_analyze` 의 wall clock 시간. 네트워크를 거치지 않고 로컬 파일을 읽어 CSV를 만들 때까지 |
| **파싱 시간** | 서버 로그의 `parse/run_done` 에 찍히는 값. 첫 청크 수신부터 마지막 라인 집계까지 (`steady_clock` 기준) |

시간 측정에는 항상 **`steady_clock`(단조 증가 시계)** 을 쓴다. `system_clock` 은 NTP 보정으로
뒤로 갈 수 있어 경과 시간 측정에 부적합하다. 로그 표기용 타임스탬프에만 `system_clock` 을 쓴다.

**처리량(MB/s)** = 입력 바이트 ÷ 종단간 시간. 여기서 MB 는 1,048,576 B 다.

### 0.3 측정 조건

| 항목 | 값 |
|---|---|
| OS / 커널 | Ubuntu 20.04 (WSL2, Windows 11) |
| 컴파일러 / 플래그 | GCC 9.4.0, `-O2 -std=c++17` (Release) |
| SQLite | 3.31.1 |
| 반복 | 각 항목 2~3회 실행 후 대표값. 편차가 큰 항목은 두 조건을 모두 표기 |
| 페이지 캐시 | 초기화하지 않음(warm). 따라서 시간 수치는 **디스크 대기가 최소화된 최선값**이다 |
| 파일 위치 | `/mnt/c`(Windows 드라이브 마운트, 9p 경유)와 네이티브 ext4(`/tmp`)의 I/O 성능이 달라 **두 경우를 구분해 표기**한다 |

### 0.4 대조군(baseline)의 정의

비교 대상은 추정치가 아니라 **실제로 작성해 같은 파일에 돌린 프로그램**이며, 소스는 저장소에
포함되어 있다(`scripts/baseline/`). 네 구현 모두 동일 조건(`g++ -O2 -std=c++17`)으로 빌드했다.

| 식별자 | 구현 방식 | 파싱·통계 | 소스 |
|---|---|---|---|
| **대조군 A** | 파일 전체를 `std::string` 으로 읽고 `std::vector<std::string>` 으로 라인 분할 | 없음 | `baseline_a_full_buffer.cpp` |
| **대조군 B** | 64 KB 스트리밍, 라인마다 `std::string` 생성 | 없음 | `baseline_b_stream_string.cpp` |
| **대조군 C** | 64 KB 스트리밍, 라인을 `string_view` 로만 전달 | 없음 | `baseline_c_stream_view.cpp` |
| **본 구현** | 64 KB 스트리밍 + `string_view` + **파싱 + 통계 + CSV 생성** | **수행** | `Server/src` (`byda_analyze`) |

각 대조군이 격리하는 변수:

| 비교 | 격리되는 변수 | 답하는 질문 |
|---|---|---|
| A ↔ B | 전체 버퍼링 vs 스트리밍 | 입력 크기와 메모리를 분리하면 얼마나 줄어드는가 |
| B ↔ C | 라인별 힙 할당 유무 | `string_view` 무할당 설계의 순수 이득은 얼마인가 |
| C ↔ 본 구현 | 파싱·통계·CSV 생성 유무 | 실제 분석 작업이 추가로 얼마를 쓰는가 |

**해석상의 한계를 먼저 밝힌다.** 대조군 A/B/C 는 파싱·통계를 하지 않으므로 **본 구현이
대조군 B/C 보다 시간이 더 걸리는 것은 당연하며 성능 저하가 아니다.** 시간에 대한 우열 비교는
대조군 A 와의 비교에서만 성립하고, B↔C 차이는 라인별 할당 비용만 격리해 본 값이다.

실행:

```bash
scripts/baseline/run_baselines.sh                    # 기본 입력: Data/BYDA_Test_Log_500MB.log
scripts/baseline/run_baselines.sh /path/to/other.log
```

### 0.5 CSV/로그에 나오는 집계 용어

| 용어 | 정의 |
|---|---|
| `total_lines` | 스플리터가 방출한 전체 라인 수 (빈 줄 포함) |
| `valid_lines` | 구조 검증을 통과해 집계에 반영된 라인 수 |
| `empty_lines` | 공백/탭/CR 뿐인 줄. 이상(anomaly)으로 세지 않는다 |
| `anomaly_lines` | 파싱 또는 값 검증에 실패한 라인 수 |
| `distinct_anomaly_patterns` | 지문(§4.4) 기준으로 서로 다른 이상 패턴의 수 |
| `truncated_lines` | 8 KB 상한을 넘어 잘린 라인 수 (OVERSIZE) |
| `dropped_patterns` | 패턴 사전 상한(1,000)에 걸려 **저장하지 못한** 이상 패턴 수 |
| `dropped_buckets` | 시간/모듈 버킷 상한에 걸려 **집계하지 못한** 키의 수 |
| `outlier_discarded` | 형식은 정상이나 도메인 범위를 벗어나 평균 계산에서 제외한 표본 수 |
| **적대적 입력** | 정상 로그가 아니라, 메모리 자료구조를 의도적으로 부풀리도록 구성한 합성 입력 |

`dropped_*` 계열은 "메모리를 지키기 위해 버린 데이터의 양"이며, 0 이 아니면 결과가
불완전하다는 뜻이므로 반드시 함께 읽어야 한다.

---

## 1. 결론 요약

| 지표 | 대조군 A (전체 버퍼링) | 본 구현 | 배수 |
|---|---|---|---|
| 500 MB 처리 시 피크 RSS | **1,644,912 kB (1.57 GB)** | **3,788 kB (3.7 MB)** | **434배 절감** |
| 500 MB 처리 시간 (파일→CSV) | 11.07 s | **4.52 s** | 2.4배 |
| 네트워크 경로 종단간 (client→server→CSV) | — | **3.49 s / 서버 피크 RSS 4.33 MB** | 요구 3.5 s 충족 |
| 적대적 입력(고유 시간버킷 200만) 피크 RSS | 749,608 kB (732 MB) | **10,884 kB (10.6 MB)** | **69배 절감** |
| 개행 없는 200 MB 단일 라인 | 정상 라인으로 오분류, 보고 없음 | **3,788 kB, OVERSIZE 1건으로 보고** | — |
| 손상 라인 100만 줄(같은 결함) | — | **패턴 1건으로 집약**, 238 ms | — |

핵심 설계 명제는 두 개다.

1. **입력 크기와 메모리 사용량을 분리한다.** 파일이 500 MB든 5 GB든 상주 메모리는 상수여야 한다.
2. **훼손된 라인은 예외가 아니라 데이터다.** 파싱 실패는 던지지 않고 분류·집계하며, 한 줄의 손상이 나머지 348만 줄의 통계를 오염시키지 않아야 한다.

---

## 2. 문제 정의

| 요구 | 제약 조건 |
|---|---|
| 500 MB 로그를 네트워크로 받아 분석 | 서버·클라이언트 모두 상시 구동, 메모리 예산 50 MB |
| 모듈별/시간대별 발생 횟수 집계 | 로그 시간 범위·모듈 수를 사전에 알 수 없음 |
| `spd[...]` 평균 속도 산출 | 348만 표본, 부동소수 누적 오차 |
| 훼손 데이터가 있어도 죽지 않을 것 | 손상 유형이 문서화되어 있지 않음 (역공학 필요) |
| 결과를 CSV로 반환 + DB 적재 | DB 장애가 분석을 막으면 안 됨 |

여기서 진짜 어려운 지점은 "500 MB를 빨리 읽는 것"이 아니라 **입력이 적대적일 때도 메모리가 상수로 유지되는가**이다. 정상 데이터에 대한 최적화는 쉽고, 비정상 데이터에 대한 방어가 설계의 대부분을 차지했다.

---

## 3. 메모리 최적화 전략

### 3.1 문제: 대조군 실측 — 메모리는 어디서 사라지는가

설계 판단의 근거를 만들기 위해, 같은 파일을 처리하는 세 가지 구현(§0.4의 대조군 A/B/C)을
직접 작성해 측정했다.

| 식별자 | 구현 | 시간 | 피크 RSS |
|---|---|---|---|
| **대조군 A** | 전체 버퍼링 + 라인별 `std::string` | 11.07 s | **1,644,912 kB** |
| **대조군 B** | 64 KB 스트리밍 + 라인별 `std::string` | 3.18 s | 3,460 kB |
| **대조군 C** | 64 KB 스트리밍 + `string_view` (무할당) | 2.95 s | 3,556 kB |
| **본 구현** | 스트리밍 + `string_view` + 파싱 + 통계 + CSV 생성 | 4.52 s | **3,788 kB** |

(`scripts/baseline/run_baselines.sh` 의 1회 실행 결과. 반복 시 피크 RSS 는 ±수백 kB 변동한다.)

대조군 A가 500 MB 파일에 1.57 GB를 쓰는 이유는 세 겹이다: `stringstream` 내부 버퍼 + 결과 `std::string` 복사 + 라인별 `std::string` 348만 개의 헤더/정렬 오버헤드. 이 상태로는 동시 세션 2개만 되어도 스왑이 시작된다.

### 3.2 적용 ①: 스트리밍 파이프라인 — 파일을 "지나가게" 한다

클라이언트는 64 KB씩 읽어 보내고, 서버는 받은 청크를 **그 자리에서** 파싱한 뒤 버린다. 파일 전체가 어느 쪽에도 존재하지 않으며 서버 디스크에도 쓰지 않는다.

```
[file] --64KB--> [send] --TCP--> [recv 64KB buffer] --> LineSplitter --> LogParser --> StatsCollector
                                        ^ 재사용, 단 1회 할당              ^ string_view          ^ 상수 크기 집계
```

상주하는 것은 **집계 상태뿐**이고 원본 데이터는 상주하지 않는다. 이 구조 하나로 1.57 GB → 3.5 MB의 대부분이 설명된다.

### 3.3 적용 ②: 무할당 라인 분할 (`std::string_view`)

`LineSplitter::feed()`는 완성된 라인을 수신 버퍼를 가리키는 `string_view`로 콜백에 넘긴다. 348만 라인에 대해 라인별 힙 할당이 0이다.

정직하게 말하면 **이 항목의 시간 이득은 크지 않다**(대조군 B 3.18 s → 대조군 C 2.95 s, 약 7 %). 라인이 즉시 해제되므로 피크 메모리 차이도 미미하다. 이 설계의 실제 가치는 **할당자 경합 제거**에 있다: 세션 8개가 동시에 초당 수십만 번 malloc/free를 때리면 락 경합이 비선형으로 증가하는데, 그 위험을 아예 만들지 않는다.

### 3.4 적용 ③: 경계가 있는 carry 버퍼

청크 경계에 걸친 라인은 `std::string carry_`에 이어 붙이는데, 이 버퍼에 **8 KB(`MAX_LINE`) 상한**을 둔다. 상한을 넘으면 접두부만 남기고 `overflow_` 플래그를 세운 뒤 다음 개행까지 버린다.

이것이 없으면 "개행 없는 5 GB 스트림" 한 방에 서버가 죽는다. 실측: 개행 없는 200 MB 입력에서 피크 RSS **3,788 kB**, 결과는 `OVERSIZE` 이상 1건.

### 3.5 적용 ④: 집계 자료구조에 상한을 둔다 (이번 감사에서 수정)

스트리밍을 해도 **집계 맵이 입력에 비례해 자라면 의미가 없다.** 초기 구현에는 이 상한이 없었고, 실제로 재현된다.

고유한 `date+hour` 200만 개를 담은 107 MB 입력:

| | 수정 전 | 수정 후 |
|---|---|---|
| 피크 RSS | **749,608 kB (732 MB)** | **10,884 kB (10.6 MB)** |
| 처리 시간 | 4.16 s | 1.05 s |
| `speed_hourly` 행 수 | 2,000,003 | 8,787 (상한) |
| 생성된 CSV | 148.8 MB | 1.4 MB |
| 드롭 통보 | 없음 | `dropped_buckets,3941216` |

적용한 상한과 근거:

| 자료구조 | 상한 | 근거 |
|---|---|---|
| 이상 패턴 사전 `anomalies_` | 1,000종 | 실제 파일의 고유 패턴은 5종. 1,000종이면 현실적 상한의 200배 |
| 시간대 속도 버킷 `speedHourly_` | 8,784개 | 366일 × 24시간. 1년치 로그보다 넓다 |
| 모듈×시간 버킷 `moduleHourly_` | 50,000개 | 모듈 2,000개 × 1년치 시간대 수준 |
| 라인 carry 버퍼 | 8 KB | 정상 라인 최대 길이의 50배 이상 |
| 프레임 페이로드 `MAX_PAYLOAD` | 1 MB | 청크 64 KB의 16배. 악성 길이 필드 차단 |

**상한에 걸린 사실을 숨기지 않는다**는 점이 중요하다. `dropped_patterns`, `dropped_buckets`, `truncated_lines`를 CSV 요약과 로그에 노출해서, "메모리를 지키느라 데이터를 버렸다"는 사실이 운영자에게 보이게 했다.

### 3.6 적용 ⑤: SQLite가 예산을 먹지 않게 한다

```sql
PRAGMA cache_size = -2000;   -- 페이지 캐시를 2 MB로 고정 (기본값은 수십 MB까지 성장)
PRAGMA journal_mode = WAL;   -- 쓰기 중 읽기 차단 없음
PRAGMA temp_store = MEMORY;  -- 임시 테이블 디스크 왕복 제거
```

적재는 분석이 끝난 뒤 **단일 트랜잭션 1회**로 수행한다. 라인마다 INSERT 하면 348만 트랜잭션이 되고 fsync가 처리 시간을 지배한다.

### 3.7 적용 ⑥: 네트워크가 알려준 크기를 신뢰하지 않는다 (이번 감사에서 수정)

클라이언트는 서버가 보낸 `RESULT_BEGIN`의 크기로 `reserve()`를 호출하고 있었다. 손상되거나 악의적인 서버가 `2^63`을 보내면 클라이언트가 즉사한다.

```cpp
if (declared > cfg.maxResultBytes) { fail(...); return; }               // 256 MB 상한
csv.reserve(std::min(declared, RESULT_RESERVE_CAP_BYTES));              // 실제 예약은 4 MB까지만
if (csv.size() + payload.size() > cfg.maxResultBytes) { fail(...); }    // 누적도 검사
```

원칙: **상대가 보낸 숫자는 할당 크기가 될 수 없다.** 프레임 헤더도 같은 이유로 `decodeHeader()`에서 `MAX_PAYLOAD`를 검증한 뒤에야 수용한다.

### 3.8 최종 메모리 예산

| 항목 | 크기 |
|---|---|
| 수신 청크 버퍼 (1회 할당, 재사용) | 64 KB |
| `LineSplitter` carry 버퍼 | ≤ 8 KB |
| 모듈×시간 집계 맵 (실측 127개 버킷) | ~16 KB |
| 속도 통계 (Welford 상태 25개 버킷) | ~2 KB |
| 이상 패턴 사전 (실측 5종, 상한 1,000종) | ~2 KB (최악 ~400 KB) |
| CSV 직렬화 버퍼 (스트리밍 전송) | ≤ 64 KB |
| **세션당 합계** | **< 1 MB** |
| SQLite 페이지 캐시 (프로세스 공용) | 2 MB |
| **서버 프로세스 실측 피크 (세션 1개, `--no-db`)** | **4.33 MB** |
| **서버 프로세스 실측 피크 (세션 1개, SQLite 적재 포함)** | **5.38 MB** |

---

## 4. 훼손 데이터 처리 알고리즘

### 4.1 원칙 세 가지

| 원칙 | 구현 |
|---|---|
| 실패는 예외가 아니라 **값** | `parseLine()`은 `std::optional<log_record>` + `parse_error&`를 반환하고 `noexcept` |
| 손상은 **라인 단위로 격리** | 한 줄의 실패가 다음 줄 처리에 영향을 주지 않음. 파서는 상태를 갖지 않는다 |
| 버린 데이터는 **반드시 보고** | 모든 실패는 유형별 카운터 + 지문 집계 + CSV 섹션으로 노출 |

예외를 쓰지 않는 이유는 성능이 아니라 **의미**다. 348만 줄 중 26줄이 손상된 것은 예외적 상황이 아니라 **정상적으로 예상되는 입력**이다. 예상되는 것에 예외를 쓰면 제어 흐름이 왜곡된다.

### 4.2 파싱 파이프라인

```
line ──▶ ① 공백/빈 줄 판정 ──────────────▶ EmptyLine (이상 아님, 별도 집계)
         ② 선행 '[' 검사 ────────────────▶ NoLeadingBracket   (HeadBraceLoss)
         ③ 대괄호 4필드 추출 ─────────────▶ UnclosedBracket    (OpenBraceLeak)
         ④ pid/tid/seq 전부 숫자인가 ─────▶ UnclosedBracket    (닫힘 누락의 실제 탐지 지점)
         ⑤ 타임스탬프 필드별 범위 검증 ───▶ BadTimestamp
         ⑥ "BYDA::" 태그와 모듈명 추출 ───▶ NoModuleTag        (garbage octets)
         ⑦ 숫자 필드 추출/범위 검증 ──────▶ BadNumber / OutOfRange / NonFinite
                     │
                     ▼
              정상 → 집계 (모듈×시간, Welford)
```

④가 설계상 중요한 지점이다. `]`가 빠진 라인(`...[1885246073 BYDA::X: rfLane[3`)은 `find(']')`가 **다음 필드의 닫는 괄호를 삼켜버려** 형태상 통과해버린다. 그래서 "추출된 pid/tid/seq가 전부 숫자인가"를 검사해야 비로소 탐지된다. 실제 파일의 `OpenBraceLeak` 6건이 이 검사로 잡힌다.

### 4.3 이상 분류 체계

11종의 `parse_error`를 6개 카테고리로 축약해 DB·CSV에 기록한다.

| 카테고리 | parse_error | 실제 파일에서 관측된 형태 |
|---|---|---|
| STRUCTURE | `NoLeadingBracket`, `UnclosedBracket`, `FieldCountMismatch`, `BadTimestamp` | 선행 `[` 소실, 닫는 `]` 소실 |
| ENCODING | `NoModuleTag` | `!@#$RAW_FRAME_DECODE_FAILURE_GARBAGE_OCTETS%^&*()` |
| NUMERIC | `BadNumber` | `nodeUID[NONE]`, `rfLane[X]` |
| RANGE | `OutOfRange`, `NonFinite` | `spd[888888888888888888888.88]` |
| OVERSIZE | `LineTooLong` | 8 KB 초과 라인 / 개행 없는 스트림 |
| UNKNOWN | 그 외 | 방어적 기본값 |

### 4.4 지문(fingerprint) 정규화 — 손상 라인의 폭발을 막는 핵심

같은 결함이 100만 번 반복되면 100만 행을 저장할 것인가? 정규화 후 해시하여 **한 행으로 집약**한다.

```
원본  : [2026-06-19_22:05:00.123456][7710][30482][1885246073 BYDA::OpenBraceLeak: rfLane[3]
정규화: [<TS>][<N>][<N>][<N> BYDA::OpenBraceLeak: rfLane[<N>]
지문  : FNV-1a 64bit → "a3f1c02b9d4e7761"
```

정규화 규칙: 타임스탬프 → `<TS>`, 숫자 → `<N>`, 8자리 이상 16진수 → `<HEX>`, 연속 공백 → 단일 공백, 200자로 절단.

실측 효과:

| 입력 | 라인 수 | 저장된 패턴 수 | 피크 RSS |
|---|---|---|---|
| 같은 결함 반복 (숫자만 다름) | 1,000,000 | **1** | 3,828 kB |
| 지문이 전부 다른 손상 라인 | 1,000,000 | **1,000 (상한)** + `dropped_patterns=999,000` | 4,476 kB |
| 실제 500 MB 파일 | 3,483,528 | 5 | 3,788 kB |

즉 **정규화는 정상적인 반복을 접고, 상한은 정규화를 무력화하려는 적대적 입력을 막는다.** 두 겹이 필요하다.

각 패턴은 최초 발생 라인 번호·바이트 오프셋·최종 발생 라인·누적 횟수·200자 샘플(비출력 문자는 `.`로 치환)을 함께 보관하므로, 집약해도 원본 위치 추적이 가능하다.

### 4.5 숫자 추출: `strtod` + `errno`의 함정 세 가지

`std::stod`는 예외를 던지고, GCC 9.4에는 `from_chars(double)`이 없다. 그래서 `strtod` + `errno`를 쓰는데, 여기에 함정이 있었고 이번에 전부 수정했다.

| 함정 | 증상 | 조치 |
|---|---|---|
| `strtod`가 너무 관대함 | `0x1A`, `inf`, `nan`, 선행 공백을 **정상 측정값으로 수용** → 평균 오염 | `isPlainDecimal()`로 `[+-]?digits[.digits][eE[+-]digits]` 형태만 통과 |
| `ERANGE`의 이중 의미 | 오버플로(`1e400`)와 **언더플로(`1e-320`)** 를 모두 `OutOfRange`로 오분류 | `errno==ERANGE && |v|>1.0` 일 때만 이상으로 판정. 언더플로는 정상값 |
| 도메인 범위 미검증 | 형식은 맞지만 물리적으로 불가능한 값 통과 | `SPD_MIN/SPD_MAX`(±1e9) 도메인 검증 추가 |

또한 필드명 매칭은 식별자 경계를 검사한다(`spd[`가 `avgspd[`의 접미사로 오탐되지 않도록).

### 4.6 초과 라인 처리 — 구조적으로 보고가 불가능했던 버그

`LineSplitter`는 8 KB 초과 라인을 잘라내면서 `truncated` 플래그를 만들었지만,

1. **한 청크 안에 통째로 들어온** 초과 라인은 `truncated=false`로 방출했고,
2. 호출자(`Session`, 오프라인 하네스)가 그 플래그를 `[&](std::string_view, bool){}`로 **버리고** 있었다.

결과적으로 `LineTooLong` / `OVERSIZE`는 코드에 존재하지만 **어떤 입력으로도 생성될 수 없었다.**

조치: 콜백을 `split_line{text, truncated, offset}` 구조체로 바꿔 플래그와 정확한 바이트 오프셋을 함께 전달하고, `StatsCollector::onLine()`이 `truncated`를 받아 OVERSIZE 이상으로 기록하도록 했다.

| 검증 | 수정 전 | 수정 후 |
|---|---|---|
| 개행 없는 200 MB 입력 | OVERSIZE 0건 | OVERSIZE 1건, `truncated_lines=1` |
| 8 KB 초과 라인 포함 파일 | OVERSIZE 0건 | OVERSIZE 1건 |
| 500 MB 합성 부하(19배 확대) | 0건 | 19건 |

### 4.7 Welford 온라인 알고리즘 — 정확도와 메모리를 동시에

348만 표본의 평균·표준편차를 구할 때 `Σx`, `Σx²`를 누적하는 방식은 두 큰 수의 차로 분산을 계산해 **자리수 손실(catastrophic cancellation)** 이 발생한다. `spd` 값이 137,500 수준이면 `Σx²`는 10¹⁶을 넘어 double의 유효자릿수를 갉아먹는다.

```cpp
void add(double x) {                    // 상태는 (count, mean, m2) 24바이트뿐
    ++count;
    const double delta = x - mean;
    mean += delta / count;
    m2   += delta * (x - mean);         // 두 큰 수의 차를 만들지 않는다
}
```

부수 효과가 두 가지 더 있다.
- **표본을 저장하지 않는다.** 348만 개를 배열에 모으면 28 MB, Welford는 24 바이트.
- **병합 가능하다.** `m2`를 DB에 저장하므로 여러 run의 통계를 나중에 합칠 수 있다. (`speed_hourly.m2_spd`)

범위를 벗어난 값은 평균에 넣지 않고 `outlier_discarded`로 따로 센다. 실제 파일에서 6건.

### 4.8 실제 500 MB 파일 처리 결과

```
total_lines,3483528     valid_lines,3483515     anomaly_lines,26
distinct_anomaly_patterns,5   truncated_lines,0   dropped_patterns,0   dropped_buckets,0
speed: sample_count=580,661  average=137500.000000  outlier_discarded=6
```

| 카테고리 | 오류 코드 | 모듈 | 건수 | 최초/최종 라인 |
|---|---|---|---|---|
| NUMERIC | BadNumber | CorruptPayload | 7 | 767,221 / 3,326,723 |
| RANGE | OutOfRange | BeyondLimit | 6 | 329,789 / 2,720,414 |
| STRUCTURE | UnclosedBracket | — | 6 | 1,057,172 / 3,348,169 |
| ENCODING | NoModuleTag | — | 5 | 138,511 / 2,552,153 |
| STRUCTURE | NoLeadingBracket | — | 2 | 584,903 / 2,605,309 |

26건의 손상이 있었지만 **처리 중단·크래시·통계 오염은 0건**이고, 정상 라인 3,483,515건의 집계는 그대로 산출되었다.

---

## 5. 적대적 입력 방어 실측 (시나리오 A~H)

정상 데이터에 대한 최적화는 검증이 쉽다. 어려운 것은 **자료구조를 부풀리도록 의도적으로
구성한 입력**에서도 메모리가 상수로 유지되는가다. 아래 8개 시나리오는 각각 특정 방어 기전을
겨냥해 설계했고, 전부 실제로 실행해 측정했다.

| 시나리오 | 공격 표면 | 방어 기전 | 결과 | 피크 RSS |
|---|---|---|---|---|
| **A** 개행 없는 거대 라인 | 라인 조립 버퍼 | carry 8 KB 상한 | OVERSIZE 1건 보고 후 계속 | 3,788 kB |
| **B** 초과 라인 혼입 | 라인 절단 보고 경로 | `truncated` 플래그 전파 | OVERSIZE로 집계 | 3,788 kB |
| **C** 동일 결함 대량 반복 | 이상 패턴 사전 | 지문 정규화 | 100만 줄 → 패턴 1건 | 3,828 kB |
| **D** 지문 회피 시도 | 이상 패턴 사전 | 사전 1,000종 상한 | 1,000종 저장 + 999,000 드롭 통보 | 4,476 kB |
| **E** 집계 버킷 폭발 | 시간/모듈 집계 맵 | 8,784 / 50,000 상한 | 8,787 버킷 + 3,941,216 드롭 통보 | 10,884 kB |
| **F** 프레임 길이 위조 | 수신 버퍼 할당 | `MAX_PAYLOAD` 헤더 검증 | 할당 전 프레임 거부, 연결 종료 | — |
| **G** 프레임 순서 위반 | 세션 상태 기계 | 상태 검증 + ERROR 응답 | `ERROR 400` 회신 후 종료 | — |
| **H** 무응답·연결 절단 | 세션 수명 | I/O 타임아웃 + RAII 언와인딩 | `ERROR 408` / run 상태 기록 | — |

---

### 5.A 개행 없는 거대 라인 — carry 버퍼 상한

| | |
|---|---|
| **공격 의도** | 라인 조립 버퍼(`carry_`)를 무한히 키워 메모리를 고갈시킨다 |
| **입력 구성** | 개행 문자가 하나도 없는 200 MB 단일 라인 (`'X' × 209,715,200`) |
| **방어 기전** | `LineSplitter::appendCarry()` — `carry_.size() + chunk.size() > MAX_LINE(8 KB)` 이면 접두부만 남기고 `overflow_` 플래그를 세운 뒤, **다음 개행이 나올 때까지 입력을 버린다** |
| **관측 결과** | 처리 15 ms, **피크 RSS 3,788 kB**. 결과 CSV에 `truncated_lines,1` 과 `OVERSIZE,LineTooLong` 1행 |
| **의미** | 입력이 200 MB든 200 GB든 이 경로의 메모리는 8 KB로 고정된다. 버린 사실은 카운터로 노출된다 |
| **고정 테스트** | `TDD_splitterBoundsRunawayLineWithoutNewline` (splitter_unit) |

### 5.B 8 KB 초과 라인이 정상 라인 사이에 혼입 — 절단 보고 경로

| | |
|---|---|
| **공격 의도** | 상한에 걸려 잘린 라인을 **정상 라인처럼 통과시켜** 통계를 오염시킨다 |
| **입력 구성** | 정상 라인 사이에 9,000 byte 라인 1개를 삽입. 이 라인은 **한 청크 안에 통째로** 들어온다 (경계에 걸치지 않는 경우) |
| **방어 기전** | `LineSplitter` 가 `split_line{text, truncated, offset}` 을 방출하고, `StatsCollector::onLine()` 이 `truncated` 를 받아 파싱을 건너뛰고 OVERSIZE 이상으로 기록 |
| **관측 결과** | 수정 전 **OVERSIZE 0건**(구조적으로 생성 불가), 수정 후 **1건**. 500 MB 합성 부하(19배 확대)에서 19건 검출 |
| **의미** | 이 시나리오가 없었다면 "OVERSIZE 카테고리가 코드에 존재하지만 어떤 입력으로도 만들어지지 않는" 상태를 발견하지 못했다 |
| **고정 테스트** | `TDD_splitterFlagsOversizeLineInsideOneChunk`, `TDD_splitterFlagsOversizeLineAcrossChunks` |

### 5.C 동일 결함 대량 반복 — 지문 정규화

| | |
|---|---|
| **공격 의도** | 같은 손상을 대량 반복해 이상 패턴 테이블을 라인 수만큼 키운다 |
| **입력 구성** | 구조가 동일하고 **숫자만 다른** 손상 라인 1,000,000줄 (81 MB) |
| **방어 기전** | `normalizeForFingerprint()` 가 타임스탬프→`<TS>`, 숫자→`<N>`, 장문 16진수→`<HEX>`, 연속 공백→단일 공백으로 치환한 뒤 FNV-1a 64로 해시. 같은 결함은 같은 지문이 된다 |
| **관측 결과** | 처리 238 ms, **패턴 1건**으로 집약, 피크 RSS 3,828 kB. 원본 추적을 위해 최초/최종 라인 번호·바이트 오프셋·200자 샘플은 보존 |
| **의미** | 정상적인 반복(같은 버그가 계속 찍히는 실제 로그)에 대한 1차 방어 |
| **고정 테스트** | `TDD_statsCollectorAggregatesMixedStream` (parser_unit) |

### 5.D 지문 회피 시도 — 패턴 사전 상한

| | |
|---|---|
| **공격 의도** | 정규화로 접히지 않도록 **숫자가 아닌 문자**를 매번 바꿔 지문을 전부 다르게 만든다 (5.C의 방어를 무력화) |
| **입력 구성** | 12자 랜덤 대문자 태그를 포함한 서로 다른 손상 라인 1,000,000줄 (38 MB) |
| **방어 기전** | `StatsCollector::MAX_DISTINCT_PATTERNS = 1,000`. 사전이 가득 차면 새 패턴을 만들지 않고 `droppedPatterns_` 만 증가 |
| **관측 결과** | 처리 215 ms, 저장 패턴 **1,000종**, `dropped_patterns=999,000`, 피크 RSS 4,476 kB |
| **의미** | 정규화(5.C)와 상한(5.D)은 **둘 다 필요하다**. 정규화만 있으면 이 입력에 무너지고, 상한만 있으면 정상 로그에서 의미 있는 패턴이 조기에 잘린다 |
| **고정 테스트** | `TDD_statsCollectorBoundsBucketGrowth` (동일 원리, 버킷 측) |

### 5.E 집계 버킷 폭발 — 시간/모듈 맵 상한

| | |
|---|---|
| **공격 의도** | **파싱에 성공하는 정상 라인**만으로 집계 맵을 키운다. 손상 데이터 방어를 우회하는 경로다 |
| **입력 구성** | 문법적으로 완전히 정상이며 `date+hour` 조합이 전부 다른 2,000,000줄 (107 MB) |
| **방어 기전** | `speedHourly_` 8,784개(366일×24h), `moduleHourly_` 50,000개 상한. 기존 키는 항상 갱신하고, **새 키만** 상한 검사 후 `droppedBuckets_` 로 계상 |
| **관측 결과** | 아래 표 참조 |

| 지표 | 상한 도입 전 | 상한 도입 후 |
|---|---|---|
| 피크 RSS | **749,608 kB (732 MB)** | **10,884 kB (10.6 MB)** |
| 처리 시간 | 4.16 s | 1.05 s |
| `speed_hourly` 행 수 | 2,000,003 | 8,787 |
| 출력 CSV 크기 | 148.8 MB | 1.4 MB |
| 드롭 통보 | 없음 | `dropped_buckets,3941216` |

| | |
|---|---|
| **의미** | 스트리밍만으로는 부족하다. **집계 상태에 상한이 없으면 입력에 비례해 메모리가 자란다**는 것을 69배 차이로 보여준다. 결과 CSV가 148 MB로 폭증해 수신 측 클라이언트까지 위협하던 문제도 함께 사라진다 |
| **고정 테스트** | `TDD_statsCollectorBoundsBucketGrowth` (concurrency_unit) |

### 5.F 프레임 길이 필드 위조 — 수신 버퍼 할당 차단

| | |
|---|---|
| **공격 의도** | 프레임 헤더의 `length` 에 거대한 값을 넣어 서버가 그 크기만큼 버퍼를 할당하게 만든다 (단일 패킷 OOM) |
| **입력 구성** | 정상 magic + `UPLOAD_BEGIN` 타입 + `length = 2^40 (1 TB)` 인 16 byte 헤더 하나 |
| **방어 기전** | `decodeHeader()` 가 magic 과 함께 `length <= MAX_PAYLOAD(1 MB)` 를 검사한다. **검증 전에는 어떤 할당도 하지 않는다** |
| **관측 결과** | 서버가 응답 없이 세션 종료(수신 바이트 0), 로그: `[WARN] [net/handshake_failed] ... Error`. 메모리 증가 없음 |
| **의미** | "상대가 보낸 숫자는 할당 크기가 될 수 없다"는 원칙의 구현. 같은 원칙을 클라이언트의 `RESULT_BEGIN` 처리에도 적용했다(256 MB 상한 + 4 MB 예약 상한) |
| **고정 테스트** | `session_protocol` 스위트의 프레임 검증 경로 |

### 5.G 프레임 순서 위반 — 세션 상태 기계

| | |
|---|---|
| **공격 의도** | 형식은 유효하지만 순서가 잘못된 프레임을 보내 서버를 미정의 상태로 몰거나 무한 대기시킨다 |
| **입력 구성** | 핸드셰이크 없이 `RESULT_CHUNK`(0x21) 를 먼저 전송 |
| **방어 기전** | `Session::run()` 이 첫 프레임은 `UPLOAD_BEGIN` 만 허용하고, 업로드 루프는 `UPLOAD_CHUNK`/`UPLOAD_END` 외의 타입을 거부한다 |
| **관측 결과** | `ERROR(0x7F)` 프레임 회신, 코드 `400 unexpected frame`, 세션 정상 종료. 서버는 계속 서비스 |
| **의미** | 잘못된 입력에 **침묵하지 않고 이유를 회신**한다. 클라이언트가 원인을 알 수 있어야 재시도 정책을 세울 수 있다 |
| **고정 테스트** | `TDD_sessionRejectsUnexpectedFrameWithErrorReply` |

### 5.H 무응답·연결 절단 — 세션 수명과 상태 기록

| | |
|---|---|
| **공격 의도** | 업로드를 시작한 뒤 침묵하거나 연결을 끊어 서버 스레드·소켓·DB 연결을 붙잡아 둔다 (자원 고갈) |
| **입력 구성** | ① `UPLOAD_BEGIN` + 5,600 byte 전송 후 **소켓 강제 절단** ② `UPLOAD_BEGIN` 후 **무한 침묵**(서버 `--io-timeout-ms 1200`) |
| **방어 기전** | 모든 소켓 I/O에 타임아웃, 실패는 예외가 아닌 `io_result` 값으로 처리, `UniqueFd`/RAII 로 전 경로 자원 해제. 실패한 run도 상태와 함께 DB에 기록 |
| **관측 결과 ①** | `[WARN] [net/upload_link_lost] after 5600 bytes (Closed)` → `run_id=1 status=FAILED, received_bytes=5600` 로 DB 기록 |
| **관측 결과 ②** | **1.52 s 후** `ERROR 408 "upload idle timeout"` 회신 → `run_id=1 status=TIMEOUT` 으로 DB 기록 |
| **의미** | 실패한 전송도 증거로 남는다. "언제 어디까지 받았는지"가 DB에 남아야 사후 분석이 가능하다 |
| **부수 발견** | 이 시나리오를 실측하다 **`runs.status` CHECK 제약이 `CANCELLED`/`TIMEOUT` 을 허용하지 않아 실패 run 기록이 거부되는 결함**을 발견했다. 스키마를 v2로 올려 두 상태를 허용하고, 구버전 DB 파일을 만나면 경고 로그를 남기도록 수정했다 |
| **고정 테스트** | `TDD_sessionSurvivesClientDisappearingMidUpload`, `TDD_sessionIdleTimeoutIsReportedToClient` |

---

## 6. 성능·메모리 최종 결과

| 항목 | 요구/기준 | 실측 |
|---|---|---|
| 500 MB 처리 시간 (종단간, 원본 파일이 `/mnt/c` Windows 마운트) | 3.5 s 이내 | **3.49 s** |
| 500 MB 처리 시간 (종단간, 원본 파일이 네이티브 ext4) | — | **3.08 s** |
| 500 MB 처리 시간 (파일→CSV, 네트워크 미경유) | — | 4.52 s |
| 서버 피크 RSS | 50 MB 이내 | **4.33 MB** (`--no-db`) / 5.38 MB (SQLite 적재 포함) |
| 클라이언트 피크 RSS | — | 3.72 MB |
| 처리량 | — | 138 MB/s (`/mnt/c`) / 164 MB/s (ext4) |
| 메모리 누수 | 0 | ASan/UBSan 0건 |
| 빌드 경고 | 0 | `-Wall -Wextra -Wpedantic` 0건 |
| 동시 세션 | 8 (설정 가능) | 4 동시 업로드 결과 일치 검증 |

---

## 7. 설계 판단 요약

| 선택 | 대안 | 선택 이유 |
|---|---|---|
| 스트리밍 파싱 | 파일 수신 후 일괄 파싱 | 메모리가 입력 크기에 비례하지 않게 하는 유일한 구조 |
| `string_view` 무할당 | 라인별 `std::string` | 시간 이득은 5 %지만 다중 세션에서의 할당자 경합을 원천 제거 |
| `optional` + 오류 코드 | 예외 | 손상 라인은 예외 상황이 아니라 예상된 입력 |
| 정규화 지문 + 상한 | 전체 저장 / 상한만 | 정규화는 정상 반복을, 상한은 적대적 입력을 막는다. 둘 다 필요 |
| Welford | `Σx`, `Σx²` | 자리수 손실 회피 + 표본 미저장 + run 간 병합 가능 |
| 분석 종료 후 단일 트랜잭션 | 라인별 INSERT | fsync가 처리 시간을 지배하는 것을 방지 |
| 드롭 사실을 CSV/로그에 노출 | 조용히 버림 | "메모리를 지키느라 버린 데이터"는 운영자가 알아야 할 정보 |

---

## 8. 재현 방법

```bash
# 1) 실제 과제 파일 처리 (시간 + 피크 RSS)
/usr/bin/time -v ./build/byda_analyze Data/BYDA_Test_Log_500MB.log /tmp/real.csv 2>&1 \
  | grep -E "analyze|Maximum resident"

# 2) 대조군 A/B/C 와의 비교 (소스는 scripts/baseline/, 컴파일까지 스크립트가 수행)
scripts/baseline/run_baselines.sh
#    대조군 A: 전체 버퍼링          time=11.07 s  peakRSS=1,644,912 kB
#    대조군 B: 스트리밍+std::string  time= 3.18 s  peakRSS=    3,460 kB
#    대조군 C: 스트리밍+string_view  time= 2.95 s  peakRSS=    3,556 kB
#    본 구현 (파싱·통계 포함)        time= 4.52 s  peakRSS=    3,788 kB

# 3) 시나리오 D — 지문이 전부 다른 손상 라인 100만 줄
python3 -c "
import random,string
random.seed(1)
with open('/tmp/hostile.log','w') as f:
    for _ in range(1000000):
        t=''.join(random.choice(string.ascii_uppercase) for _ in range(12))
        f.write('%s_GARBAGE_FRAME_%s\n'%(t,t))"
/usr/bin/time -f "peakRSS=%M kB" ./build/byda_analyze /tmp/hostile.log /tmp/h.csv
grep -E "distinct_anomaly_patterns|dropped_patterns" /tmp/h.csv

# 4) 시나리오 A — 개행 없는 200 MB 단일 라인
python3 -c "open('/tmp/noeol.log','w').write('X'*209715200)"
/usr/bin/time -f "peakRSS=%M kB" ./build/byda_analyze /tmp/noeol.log /tmp/n.csv
grep -E "truncated_lines|OVERSIZE" /tmp/n.csv

# 5) 수정 전/후 A/B 자동 비교 (git worktree 로 이전 커밋을 함께 빌드해 측정)
bash scripts/verify_fixes.sh

# 6) 알고리즘 불변식 테스트
cd build && ctest --output-on-failure
```
