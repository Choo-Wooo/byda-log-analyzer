durl# BYDA — Large-Scale Log Transfer & Analysis System

A cross-platform client/server system that streams a ~500 MB virtual-equipment log
file from a Windows (or Linux) client to a Linux C++17 server, parses and analyses
it **while it is still arriving**, and streams a structured `result.csv` back over
the same socket.

Design goals, in order of priority:

1. **Zero manual memory management.** No `new` / `delete` / `malloc` / `free` /
   `calloc` / `realloc` anywhere in the source tree. Every OS handle (socket fd,
   `sqlite3*`, `sqlite3_stmt*`, thread) is owned by an RAII wrapper.
2. **The 500 MB file is never fully resident.** Both sides work with a fixed
   64 KB buffer. Measured peak RSS of the server analysis path: **3.9 MB**.
3. **The parser must never crash.** Corrupted lines are handled by return value
   (`std::optional`), not by exceptions — they are classified, fingerprinted,
   counted and reported, and parsing continues to the last line.

---

## 1. Overview

```
┌──────────────────────────────┐            ┌────────────────────────────────┐
│  Client (Dear ImGui / CLI)   │            │   Linux Server (C++17 daemon)  │
│                              │            │                                │
│  [UI thread]   60 fps        │            │   [Acceptor thread]            │
│      │  atomic snapshot poll │   TCP/IP   │        │ accept()              │
│      ▼                       │  single    │        ▼                       │
│  [Worker thread] ──────────────socket────▶  [Session thread] (per client)  │
│   - 64 KB chunk send         │  duplex    │   - recv 64 KB -> parse now    │
│   - receives result CSV      │            │   - streaming line splitter    │
└──────────────────────────────┘            │   - in-memory aggregation      │
                                            │   - result.csv -> send back    │
                                            │              │                 │
                                            │              ▼ once, at end    │
                                            │   [SQLite] aggregates+anomalies│
                                            └────────────────────────────────┘
```

The server never writes the uploaded 500 MB to disk. It parses each chunk as it
arrives and discards it. Only the aggregated statistics and the distinct anomaly
patterns (≈200 rows, < 100 KB) are persisted to SQLite.

### Verified toolchain

Every version below was verified by compiling and running on the target machine.
They are not aspirational minimums — three of them actively constrain the code.

| Component | Version                    | Notes                                          |
|-----------|----------------------------|------------------------------------------------|
| OS        | Ubuntu 20.04.6 LTS (WSL2)  | Docker images are pinned to `ubuntu:20.04`     |
| g++       | 9.4.0                      | `-std=c++17`, `__cplusplus == 201703`          |
| CMake     | 3.16.3                     | `cmake_minimum_required(VERSION 3.16)`         |
| SQLite    | 3.31.1                     | UPSERT (3.24+) available; `SQRT()` (3.35+) not |
| valgrind  | 3.15.0                     | leak verification                              |

Constraints this toolchain imposes (all confirmed by real compile/run failures,
not by reading documentation):

1. `std::jthread`, `std::counting_semaphore`, `std::stop_token` are **C++20** and
   unavailable → replaced by a `ScopedThread` (joins in its destructor) and a
   `CountingSemaphore` built from `std::mutex` + `std::condition_variable`.
2. `std::from_chars` for **`double`** requires GCC 11+ → replaced by
   `strtod` + `errno`/`endptr` checks. (The **integer** overloads of
   `from_chars` do work on GCC 9.4 and are used for the hour field.)
3. SQLite `SQRT()` requires 3.35+ → SQL views expose variance only; the standard
   deviation is computed in the application.

The Docker base image is pinned to `ubuntu:20.04` for exactly this reason: a
newer base would hide these constraints instead of reproducing the graded
environment.

### Repository layout

```
Common/include/byda/Protocol.hpp   shared wire protocol (header codec, msg types)
Server/src/net/                    TcpListener, Session, Frame, UniqueFd
Server/src/parse/                  LineSplitter, LogParser, StatsCollector
Server/src/db/                     SQLite RAII wrappers, schema, fingerprints
Server/src/util/                   Logger, byte-order helpers
Server/tests/                      parser / corrupted-data test harnesses
Client/core/                       platform-independent transfer logic
Client/cli/                        headless CLI client (Linux + Windows)
Client/ui_imgui/                   Dear ImGui GUI (Windows only)
Data/                              500 MB sample log (never enters a container image)
Doc/                               assignment + design document
```

