// main.cpp - Win32 window + Direct3D 11 device + Dear ImGui main loop.
//
// Rules honoured here:
//   * C++17 only, no C++20 features.
//   * No manual heap management anywhere: RAII scopes, ComPtr and STL containers only.
//   * Every COM and DX11 object is owned by Microsoft::WRL::ComPtr.
//   * The ImGui context and the ImGui backends are owned by RAII scopes.
//   * The loop never blocks: it pumps messages, reads atomics and presents at vsync.
#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

#include "AppWindow.hpp"
#include "FileDialog.hpp"

// Forward declaration from imgui_impl_win32.cpp.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg,
                                                             WPARAM wParam, LPARAM lParam);

namespace {

using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------------------
// Direct3D 11 device + swap chain, fully ComPtr owned.
// ---------------------------------------------------------------------------
class DxContext {
public:
    DxContext() = default;
    ~DxContext() { reset(); }
    DxContext(const DxContext&)            = delete;
    DxContext& operator=(const DxContext&) = delete;

    bool create(HWND hwnd) {
        DXGI_SWAP_CHAIN_DESC sd{};
        sd.BufferCount                        = 2;
        sd.BufferDesc.Width                   = 0;
        sd.BufferDesc.Height                  = 0;
        sd.BufferDesc.Format                  = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.BufferDesc.RefreshRate.Numerator   = 60;
        sd.BufferDesc.RefreshRate.Denominator = 1;
        sd.Flags                              = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
        sd.BufferUsage                        = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.OutputWindow                       = hwnd;
        sd.SampleDesc.Count                   = 1;
        sd.SampleDesc.Quality                 = 0;
        sd.Windowed                           = TRUE;
        sd.SwapEffect                         = DXGI_SWAP_EFFECT_DISCARD;

        const D3D_FEATURE_LEVEL levels[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
        D3D_FEATURE_LEVEL       obtained  = D3D_FEATURE_LEVEL_11_0;
        const UINT              flags     = 0; // add D3D11_CREATE_DEVICE_DEBUG for debugging

        HRESULT hr = ::D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, 2, D3D11_SDK_VERSION,
            &sd, swapChain_.GetAddressOf(), device_.GetAddressOf(), &obtained,
            context_.GetAddressOf());

        if (hr == DXGI_ERROR_UNSUPPORTED) {
            // No hardware device (e.g. a bare VM): fall back to the WARP renderer.
            hr = ::D3D11CreateDeviceAndSwapChain(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels, 2, D3D11_SDK_VERSION,
                &sd, swapChain_.GetAddressOf(), device_.GetAddressOf(), &obtained,
                context_.GetAddressOf());
        }
        if (FAILED(hr)) return false;

        createRenderTarget();
        return rtv_ != nullptr;
    }

    void createRenderTarget() {
        if (!swapChain_ || !device_) return;
        ComPtr<ID3D11Texture2D> backBuffer;
        if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(backBuffer.GetAddressOf())))) return;
        if (!backBuffer) return;
        device_->CreateRenderTargetView(backBuffer.Get(), nullptr, rtv_.ReleaseAndGetAddressOf());
    }

    void releaseRenderTarget() { rtv_.Reset(); }

    void resize(UINT width, UINT height) {
        if (!swapChain_ || width == 0 || height == 0) return;
        releaseRenderTarget();
        swapChain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
        createRenderTarget();
    }

    void reset() {
        rtv_.Reset();
        swapChain_.Reset();
        context_.Reset();
        device_.Reset();
    }

    bool valid() const noexcept { return device_ && context_ && swapChain_ && rtv_; }

    ID3D11Device*        device()    const noexcept { return device_.Get(); }
    ID3D11DeviceContext* context()   const noexcept { return context_.Get(); }
    IDXGISwapChain*      swapChain() const noexcept { return swapChain_.Get(); }

    void bindAndClear(const float clearColor[4]) {
        if (!context_ || !rtv_) return;
        ID3D11RenderTargetView* target = rtv_.Get();
        context_->OMSetRenderTargets(1, &target, nullptr);
        context_->ClearRenderTargetView(target, clearColor);
    }

