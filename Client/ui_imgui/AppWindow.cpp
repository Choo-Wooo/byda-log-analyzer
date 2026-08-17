// AppWindow.cpp - Dear ImGui panels for the BYDA log analyzer client.
//
// Threading contract: this file runs exclusively on the UI thread. It only calls
//   * atomic loads on TransferState
//   * TransferState::snapshotLog() / lastError()  (short, self-contained locks)
//   * TransferClient::start() / cancel()          (both non-blocking)
// so a 500 MB transfer can never freeze the message pump.
#include "AppWindow.hpp"

#include "imgui.h"

#include <cfloat>
#include <cstdio>
#include <cstring>

#ifdef _WIN32
#include "FileDialog.hpp"
#endif

namespace byda {
namespace ui {
namespace {

// ---- small formatting helpers (no std::format: C++20 is forbidden) ----

void copyToBuffer(const std::string& src, char* dst, std::size_t cap) {
    if (cap == 0) return;
    const std::size_t n = (src.size() < cap - 1) ? src.size() : cap - 1;
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

std::string formatBytes(std::uint64_t bytes) {
    const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
    std::array<char, 64> buf{};
    if (mb >= 1024.0) {
        std::snprintf(buf.data(), buf.size(), "%.2f GB", mb / 1024.0);
    } else if (mb >= 1.0) {
        std::snprintf(buf.data(), buf.size(), "%.1f MB", mb);
    } else {
        std::snprintf(buf.data(), buf.size(), "%.1f KB", static_cast<double>(bytes) / 1024.0);
    }
    return std::string(buf.data());
}

std::string formatDuration(std::uint64_t ms) {
    const std::uint64_t totalSec = ms / 1000u;
    const std::uint64_t h = totalSec / 3600u;
    const std::uint64_t m = (totalSec % 3600u) / 60u;
    const std::uint64_t s = totalSec % 60u;
    std::array<char, 32> buf{};
    if (h > 0) {
        std::snprintf(buf.data(), buf.size(), "%llu:%02llu:%02llu",
                      static_cast<unsigned long long>(h),
                      static_cast<unsigned long long>(m),
                      static_cast<unsigned long long>(s));
    } else {
        std::snprintf(buf.data(), buf.size(), "%02llu:%02llu",
                      static_cast<unsigned long long>(m),
                      static_cast<unsigned long long>(s));
    }
    return std::string(buf.data());
}

float fraction(std::uint64_t done, std::uint64_t total) {
    if (total == 0) return 0.0f;
    const double f = static_cast<double>(done) / static_cast<double>(total);
    if (f < 0.0) return 0.0f;
    if (f > 1.0) return 1.0f;
    return static_cast<float>(f);
}

ImVec4 phaseColor(Phase p) {
    switch (p) {
        case Phase::Done:      return ImVec4(0.35f, 0.85f, 0.40f, 1.0f);
        case Phase::Failed:    return ImVec4(0.95f, 0.35f, 0.35f, 1.0f);
        case Phase::Cancelled: return ImVec4(0.95f, 0.75f, 0.30f, 1.0f);
        case Phase::Idle:      return ImVec4(0.70f, 0.70f, 0.70f, 1.0f);
        default:               return ImVec4(0.40f, 0.75f, 1.00f, 1.0f);
    }
}

} // namespace

AppWindow::AppWindow() {
    copyToBuffer("127.0.0.1", host_.data(), host_.size());
    filePath_[0] = '\0';
    logLines_.reserve(512);
    statusText_ = "Ready.";
}

// ---------------------------------------------------------------------------

void AppWindow::render(void* ownerHwnd) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoBringToFrontOnFocus |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("BYDA Log Analyzer Client", nullptr, flags)) {
        ImGui::TextUnformatted("BYDA Log Analyzer Client");
        ImGui::Separator();

        drawConnectionRow();
        drawFileRow(ownerHwnd);
        ImGui::Separator();
        drawActionRow();
        ImGui::Separator();
        drawProgress();
        ImGui::Separator();
        drawResultRow(ownerHwnd);
        ImGui::Separator();
        drawLogPanel();
    }
    ImGui::End();
}

// ---------------------------------------------------------------------------

void AppWindow::drawConnectionRow() {
    const Phase p = client_.state().phase.load(std::memory_order_relaxed);
    const bool busy = client_.running();

    ImGui::BeginDisabled(busy);
    ImGui::SetNextItemWidth(220.0f);
    ImGui::InputText("Server", host_.data(), host_.size());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120.0f);
    if (ImGui::InputInt("Port", &port_)) {
        if (port_ < 1)     port_ = 1;
        if (port_ > 65535) port_ = 65535;
    }
    ImGui::SameLine();
    // Reachability probe: a bare TCP connect on a worker thread. The UI thread only
    // reads an atomic, so clicking this can never freeze the window.
    if (ImGui::Button("Connect", ImVec2(90.0f, 0.0f))) {
        if (host_[0] == '\0') {
            statusText_    = "Enter a server address first.";
            statusIsError_ = true;
        } else {
            tester_.start(std::string(host_.data()), static_cast<std::uint16_t>(port_), 3000);
        }
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::TextColored(phaseColor(p), "  [ %s ]", toString(p));

    // --- probe result line -------------------------------------------------
    const ConnectionTester::Status ts = tester_.status();
    if (ts != ConnectionTester::Status::Idle) {
        ImVec4 color(0.75f, 0.75f, 0.78f, 1.0f);
        const char* icon = "...";
        if (ts == ConnectionTester::Status::Ok) {
            color = ImVec4(0.35f, 0.85f, 0.45f, 1.0f);
            icon  = "OK";
        } else if (ts == ConnectionTester::Status::Failed) {
            color = ImVec4(0.95f, 0.40f, 0.40f, 1.0f);
            icon  = "FAIL";
        }
        const std::string msg = tester_.message();
        ImGui::TextColored(color, "  %-4s %s", icon, msg.c_str());
    }
}

void AppWindow::drawFileRow(void* ownerHwnd) {
    const bool busy = client_.running();

    ImGui::BeginDisabled(busy);
    ImGui::SetNextItemWidth(-160.0f);
    ImGui::InputText("##logfile", filePath_.data(), filePath_.size());
    ImGui::SameLine();
    if (ImGui::Button("Browse...", ImVec2(140.0f, 0.0f))) {
#ifdef _WIN32
        std::string picked;
        if (openFileDialog(ownerHwnd, picked)) {
            copyToBuffer(picked, filePath_.data(), filePath_.size());
            statusText_    = "Selected: " + picked;
            statusIsError_ = false;
        }
#else
        (void)ownerHwnd;
#endif
    }
    ImGui::EndDisabled();
    ImGui::TextDisabled("Log file (the ~500 MB capture is streamed in 64 KB chunks).");
}

void AppWindow::drawActionRow() {
    const bool busy      = client_.running();
    const bool canUpload = !busy && filePath_[0] != '\0' && host_[0] != '\0';

    ImGui::BeginDisabled(!canUpload);
    if (ImGui::Button("Upload & Analyze", ImVec2(180.0f, 0.0f))) {
        startTransfer();
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::BeginDisabled(!busy);
    if (ImGui::Button("Cancel", ImVec2(120.0f, 0.0f))) {
        client_.cancel();
        statusText_    = "Cancel requested.";
        statusIsError_ = false;
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::Checkbox("Auto-scroll log", &autoScroll_);

    if (!statusText_.empty()) {
        if (statusIsError_) {
            ImGui::TextColored(ImVec4(0.95f, 0.35f, 0.35f, 1.0f), "%s", statusText_.c_str());
        } else {
            ImGui::TextWrapped("%s", statusText_.c_str());
        }
    }
}

void AppWindow::drawProgress() {
    const TransferState& st = client_.state();

    const Phase         phase     = st.phase.load(std::memory_order_relaxed);
    const std::uint64_t sent      = st.bytesSent.load(std::memory_order_relaxed);
    const std::uint64_t total     = st.bytesTotal.load(std::memory_order_relaxed);
    const std::uint64_t csvGot    = st.csvReceived.load(std::memory_order_relaxed);
    const std::uint64_t csvTotal  = st.csvTotal.load(std::memory_order_relaxed);
    const std::uint64_t lines     = st.serverLines.load(std::memory_order_relaxed);
    const std::uint64_t anomalies = st.serverAnomalies.load(std::memory_order_relaxed);
    const std::uint64_t elapsedMs = st.elapsedMs.load(std::memory_order_relaxed);

    updateRateSample(sent, elapsedMs);

    // ---- upload ----
    const float upFrac = fraction(sent, total);
    std::array<char, 128> overlay{};
    std::snprintf(overlay.data(), overlay.size(), "%.1f%%  %s / %s",
                  upFrac * 100.0f, formatBytes(sent).c_str(), formatBytes(total).c_str());
    ImGui::TextUnformatted("Upload");
    ImGui::SameLine(110.0f);
    ImGui::ProgressBar(upFrac, ImVec2(-FLT_MIN, 0.0f), overlay.data());

    std::uint64_t etaMs = 0;
    if (rateBytesPerSec_ > 1.0 && total > sent) {
        etaMs = static_cast<std::uint64_t>((static_cast<double>(total - sent) / rateBytesPerSec_) * 1000.0);
    }
    ImGui::Indent(110.0f);
    ImGui::TextDisabled("speed %.1f MB/s    elapsed %s    ETA %s",
                        rateBytesPerSec_ / (1024.0 * 1024.0),
                        formatDuration(elapsedMs).c_str(),
                        (etaMs > 0 ? formatDuration(etaMs).c_str() : "--:--"));
    ImGui::Unindent(110.0f);

    // ---- analyze (server side has no byte counter: show an indeterminate style bar) ----
    float analyzeFrac = 0.0f;
    if (phase == Phase::Analyzing) {
        // 0.5 Hz sweep so the user can see the server is still working.
        const double t = static_cast<double>(elapsedMs % 2000u) / 2000.0;
        analyzeFrac = static_cast<float>(t);
    } else if (phase == Phase::Downloading || phase == Phase::Done) {
        analyzeFrac = 1.0f;
    }
    std::array<char, 160> analyzeText{};
    std::snprintf(analyzeText.data(), analyzeText.size(),
                  "server: %llu lines / %llu corrupted",
                  static_cast<unsigned long long>(lines),
                  static_cast<unsigned long long>(anomalies));
    ImGui::TextUnformatted("Analyze");
    ImGui::SameLine(110.0f);
    ImGui::ProgressBar(analyzeFrac, ImVec2(-FLT_MIN, 0.0f), analyzeText.data());

    // ---- download ----
    const float dlFrac = (phase == Phase::Done && csvTotal == 0) ? 1.0f : fraction(csvGot, csvTotal);
    std::array<char, 128> dlText{};
    if (csvTotal == 0 && phase != Phase::Done) {
        std::snprintf(dlText.data(), dlText.size(), "idle");
    } else {
        std::snprintf(dlText.data(), dlText.size(), "%.1f%%  %s / %s",
                      dlFrac * 100.0f, formatBytes(csvGot).c_str(), formatBytes(csvTotal).c_str());
    }
    ImGui::TextUnformatted("Download");
    ImGui::SameLine(110.0f);
    ImGui::ProgressBar(dlFrac, ImVec2(-FLT_MIN, 0.0f), dlText.data());

    const std::string err = st.lastError();
    if (!err.empty()) {
        ImGui::TextColored(ImVec4(0.95f, 0.35f, 0.35f, 1.0f), "Last error: %s", err.c_str());
    }
}

void AppWindow::drawResultRow(void* ownerHwnd) {
    const Phase p    = client_.state().phase.load(std::memory_order_relaxed);
    const bool  done = (p == Phase::Done);

    ImGui::BeginDisabled(!done);
    if (ImGui::Button("Save result.csv", ImVec2(180.0f, 0.0f))) {
#ifdef _WIN32
        std::string target;
        if (saveFileDialog(ownerHwnd, "result.csv", target)) {
            // The CSV is a few hundred KB at most, so this write is effectively instant.
            if (client_.saveResultTo(target)) {
                statusText_    = "Saved: " + target;
                statusIsError_ = false;
            } else {
                statusText_    = "Failed to write: " + target;
                statusIsError_ = true;
            }
        }
#else
        (void)ownerHwnd;
#endif
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    if (done) {
        ImGui::TextColored(phaseColor(Phase::Done), "result.csv ready (%s in memory)",
                           formatBytes(static_cast<std::uint64_t>(client_.resultCsv().size())).c_str());
    } else {
        ImGui::TextDisabled("Enabled once the server returns result.csv.");
    }
}

void AppWindow::drawLogPanel() {
    ImGui::TextUnformatted("Log");
    if (ImGui::BeginChild("##logpanel", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Border,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
        // Short-lived copy: the state mutex is released before we draw anything.
        logLines_ = client_.state().snapshotLog();

        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(logLines_.size()));
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                ImGui::TextUnformatted(logLines_[static_cast<std::size_t>(i)].c_str());
            }
        }

        if (autoScroll_ && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f) {
            ImGui::SetScrollHereY(1.0f);
        }
    }
    ImGui::EndChild();
}

// ---------------------------------------------------------------------------

void AppWindow::startTransfer() {
    TransferConfig cfg;
    cfg.host     = std::string(host_.data());
    cfg.port     = static_cast<std::uint16_t>(port_);
    cfg.filePath = std::string(filePath_.data());

    rateBytesPerSec_ = 0.0;
    lastSampleMs_    = 0;
    lastSampleBytes_ = 0;

    if (client_.start(cfg)) {
        statusText_    = "Transfer started.";
        statusIsError_ = false;
    } else {
        statusText_    = "A transfer is already running.";
        statusIsError_ = true;
    }
}

void AppWindow::updateRateSample(std::uint64_t sentBytes, std::uint64_t elapsedMs) {
    if (elapsedMs < lastSampleMs_ || sentBytes < lastSampleBytes_) {
        // A fresh transfer just started: reset the estimator.
        lastSampleMs_    = elapsedMs;
        lastSampleBytes_ = sentBytes;
        rateBytesPerSec_ = 0.0;
        return;
    }
    const std::uint64_t dMs = elapsedMs - lastSampleMs_;
    if (dMs < 250u) return; // sample at ~4 Hz, independent of the 60 fps render rate

    const double instant = static_cast<double>(sentBytes - lastSampleBytes_) * 1000.0 /
                           static_cast<double>(dMs);
    rateBytesPerSec_ = (rateBytesPerSec_ <= 0.0) ? instant
                                                 : (rateBytesPerSec_ * 0.7 + instant * 0.3);
    lastSampleMs_    = elapsedMs;
    lastSampleBytes_ = sentBytes;
}

} // namespace ui
} // namespace byda