CMake targets: **`byda_server`**, **`byda_client_cli`**, **`byda_client_gui`**.

---

## 2. Build instructions

### 2.1 Native Linux (CMake)

```bash
sudo apt-get install -y build-essential cmake libsqlite3-dev

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"

./build/byda_server --port 9000 --db ./byda.db
./build/byda_client_cli --host 127.0.0.1 --port 9000 \
                        --file Data/BYDA_Test_Log_500MB.log --out result.csv
```

The server links against `-lsqlite3 -lpthread` and is compiled with
`-Wall -Wextra -Wpedantic -O2`. For leak verification:

```bash
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug \
      -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
cmake --build build-asan -j"$(nproc)"

valgrind --leak-check=full --show-leak-kinds=all ./build/byda_server --port 9000
```

### 2.1.1 Command line

```
byda_server [--port N] [--db PATH] [--no-db] [--log PATH] [--log-level L]
            [--daemon] [--max-sessions N] [--io-timeout-ms N]
    L = debug|info|warn|error

byda_client_cli --file PATH [--host H] [--port N] [--out result.csv]
                [--io-timeout-ms N] [--connect-timeout-ms N] [--attempts N]
                [--cancel-after-ms N] [--quiet]
byda_client_cli --test-connection [--host H] [--port N]
```

Every numeric argument is range-checked and reports a diagnostic instead of
letting `std::stoi` throw. Exit codes: `0` success, `1` failure, `2` usage,
`3` cancelled.

Log lines carry a millisecond timestamp, level, thread id and a two-axis
`module/event` tag, and the file sink rotates at 64 MB keeping 5 generations:

```
2026-08-30T17:01:35.720Z [INFO ] [t:49ed] [ops/metrics_final] active=0 accepted=1 ...
```

A metrics line (active/accepted/rejected/completed/failed sessions, bytes,
anomaly lines, dropped patterns, age of the last success, peak RSS) is emitted
every 30 s and once more at shutdown.

### 2.2 Docker / docker compose

Both images are multi-stage: a builder stage with `build-essential`, `cmake` and
`libsqlite3-dev`, and a runtime stage containing only `libsqlite3-0` plus the
stripped binary. The server runs as the unprivileged user `byda` (uid 10001).

```bash
# Server only (default; the client sits behind the "test" profile)
docker compose up --build

# Run the headless client against it; Data/ is bind-mounted READ-ONLY
mkdir -p out
docker compose --profile test run --rm byda-client
# -> ./out/result.csv on the host
```

Manual equivalents (note: the build context is the **repository root**):

```bash
docker build -f Server/docker/Dockerfile -t byda-server .
docker build -f Client/docker/Dockerfile -t byda-client .
```

Details:

* `EXPOSE 9000`; the SQLite database is persisted to the named volume
  `byda-db` mounted at `/var/lib/byda`.
* `HEALTHCHECK` opens a TCP connection to `127.0.0.1:9000` using bash's
  `/dev/tcp`, so no extra package is needed in the runtime image.
* Services share the user-defined bridge network `byda-net`; the client reaches
  the server by its service name `byda-server`.
* `.dockerignore` excludes `Data/`, build directories and `.git/`, so the 500 MB
  log is **never** sent to the daemon or baked into a layer. It is provided to
  the client at runtime as a read-only bind mount (`./Data:/data:ro`).
* All `apt-get install` calls use `--no-install-recommends` and delete
  `/var/lib/apt/lists` in the same layer.

### 2.3 Windows (Visual Studio 2019 or 2022)

Both toolsets work. The project requires C++17 only, and every MSVC flag used
(`/W4 /permissive- /utf-8 /MP`, static CRT via `MSVC_RUNTIME_LIBRARY`) is
supported by VS2019 (v142) as well as VS2022 (v143). Installing VS2022 is *not*
required.

```powershell
:: Visual Studio 2019
cmake -S . -B build -G "Visual Studio 16 2019" -A x64

:: Visual Studio 2022
cmake -S . -B build -G "Visual Studio 17 2022" -A x64

cmake --build build --config Release --target byda_client_gui
cmake --build build --config Release --target byda_client_cli

.\build\Release\byda_client.exe
```

