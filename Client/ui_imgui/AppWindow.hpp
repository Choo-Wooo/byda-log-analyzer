// AppWindow.hpp - all Dear ImGui panel logic for the BYDA client.
// C++17. The render loop only reads std::atomic values from TransferState;
// it never blocks and never holds a mutex across frames.
#ifndef BYDA_UI_APPWINDOW_HPP
#define BYDA_UI_APPWINDOW_HPP

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "core/transfer/ConnectionTester.hpp"
#include "core/transfer/TransferClient.hpp"
#include "core/transfer/TransferState.hpp"

namespace byda {
namespace ui {

class AppWindow {
public:
    AppWindow();
    ~AppWindow() = default;
    AppWindow(const AppWindow&)            = delete;
    AppWindow& operator=(const AppWindow&) = delete;

    // Draws one frame. `ownerHwnd` is the HWND used as parent for modal file dialogs.
    // Must be called between ImGui::NewFrame() and ImGui::Render().
    void render(void* ownerHwnd);

    // True once the user asked the application to close from inside the UI.
    bool exitRequested() const noexcept { return exitRequested_; }

private:
    void drawConnectionRow();
    void drawFileRow(void* ownerHwnd);
    void drawActionRow();
    void drawProgress();
    void drawResultRow(void* ownerHwnd);
    void drawLogPanel();

    void startTransfer();
    void updateRateSample(std::uint64_t sentBytes, std::uint64_t elapsedMs);

    TransferClient   client_;
    ConnectionTester tester_;     // drives the "Connect" reachability button

    std::array<char, 128>  host_{};
    std::array<char, 1024> filePath_{};
    int                    port_ = 9000;

    // Derived upload rate (bytes/sec), exponentially smoothed on the UI thread only.
    double        rateBytesPerSec_  = 0.0;
    std::uint64_t lastSampleMs_     = 0;
    std::uint64_t lastSampleBytes_  = 0;

    std::vector<std::string> logLines_;   // reused buffer, refilled from snapshotLog()
    std::string              statusText_;
    bool                     statusIsError_ = false;
    bool                     autoScroll_    = true;
    bool                     exitRequested_ = false;
};

} // namespace ui
} // namespace byda

#endif // BYDA_UI_APPWINDOW_HPP