private:
    ComPtr<ID3D11Device>           device_;
    ComPtr<ID3D11DeviceContext>    context_;
    ComPtr<IDXGISwapChain>         swapChain_;
    ComPtr<ID3D11RenderTargetView> rtv_;
};

// Non-owning observer used by the window procedure. The object itself lives on
// the stack of wWinMain, so there is no allocation and no ownership here.
DxContext* g_dx          = nullptr;
UINT       g_resizeWidth  = 0;
UINT       g_resizeHeight = 0;

LRESULT WINAPI wndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return 1;

    switch (msg) {
        case WM_SIZE:
            if (wParam != SIZE_MINIMIZED) {
                g_resizeWidth  = static_cast<UINT>(LOWORD(lParam));
                g_resizeHeight = static_cast<UINT>(HIWORD(lParam));
            }
            return 0;
        case WM_SYSCOMMAND:
            if ((wParam & 0xFFF0) == SC_KEYMENU) return 0; // disable ALT application menu
            break;
        case WM_DESTROY:
            ::PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return ::DefWindowProcW(hWnd, msg, wParam, lParam);
}

// ---------------------------------------------------------------------------
// RAII: window class registration
// ---------------------------------------------------------------------------
class WindowClass {
public:
    explicit WindowClass(HINSTANCE hInstance) : hInstance_(hInstance) {
        WNDCLASSEXW wc{};
        wc.cbSize        = sizeof(wc);
        wc.style         = CS_CLASSDC;
        wc.lpfnWndProc   = wndProc;
        wc.hInstance     = hInstance_;
        wc.hCursor       = ::LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kName;
        atom_ = ::RegisterClassExW(&wc);
    }
    ~WindowClass() {
        if (atom_ != 0) ::UnregisterClassW(kName, hInstance_);
    }
    WindowClass(const WindowClass&)            = delete;
    WindowClass& operator=(const WindowClass&) = delete;

    bool ok() const noexcept { return atom_ != 0; }
    static const wchar_t* name() noexcept { return kName; }

private:
    static constexpr const wchar_t* kName = L"BydaClientWindowClass";
    HINSTANCE hInstance_ = nullptr;
    ATOM      atom_      = 0;
};

// ---------------------------------------------------------------------------
// RAII: the top level window handle
// ---------------------------------------------------------------------------
class WindowHandle {
public:
    WindowHandle(HINSTANCE hInstance, const wchar_t* className, const wchar_t* title,
                 int width, int height) {
        hwnd_ = ::CreateWindowExW(0, className, title, WS_OVERLAPPEDWINDOW,
                                  CW_USEDEFAULT, CW_USEDEFAULT, width, height,
                                  nullptr, nullptr, hInstance, nullptr);
    }
    ~WindowHandle() {
        if (hwnd_ != nullptr) ::DestroyWindow(hwnd_);
    }
    WindowHandle(const WindowHandle&)            = delete;
    WindowHandle& operator=(const WindowHandle&) = delete;

    HWND get() const noexcept { return hwnd_; }
    bool ok()  const noexcept { return hwnd_ != nullptr; }

private:
    HWND hwnd_ = nullptr;
};

// ---------------------------------------------------------------------------
// RAII: ImGui context and backends
// ---------------------------------------------------------------------------
class ImGuiContextScope {
public:
    ImGuiContextScope() {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.IniFilename = nullptr; // do not litter the working directory with imgui.ini
        ImGui::StyleColorsDark();
    }
    ~ImGuiContextScope() { ImGui::DestroyContext(); }
    ImGuiContextScope(const ImGuiContextScope&)            = delete;
    ImGuiContextScope& operator=(const ImGuiContextScope&) = delete;
};