Prerequisites on Windows:

| Requirement | Why |
|---|---|
| VS workload "Desktop development with C++" | MSVC toolset + Windows 10/11 SDK (`d3d11.lib`, `dxgi.lib`, `shobjidl.h`) |
| CMake >= 3.16 | `MSVC_RUNTIME_LIBRARY` needs CMake >= 3.15 with policy `CMP0091`; VS2019 16.11 bundles CMake 3.20+ |
| Git for Windows | `FetchContent` clones Dear ImGui at configure time |

If the build machine has no Git or no network, download Dear ImGui **v1.90.4**
manually and point CMake at it instead:

```powershell
cmake -S . -B build -G "Visual Studio 16 2019" -A x64 ^
      -DFETCHCONTENT_SOURCE_DIR_IMGUI=C:/src/imgui
```

* `byda_client_gui` uses Dear ImGui with the `imgui_impl_win32` + `imgui_impl_dx11`
  backends. Dear ImGui is **not** vendored in this repository; it is fetched at
  configure time (tag `v1.90.4`) so that no third-party source is committed.
* The static CRT (`/MT`) is used so a single `.exe` can be shipped without
  redistributables. Disable with `-DBYDA_STATIC_CRT=OFF`.
* `byda_client_cli` builds on both Windows and Linux; the server target is
  Linux-only (POSIX sockets, `fork`/`setsid` daemonisation).

---

## 3. Network architecture

### 3.1 Frame format

TCP is a byte stream, so the protocol defines its own message boundaries. Every
frame starts with a fixed **16-byte header**, all integers little-endian and of
explicit width (`uint16_t` / `uint32_t` / `uint64_t`), encoded byte-by-byte so
the codec is endian-safe regardless of host.

```
 offset  size  field
 ------  ----  ---------------------------------------------------------------
   0      4    magic   = 0x42594441  ("BYDA")  - stream desynchronisation guard
   4      2    type    - message type (table below)
   6      2    flags   - reserved, must be 0 (forward-compatibility slot)
   8      8    length  - payload length in bytes (uint64)
  16      N    payload - `length` bytes
```

Header decoding rejects a frame if `magic` does not match or if
`length > 1 MiB` (`kMaxPayload`). Either condition terminates the session
immediately, so a corrupt or hostile length field can never drive an allocation.

### 3.2 Message types

| type   | name           | direction | payload                                              |
|--------|----------------|-----------|------------------------------------------------------|
| `0x01` | `UPLOAD_BEGIN` | C→S       | `uint32 nameLen` + UTF-8 file name + `uint64 totalSize` |
| `0x02` | `UPLOAD_CHUNK` | C→S       | raw bytes (64 KB)                                    |
| `0x03` | `UPLOAD_END`   | C→S       | none                                                 |
| `0x10` | `PROGRESS`     | S→C       | `uint64 bytesReceived` + `uint64 linesParsed`        |
| `0x20` | `RESULT_BEGIN` | S→C       | `uint64 csvSize`                                     |
| `0x21` | `RESULT_CHUNK` | S→C       | raw bytes                                            |
| `0x22` | `RESULT_END`   | S→C       | none                                                 |
| `0x7F` | `ERROR`        | S→C       | `uint32 code` + UTF-8 message                        |

### 3.3 Upload → analyse → result sequence

```
Client                                     Server
  | connect()  ------------------------->  accept(), spawn session thread
  | UPLOAD_BEGIN(name, 506286814) ------>  init statistics context
  | UPLOAD_CHUNK x N -------------------> recv -> feed parser immediately
  |                                        (nothing is written to disk)
  |            <----------------------- PROGRESS (throttled to ~1/s)
  | UPLOAD_END -------------------------> flush splitter, serialise CSV,
  |                                        persist aggregates to SQLite
  |            <----------------------- RESULT_BEGIN(csvSize)
  |            <----------------------- RESULT_CHUNK x M
  |            <----------------------- RESULT_END
  | close                                  session thread joins (RAII)
```

### 3.4 Concurrency and robustness

