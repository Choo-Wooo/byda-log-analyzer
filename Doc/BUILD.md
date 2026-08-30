# BUILD.md — Build Instructions

BYDA large-log analysis system (C++17). One CMake project; pick the section for
what you want to produce.

| Target | Platform | What it is |
|---|---|---|
| `byda_server` | Linux | TCP server: parses the uploaded log, returns a CSV report, persists aggregates to SQLite |
| `byda_client_cli` | Linux / Windows | Headless client |
| `byda_client_gui` | Windows | Dear ImGui + Win32 + Direct3D 11 front-end |

The server is Linux-only (POSIX sockets, `epoll`); the GUI is Windows-only. The
client core and the CLI are portable and build on both.

---

## 1. Requirements

| Component | Verified on | Minimum |
|---|---|---|
| Linux | Ubuntu 20.04 (WSL2 on Windows 11) | GCC 9 / Clang 10 |
| CMake | 3.16.3 | 3.16 |
| SQLite | libsqlite3-dev 3.31.1 | 3.22 |
| Windows toolchain | Visual Studio 2022 (v143, x64) | Visual Studio 2019 (v142, x64) |
| Docker | Engine 26.1.3 + Compose v2 | Engine 20.10 + Compose v2 |

C++20 is deliberately not required: the code ships hand-written replacements for
`std::jthread` and `std::counting_semaphore` so it builds on GCC 9.4.

---

## 2. Server (Linux / WSL)

Install the toolchain:

```bash
sudo apt-get update && sudo apt-get install -y build-essential cmake libsqlite3-dev python3
```

Build from the repository root:

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
```

```bash
cmake --build build -j"$(nproc)"
```

This produces the server, the portable CLI client and the test executables:

```
build/byda_server            build/byda_client_cli
build/byda_parser_test       build/byda_splitter_test
build/byda_concurrency_test  build/byda_session_test
build/byda_analyze           build/byda_dbtest
```

Server only:

```bash
cmake --build build --target byda_server -j"$(nproc)"
```

The build is warning-free with `-Wall -Wextra -Wpedantic`.

---

## 3. Client

### 3.1 Windows (GUI + CLI)

Requires Visual Studio with the **Desktop development with C++** workload, and
`git` on `PATH` — Dear ImGui is downloaded at configure time by `FetchContent`
(tag `v1.90.4`), so the first configure needs network access.

Open *Developer PowerShell for VS* (a plain PowerShell window has no `cmake` on
`PATH`) and run, from the repository root:

```powershell
cmake -B build-win -G "Visual Studio 17 2022" -A x64
```

```powershell
cmake --build build-win --config Release
```

Use `-G "Visual Studio 16 2019"` if the installed Visual Studio is 2019.

Produces:

```
build-win\Release\byda_client_cli.exe
build-win\Client\ui_imgui\Release\byda_client.exe     (target byda_client_gui)
```

The GUI target is named `byda_client_gui`, but its `OUTPUT_NAME` is set to
`byda_client`, so the file on disk is `byda_client.exe`.

`byda_server` is a Linux target and is skipped on Windows by design.

The GUI as a standalone project:

```powershell
cmake -S Client\ui_imgui -B build-gui -G "Visual Studio 17 2022" -A x64
```

```powershell
cmake --build build-gui --config Release
```

It links the static MSVC runtime by default (`BYDA_STATIC_CRT=ON`), so the
executable runs without the VC++ redistributable.

### 3.2 Linux (CLI)

`byda_client_cli` is produced by the §2 build — no separate step. The GUI is
skipped automatically on non-Windows hosts.

---

## 4. Docker

Two two-stage images built on `ubuntu:20.04`, pinned so the container toolchain
matches the verified one. The runtime stages contain no compiler and run as a
non-root user; the 500 MB `Data/` directory never enters a layer (excluded by
`.dockerignore`).

### 4.1 Build

Server only:

```bash
docker compose build byda-server
```

Server and client — the client service sits behind the `test` profile:

```bash
docker compose --profile test build
```

Without Compose. The build context is the **repository root**, not the directory
holding the Dockerfile:

```bash
docker build -f Server/docker/Dockerfile -t byda-server:latest .
```

```bash
docker build -f Client/docker/Dockerfile -t byda-client:latest .
```

The first build pulls the base image, installs the toolchain and compiles from
source: expect 3–6 minutes per image.

### 4.2 Run

Start the server, published on host port 9000:

```bash
docker compose up --build -d
```

The image declares a `HEALTHCHECK` with a 30 s interval, so the container reports
`health: starting` for about half a minute before it turns `healthy`:

```bash
docker compose ps
```

Run the headless client against it. `Data/` is bind-mounted read-only and the
report is written back to the host as `./out/result.csv`. The client waits for
the server to be healthy before it starts:

```bash
docker compose --profile test run --rm byda-client
```

Logs, and teardown including the SQLite volume:

```bash
docker compose logs -f byda-server
```

```bash
docker compose --profile test down -v
```

WSL2 forwards `localhost`, so the Windows GUI reaches a containerised server at
`127.0.0.1:9000` with no extra configuration.

---

## 5. CMake options

| Option | Default | Meaning |
|---|---|---|
| `CMAKE_BUILD_TYPE` | `Release` | `Debug` / `Release` / `RelWithDebInfo` |
| `BYDA_BUILD_TESTS` | `ON` | Build the test executables and register them with CTest |
| `BYDA_BUILD_GUI` | `ON` | Build the ImGui client (ignored on non-Windows) |
| `BYDA_SANITIZER` | `none` | `address` (ASan+UBSan) / `undefined` / `thread` / `none` |
| `BYDA_STATIC_CRT` | `ON` | GUI only: link the static MSVC runtime (`/MT`) |

Release build without tests:

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DBYDA_BUILD_TESTS=OFF
```

Clean rebuild:

```bash
rm -rf build && cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j"$(nproc)"
```
