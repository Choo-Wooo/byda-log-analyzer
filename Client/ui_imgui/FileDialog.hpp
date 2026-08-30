/**
 * @file FileDialog.hpp
 * @brief FileDialog.hpp - RAII wrappers around the Win32 COM common item dialogs.
 * C++17, RAII only: no manual heap management. COM interfaces held by Microsoft::WRL::ComPtr.
 */
#pragma once
#ifdef _WIN32

#include <string>

namespace byda {
namespace ui {

/// @brief RAII guard for CoInitializeEx / CoUninitialize on the calling thread.
class ComGuard {
public:
    ComGuard() noexcept;
    ~ComGuard();
    ComGuard(const ComGuard&)            = delete;
    ComGuard& operator=(const ComGuard&) = delete;
    bool ok() const noexcept { return _ok; }

private:
    bool _ok = false;
};

/**
 * @brief Shows IFileOpenDialog. Returns true and fills outPath (UTF-8) on success.
 * Returns false when the user cancels or on any error.
 */
bool openFileDialog(void* ownerHwnd, std::string& outPath);

/// @brief Shows IFileSaveDialog with a .csv filter. defaultName is UTF-8.
bool saveFileDialog(void* ownerHwnd, const std::string& defaultName, std::string& outPath);

} // namespace ui
} // namespace byda

#endif // _WIN32
#endif // BYDA_UI_FILEDIALOG_HPP