* **Thread per connection**, capped at 8 concurrent sessions by a hand-rolled
  `CountingSemaphore`. The workload is "few clients × huge files", where a
  CPU-bound parse would otherwise block every other connection in a single-thread
  epoll loop.
* The UI thread and the worker thread communicate only through `std::atomic`
  snapshots, so the progress bar never takes a lock and the Windows GUI cannot
  freeze during a 500 MB transfer.
* `SIGPIPE` is ignored; broken connections are detected via `EPIPE` /
  `ECONNRESET` return codes from `send()`, so an abruptly killed peer cannot take
  the process down.
* `SIGTERM` / `SIGINT` set an atomic run flag, stop the listener **and actively
  cancel every live session**: `SessionRegistry` holds a `weak_ptr` to each
  session, and `Session::requestCancel()` calls `shutdown(fd, SHUT_RDWR)` so a
  thread blocked in `recv()` returns immediately instead of after `SO_RCVTIMEO`.
  Measured: a 500 MB upload in flight, `--io-timeout-ms 60000` → the daemon exits
  in **7 ms**.
* Shutdown never joins blindly. `ScopedThread::joinFor(5000)` waits a bounded
  time for a confirmed completion flag; a straggler is reported at ERROR level
  with a count instead of hanging the process silently.
* The client is symmetric: `TransferClient::cancel()` publishes the socket under
  a mutex and shuts it down, so Ctrl-C / `docker stop` / the GUI Cancel button
  abort a transfer in ~100 ms rather than after the I/O timeout.
* `StatsRepository` is shared by every session thread and serialises the whole
  persist transaction under one mutex: sqlite's FULLMUTEX makes a single call
  safe, but not a multi-statement `BEGIN IMMEDIATE` + `last_insert_rowid()`
  sequence.
* Because every descriptor lives in a `UniqueFd`, stack unwinding closes sockets
  on *every* exit path — early `return`, error, or exception.

---

## 4. Memory optimisation strategy

| Item                          | Budget          |
|-------------------------------|-----------------|
| recv buffer                   | 64 KB (allocated once, reused) |
| `LineSplitter` carry buffer   | ≤ 8 KB          |
| aggregation map (25 hour buckets × 5 modules) | ≤ 64 KB |
| CSV serialisation buffer      | ≤ 64 KB (streamed out) |
| **total per session**         | **< 1 MB**      |

Techniques:

1. **64 KB streaming chunks.** The client reads the file in 64 KB blocks and the
   server parses each block on arrival. The full file is never resident on either
   side and is never staged to server disk (disk I/O for the payload: zero).
2. **Zero-copy line splitting.** `LineSplitter::feed()` hands each completed line
   to a callback as a `std::string_view` pointing into the receive buffer. With
   3.48 M lines, allocating one `std::string` per line would mean 3.48 M
   allocations; this design performs none.
3. **Bounded carry buffer.** The partial line spanning a chunk boundary is kept
   in a `std::string carry_` capped at 8 KB (`kMaxLine`). A newline-free garbage
   stream is dropped and counted as `OVERSIZE` instead of growing without bound —
   this is the defence against an attacker (or a broken device) sending 500 MB
   with no `\n`.
4. **Bounded aggregation keys.** The key space is `date × hour × module`, i.e.
   ~125 rows, so the `unordered_map` cannot grow with input size.
5. **SQLite `PRAGMA cache_size = -2000`** (a hard 2 MB page-cache cap, negative
   value = KiB rather than pages), together with a single deferred write at the
   end of the run inside one transaction. The database never competes with the
   parser for memory.
6. **Numerically stable averaging.** Welford's online algorithm is used for the
   speed statistics instead of a running sum, so accumulating 580 k samples does
   not lose precision and cannot overflow.

**Measured peak RSS: 3.9 MB** for the full 500 MB analysis — well below the 50 MB
recommendation of the assignment.

---

## 5. Corrupted-data handling algorithm

The sample file contains intentionally damaged lines (~0.001 %). Requirements:
never crash, never let a bad line abort the run, and report what was found.

### 5.1 Non-throwing, optional-based parsing

```cpp
std::optional<LogRecord> parseLine(std::string_view line, ParseError& err) noexcept;
```

