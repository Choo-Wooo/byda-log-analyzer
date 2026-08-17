// FileDialog.cpp - IFileOpenDialog / IFileSaveDialog wrappers.
// C++17, RAII only. Every COM pointer lives in Microsoft::WRL::ComPtr; the PWSTR returned by
// GetDisplayName() is owned by a dedicated RAII holder that calls CoTaskMemFree.
#ifdef _WIN32

#include "FileDialog.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <shobjidl.h>
#include <objbase.h>
#include <wrl/client.h>

#include <vector>

namespace byda {
namespace ui {
namespace {

using Microsoft::WRL::ComPtr;

// Owns a COM-task-allocated wide string; released with CoTaskMemFree only.
class CoTaskString {
public:
    CoTaskString() noexcept = default;
    ~CoTaskString() { reset(); }
    CoTaskString(const CoTaskString&)            = delete;
    CoTaskString& operator=(const CoTaskString&) = delete;

    PWSTR* put() noexcept { reset(); return &p_; }
    PCWSTR get() const noexcept { return p_; }
    bool valid() const noexcept { return p_ != nullptr; }

    void reset() noexcept {
        if (p_ != nullptr) {
            ::CoTaskMemFree(p_);
            p_ = nullptr;
        }
    }

private:
    PWSTR p_ = nullptr;
};

std::string toUtf8(PCWSTR w) {
    if (w == nullptr) return std::string();
    const int need = ::WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (need <= 1) return std::string();
    std::string out(static_cast<std::size_t>(need - 1), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w, -1, &out[0], need - 1, nullptr, nullptr);
    return out;
}

std::wstring toWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int need = ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(),
                                           static_cast<int>(s.size()), nullptr, 0);
    if (need <= 0) return std::wstring();
    std::wstring out(static_cast<std::size_t>(need), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()),
                          &out[0], need);
    return out;
}

// Pulls the file-system path out of the dialog result.
bool resultPath(const ComPtr<IFileDialog>& dlg, std::string& outPath) {
    ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(item.GetAddressOf())) || !item) return false;

    CoTaskString path;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, path.put())) || !path.valid()) {
        return false;
    }
    outPath = toUtf8(path.get());
    return !outPath.empty();
}

} // namespace

ComGuard::ComGuard() noexcept {
    const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    // RPC_E_CHANGED_MODE means COM is already up in another mode: usable, but we must not
    // call CoUninitialize() for an initialization we did not perform.
    ok_ = SUCCEEDED(hr);
}

ComGuard::~ComGuard() {
    if (ok_) ::CoUninitialize();
}

bool openFileDialog(void* ownerHwnd, std::string& outPath) {
    ComPtr<IFileOpenDialog> dlg;
    HRESULT hr = ::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(dlg.GetAddressOf()));
    if (FAILED(hr) || !dlg) return false;

    static const COMDLG_FILTERSPEC kFilters[] = {
        { L"Log files (*.log;*.txt)", L"*.log;*.txt" },
        { L"All files (*.*)",         L"*.*" },
    };
    dlg->SetFileTypes(static_cast<UINT>(sizeof(kFilters) / sizeof(kFilters[0])), kFilters);
    dlg->SetTitle(L"Select log file to upload");

    DWORD opts = 0;
    if (SUCCEEDED(dlg->GetOptions(&opts))) {
        dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    }

    hr = dlg->Show(static_cast<HWND>(ownerHwnd));
    if (FAILED(hr)) return false; // includes HRESULT_FROM_WIN32(ERROR_CANCELLED)

    ComPtr<IFileDialog> base;
    if (FAILED(dlg.As(&base)) || !base) return false;
    return resultPath(base, outPath);
}

bool saveFileDialog(void* ownerHwnd, const std::string& defaultName, std::string& outPath) {
    ComPtr<IFileSaveDialog> dlg;
    HRESULT hr = ::CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(dlg.GetAddressOf()));
    if (FAILED(hr) || !dlg) return false;

    static const COMDLG_FILTERSPEC kFilters[] = {
        { L"CSV files (*.csv)", L"*.csv" },
        { L"All files (*.*)",   L"*.*" },
    };
    dlg->SetFileTypes(static_cast<UINT>(sizeof(kFilters) / sizeof(kFilters[0])), kFilters);
    dlg->SetDefaultExtension(L"csv");
    dlg->SetTitle(L"Save analysis result");

    const std::wstring wname = toWide(defaultName.empty() ? std::string("result.csv") : defaultName);
    if (!wname.empty()) dlg->SetFileName(wname.c_str());

    DWORD opts = 0;
    if (SUCCEEDED(dlg->GetOptions(&opts))) {
        dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_OVERWRITEPROMPT);
    }

    hr = dlg->Show(static_cast<HWND>(ownerHwnd));
    if (FAILED(hr)) return false;

    ComPtr<IFileDialog> base;
    if (FAILED(dlg.As(&base)) || !base) return false;
    return resultPath(base, outPath);
}

} // namespace ui
} // namespace byda

#endif // _WIN32