class ImGuiBackendScope {
public:
    ImGuiBackendScope(HWND hwnd, ID3D11Device* device, ID3D11DeviceContext* context) {
        win32Ok_ = ImGui_ImplWin32_Init(hwnd);
        dx11Ok_  = ImGui_ImplDX11_Init(device, context);
    }
    ~ImGuiBackendScope() {
        if (dx11Ok_)  ImGui_ImplDX11_Shutdown();
        if (win32Ok_) ImGui_ImplWin32_Shutdown();
    }
    ImGuiBackendScope(const ImGuiBackendScope&)            = delete;
    ImGuiBackendScope& operator=(const ImGuiBackendScope&) = delete;

    bool ok() const noexcept { return win32Ok_ && dx11Ok_; }

private:
    bool win32Ok_ = false;
    bool dx11Ok_  = false;
};

} // namespace

// ---------------------------------------------------------------------------

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    ImGui_ImplWin32_EnableDpiAwareness();

    // COM for IFileOpenDialog / IFileSaveDialog on this (UI) thread.
    byda::ui::ComGuard com;

    WindowClass wndClass(hInstance);
    if (!wndClass.ok()) {
        ::MessageBoxW(nullptr, L"Failed to register the window class.", L"BYDA Client", MB_ICONERROR);
        return 1;
    }

    WindowHandle window(hInstance, WindowClass::name(), L"BYDA Log Analyzer Client", 1100, 760);
    if (!window.ok()) {
        ::MessageBoxW(nullptr, L"Failed to create the main window.", L"BYDA Client", MB_ICONERROR);
        return 1;
    }

    DxContext dx;
    if (!dx.create(window.get())) {
        ::MessageBoxW(window.get(), L"Failed to create the Direct3D 11 device.",
                      L"BYDA Client", MB_ICONERROR);
        return 1;
    }
    g_dx = &dx;

    ::ShowWindow(window.get(), SW_SHOWDEFAULT);
    ::UpdateWindow(window.get());

    ImGuiContextScope imguiContext;
    ImGuiBackendScope imguiBackends(window.get(), dx.device(), dx.context());
    if (!imguiBackends.ok()) {
        ::MessageBoxW(window.get(), L"Failed to initialise the Dear ImGui backends.",
                      L"BYDA Client", MB_ICONERROR);
        g_dx = nullptr;
        return 1;
    }

    byda::ui::AppWindow app;
    const float clearColor[4] = { 0.09f, 0.10f, 0.12f, 1.0f };

    bool running = true;
    while (running) {
        // 1) Drain the message queue (never blocking).
        MSG msg{};
        while (::PeekMessageW(&msg, nullptr, 0u, 0u, PM_REMOVE)) {
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) running = false;
        }
        if (!running) break;

        // 2) Apply a pending swap chain resize.
        if (g_resizeWidth != 0 && g_resizeHeight != 0) {
            dx.resize(g_resizeWidth, g_resizeHeight);
            g_resizeWidth  = 0;
            g_resizeHeight = 0;
        }

        // 3) Build the frame. Only atomic reads happen inside app.render().
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        app.render(window.get());
        if (app.exitRequested()) running = false;

        ImGui::Render();

        // 4) Present. Vsync paces the loop at the display rate (~60 fps).
        dx.bindAndClear(clearColor);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        const HRESULT hr = dx.swapChain()->Present(1, 0);
        if (hr == DXGI_STATUS_OCCLUDED) {
            ::Sleep(10); // window fully hidden: idle instead of spinning
        }
    }

    // Destruction order (reverse of declaration) is exactly what we need:
    // AppWindow (joins the worker thread) -> ImGui backends -> ImGui context ->
    // D3D11 objects -> window -> window class -> COM.
    g_dx = nullptr;
    return 0;
}

#else // !_WIN32

#include <cstdio>

int main() {
    std::puts("byda_client_gui is a Windows-only target (Win32 + Direct3D 11).");
    return 0;
}

#endif // _WIN32