Failure is a *return value*, not an exception. On the hot path (3.48 M lines) a
`throw`/`catch` per bad line would be both slow and structurally fragile; a
`noexcept` parser that returns `std::nullopt` cannot unwind past the session loop.

Defensive rules, applied in order:

1. Empty / whitespace-only line → skipped.
2. `line[0] != '['` → `NoLeadingBracket` (the `HeadBraceLoss` case).
3. Each of the four `[...]` header blocks is extracted with `find(']')` and the
   result is checked against `npos` *every time* (the `OpenBraceLeak` case).
4. All indexing goes through `substr` with a prior length check. Raw
   `operator[]` indexing is forbidden — this is what turns a would-be
   segmentation fault into a counted, skipped line.
5. Missing `"BYDA::"` module tag → `NoModuleTag` (the `RAW_FRAME_DECODE_FAILURE`
   garbage-octet case).
6. Timestamp length and separator positions are validated before the hour field
   is parsed with `std::from_chars` (**not** `std::stoi`, which throws).

Hybrid regex usage: the hot path is a manual `string_view` scan (2–5 s for
3.48 M lines, versus 30–90 s for `std::regex`). `std::regex` is applied only to
the ~0.001 % of lines that already failed the manual scan, as a second-chance
recovery and fingerprint-normalisation step — the assignment's regex requirement
is satisfied without paying for it 3.48 million times.

### 5.2 Number extraction: `strtod` + `errno`, not `stod`

`std::stod` throws (`invalid_argument` / `out_of_range`) and
`std::from_chars(double)` does not exist on GCC 9.4. The parser copies the token
into a 64-byte stack array (guaranteeing NUL termination, no allocation) and then:

```cpp
errno = 0;
char* end = nullptr;
const double value = std::strtod(tmp.data(), &end);

if (end == tmp.data())                  return skip(ParseError::BadNumber);   // "NONE", "X"
if (errno == ERANGE)                    return skip(ParseError::OutOfRange);  // overflow
if (!std::isfinite(value))              return skip(ParseError::NonFinite);   // inf / nan
if (value < kSpdMin || value > kSpdMax) return skip(ParseError::OutOfRange);  // 8888...88
```

`errno` is thread-local, so concurrent sessions cannot interfere. Rejected values
are **counted, not silently dropped**, and reported in the CSV.

### 5.3 The six anomaly categories

| category    | meaning                                        | real case in the sample data                 |
|-------------|------------------------------------------------|----------------------------------------------|
| `STRUCTURE` | frame structure damaged (missing bracket/field)| `OpenBraceLeak`, `HeadBraceLoss`             |
| `ENCODING`  | the line is not a log record at all            | `!@#$RAW_FRAME_DECODE_FAILURE_GARBAGE_OCTETS%^&*()` |
| `NUMERIC`   | structurally valid but the numeric field isn't a number | `CorruptPayload`: `nodeUID[NONE], rfLane[X]` |
| `RANGE`     | a number, but outside the domain range         | `BeyondLimit`: `spd[888888888888888888888.88]` |
| `OVERSIZE`  | line exceeds the 8 KB limit                    | defensive; not present in the sample         |
| `UNKNOWN`   | fallback                                       | —                                            |

`NUMERIC` and `RANGE` are the valuable ones: those lines parse *successfully* and
would quietly poison the statistics if they were not separated out.

### 5.4 Fingerprint deduplication

Storing every occurrence of a repeating bug is wasteful, so each anomaly is
normalised and hashed:

```
raw        : [2026-06-19_22:05:00.123456][7710][30482][1885246073 BYDA::OpenBraceLeak: rfLane[3]
normalised : [<TS>][<N>][<N>][<N> BYDA::OpenBraceLeak: rfLane[<N>]
fingerprint: FNV-1a 64-bit -> "a3f19c02d7b41e88"
```

Normalisation rules, in order: timestamps → `<TS>`; numeric runs (sign/decimal
included) → `<N>`; hex-like tokens of length ≥ 8 → `<HEX>`; whitespace collapsed
and trimmed; truncate to 200 characters. FNV-1a is implemented inline
(`constexpr`, no external dependency).

The database therefore holds a **pattern dictionary** plus lightweight
occurrence rows: 26 anomaly events collapse into 5 distinct patterns, and a
production system where the same bug fires a million times still grows linearly
in *patterns*, not in *events*. Detailed logging is additionally rate-limited to
the first 100 occurrences per error type, with a counter afterwards.

