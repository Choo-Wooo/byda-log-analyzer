# BYDA Client GUI (Windows / Dear ImGui + Direct3D 11)

`byda_client_gui` is the Windows front-end of the log analyzer. It picks a log file,
streams it to the Linux server through `byda::TransferClient` (worker thread), shows a
live progress bar, and saves the returned `result.csv`.

## Layout

| File | Purpose |
|------|---------|
| `main.cpp` | Win32 window, D3D11 device/swap chain, ImGui main loop (all RAII / `ComPtr`) |
| `AppWindow.hpp/.cpp` | Every UI panel: server/port, file picker, progress, log, save button |
| `FileDialog.hpp/.cpp` | `IFileOpenDialog` / `IFileSaveDialog` wrappers + `ComGuard` |
| `CMakeLists.txt` | Fetches Dear ImGui and builds the executable (`byda_client.exe`) |

## Dear ImGui

Dear ImGui is **not vendored**. CMake `FetchContent` clones
`https://github.com/ocornut/imgui.git` at tag **v1.90.4** during configure and compiles
`imgui.cpp`, `imgui_draw.cpp`, `imgui_tables.cpp`, `imgui_widgets.cpp` plus the backends
`backends/imgui_impl_win32.cpp` and `backends/imgui_impl_dx11.cpp` into the static
library `byda_imgui`. A working `git` in `PATH` and network access are required for the
first configure; afterwards the clone is cached under `_deps/` in the build tree.

Offline alternative: pre-place the sources and point CMake at them, e.g.
`cmake -S . -B build -DFETCHCONTENT_SOURCE_DIR_IMGUI=C:/src/imgui`.

## Build (MSVC 2019 or 2022, x64)

```powershell
cd "Coding Test"
cmake -S Client/ui_imgui -B build-gui -G "Visual Studio 16 2019" -A x64
:: or: -G "Visual Studio 17 2022"
cmake --build build-gui --config Release
.\build-gui\Release\byda_client.exe
```

When configured standalone, the `Client/core` `.cpp` files are globbed and compiled into
the executable. When this directory is added with `add_subdirectory()` from the top-level
project and a `byda_client_core` target exists, that library is linked instead.

Notes:
* C++17 (`/std:c++17`), `/W4 /permissive-`, static CRT (`/MT`) by default so the exe ships
  without a redistributable. Disable with `-DBYDA_STATIC_CRT=OFF`.
* Linked system libraries: `d3d11 dxgi d3dcompiler dwmapi gdi32 ole32 oleaut32 uuid shell32 ws2_32`.
* On non-Windows platforms the target is skipped by CMake and `main.cpp` degrades to a stub.

## UI behaviour

* **Browse...** opens `IFileOpenDialog`; the path is stored as UTF-8.
* **Upload & Analyze** calls `TransferClient::start()`, which returns immediately after
  spawning the worker thread.
* The render loop only performs relaxed atomic loads on `TransferState` plus one
  `snapshotLog()` copy per frame, so the message pump is never blocked; a 500 MB upload
  keeps the window fully responsive at vsync (~60 fps).
* Upload speed is smoothed on the UI thread from `bytesSent` / `elapsedMs` samples taken
  at ~4 Hz; the ETA is derived from that rate.
* **Cancel** calls `TransferClient::cancel()` (non-blocking).
* **Save result.csv** is enabled only while `phase == Phase::Done` and writes the cached
  CSV through `TransferClient::saveResultTo()`.

## Memory rules

No `new`, `delete`, `malloc`, `free`, `calloc` or `realloc` appears in this directory.
DX11/COM objects use `Microsoft::WRL::ComPtr`, the ImGui context/backends, the window
class, the window handle and COM initialisation each have a dedicated RAII scope, and the
`PWSTR` returned by `IShellItem::GetDisplayName` is released by a `CoTaskMemFree` holder.
