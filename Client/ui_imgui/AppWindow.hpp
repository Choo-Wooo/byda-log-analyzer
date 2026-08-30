/**
 * @file AppWindow.hpp
 * @brief AppWindow.hpp - all Dear ImGui panel logic for the BYDA client.
 * C++17. The render loop only reads std::atomic values from TransferState;
 * it never blocks and never holds a mutex across frames.
 */
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "core/transfer/ConnectionTester.hpp"
#include "core/transfer/TransferClient.hpp"
#include "core/transfer/TransferState.hpp"

namespace byda {
namespace ui {

/// @brief Dear ImGui window that drives and visualises a transfer.
class AppWindow {
public:
    AppWindow();
    ~AppWindow() = default;
    AppWindow(const AppWindow&)            = delete;
    AppWindow& operator=(const AppWindow&) = delete;

    /**
     * @brief Draws one frame. `ownerHwnd` is the HWND used as parent for modal file dialogs.
     * Must be called between ImGui::NewFrame() and ImGui::Render().
     */
    void render(void* ownerHwnd);

    /// @brief True once the user pressed Quit inside the UI (see drawActionRow()).
    bool exitRequested() const noexcept { return _exitRequested; }

private:
    void drawConnectionRow();
    void drawFileRow(void* ownerHwnd);
    void drawActionRow();
    void drawProgress();
    void drawResultRow(void* ownerHwnd);
    void drawLogPanel();

    void startTransfer();
    void updateRateSample(std::uint64_t sentBytes, std::uint64_t elapsedMs);

    TransferClient   _client;
    ConnectionTester _tester;     // drives the "Connect" reachability button

    std::array<char, 128>  _host{};
    std::array<char, 1024> _filePath{};
    int                    _port = 9000;

    /// @brief Derived upload rate (bytes/sec), exponentially smoothed on the UI thread only.
    double        _rateBytesPerSec  = 0.0;
    std::uint64_t _lastSampleMs     = 0;
    std::uint64_t _lastSampleBytes  = 0;

    std::vector<std::string> _logLines;   // reused buffer, refilled from snapshotLog()
    std::string              _statusText;
    bool                     _statusIsError = false;
    bool                     _autoScroll    = true;
    bool                     _exitRequested = false;
};

} // namespace ui
} // namespace byda

#endif // BYDA_UI_APPWINDOW_HPP