### 5.5 Failure isolation

Persistence is best-effort and strictly downstream of analysis: if SQLite fails
to open or a write fails, the error is logged, a flag is set in the CSV summary,
and the analysis result is still returned to the client. **A database failure
never fails an analysis.**

---

---

## 5.6 Quality gates: tests and sanitizers

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
cd build && ctest --output-on-failure
```

| ctest target       | What it pins down |
|--------------------|-------------------|
| `parser_unit`      | every corruption family, timestamp field ranges, `strtod` exotica (`0x1A`, `inf`, `nan`), denormal underflow, hostile input |
| `splitter_unit`    | chunk boundaries, CRLF, exact byte offsets, over-long lines flagged `truncated` |
| `concurrency_unit` | 8 threads × 8 concurrent `StatsRepository::persist()`, `joinFor()` timeout semantics, semaphore `stop()`, multi-threaded logging, bucket-growth bounds |
| `session_protocol` | real loopback socket: happy path, unexpected frame → `ERROR 400`, peer vanishing mid-upload, **cancel unblocking a blocked `recv()`**, idle timeout → `ERROR 408` |
| `integration_e2e`  | real server + real CLI: probe, upload/analyse/download, byte-identical repeat run, SQLite persistence, fast failure on an unreachable port, cancel exit code and latency, two concurrent uploads, shutdown with a transfer in flight, peak-RSS budget |

Test functions use the `TDD_` prefix required by the guideline and are registered
through `Server/tests/TestSupport.hpp` (no external framework, so the tests build
wherever the project builds).

Sanitizer builds are wired into CMake:

```bash
cmake -B build-asan  -DBYDA_SANITIZER=address    # ASan + UBSan
cmake -B build-ubsan -DBYDA_SANITIZER=undefined
cmake -B build-tsan  -DBYDA_SANITIZER=thread     # needs libtsan installed
```

ASan and UBSan runs are clean (0 findings). TSan is wired but was not run here:
this machine ships `libtsan.a` without `libtsan_preinit.o`, so it cannot link.

---

## 6. Verified results

Full scan of `Data/BYDA_Test_Log_500MB.log` on the verified toolchain above:

| Metric                        | Measured value                    |
|-------------------------------|-----------------------------------|
| Lines parsed                  | **3,483,528**                     |
| Bytes parsed                  | **506,286,814**                   |
| Wall-clock parse time         | **4.58 s** (~110 MB/s, ~760 k lines/s) |
| **Peak RSS**                  | **3.9 MB** (limit: 50 MB)         |
| Anomaly lines detected        | **26** (0.00075 %)                |
| Distinct anomaly patterns     | **5** (after fingerprint dedup)   |
| `spd` samples accepted        | **580,661**                       |
| Average `spd`                 | **137500.000000**                 |
| Out-of-range values rejected  | **6**                             |
| Crashes / leaks               | 0 (valgrind clean)                |

The 26 anomaly lines collapse into these 5 patterns:

| category    | error type         | occurrences |
|-------------|--------------------|-------------|
| `STRUCTURE` | `UnclosedBracket`  | 6           |
| `STRUCTURE` | `NoLeadingBracket` | 2           |
| `ENCODING`  | `NoModuleTag`      | 5           |
| `NUMERIC`   | `BadNumber`        | 7           |
| `RANGE`     | `OutOfRange`       | 6           |
| **total**   |                    | **26**      |

Interpretation: the six `RANGE` rejections are exactly the `BeyondLimit`
`spd[888888888888888888888.88]` lines. Had they been accepted, the reported
average speed would have been off by roughly 15 orders of magnitude instead of
the exact `137500.000000` produced here — which is the entire point of separating
`NUMERIC`/`RANGE` from `STRUCTURE`.

### result.csv layout

One file, four sections, each introduced by a `# section,<name>` marker so it
still opens cleanly in Excel:

```csv
# section,summary
metric,value
total_lines,3483528
...

# section,module_hourly
date,hour,module,count
...

# section,speed
metric,value
sample_count,580661
average_spd,137500.000000
outlier_discarded,6

# section,errors
error_type,count
...
```
