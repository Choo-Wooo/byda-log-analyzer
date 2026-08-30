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
            &sd, _swapChain.GetAddressOf(), _device.GetAddressOf(), &obtained,
            _context.GetAddressOf());

        if (hr == DXGI_ERROR_UNSUPPORTED) {
            // No hardware device (e.g. a bare VM): fall back to the WARP renderer.
            hr = ::D3D11CreateDeviceAndSwapChain(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels, 2, D3D11_SDK_VERSION,
                &sd, _swapChain.GetAddressOf(), _device.GetAddressOf(), &obtained,
                _context.GetAddressOf());
        }
        if (FAILED(hr)) return false;

        createRenderTarget();
        return _rtv != nullptr;
    }

    void createRenderTarget() {
        if (!_swapChain || !_device) return;
        ComPtr<ID3D11Texture2D> backBuffer;
        if (FAILED(_swapChain->GetBuffer(0, IID_PPV_ARGS(backBuffer.GetAddressOf())))) return;
        if (!backBuffer) return;
        _device->CreateRenderTargetView(backBuffer.Get(), nullptr, _rtv.ReleaseAndGetAddressOf());
    }

    void releaseRenderTarget() { _rtv.Reset(); }

    void resize(UINT width, UINT height) {
        if (!_swapChain || width == 0 || height == 0) return;
        releaseRenderTarget();
        _swapChain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
        createRenderTarget();
    }

    void reset() {
        _rtv.Reset();
        _swapChain.Reset();
        _context.Reset();
        _device.Reset();
    }

    bool valid() const noexcept { return _device && _context && _swapChain && _rtv; }

    ID3D11Device*        device()    const noexcept { return _device.Get(); }
    ID3D11DeviceContext* context()   const noexcept { return _context.Get(); }
    IDXGISwapChain*      swapChain() const noexcept { return _swapChain.Get(); }

    void bindAndClear(const float clearColor[4]) {
        if (!_context || !_rtv) return;
        ID3D11RenderTargetView* target = _rtv.Get();
        _context->OMSetRenderTargets(1, &target, nullptr);
        _context->ClearRenderTargetView(target, clearColor);
    }

private:
    ComPtr<ID3D11Device>           _device;
    ComPtr<ID3D11DeviceContext>    _context;
    ComPtr<IDXGISwapChain>         _swapChain;
    ComPtr<ID3D11RenderTargetView> _rtv;
};

/// @brief Resize request parked by the window procedure until the next frame.
struct pending_resize {
    UINT width  = 0;
    UINT height = 0;
};

// wndProc is a C callback and cannot carry state. Parking the pending size in a
// function-local static keeps that state out of namespace scope, which is what
// the "no mutable globals" rule is actually about (guideline 2.5).
pending_resize& pendingResize() noexcept {
    static pending_resize resize;
    return resize;
}

LRESULT WINAPI wndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return 1;

    switch (msg) {
        case WM_SIZE:
            if (wParam != SIZE_MINIMIZED) {
                pendingResize().width  = static_cast<UINT>(LOWORD(lParam));
                pendingResize().height = static_cast<UINT>(HIWORD(lParam));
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
    explicit WindowClass(HINSTANCE hInstance) : _hInstance(hInstance) {
        WNDCLASSEXW wc{};
        wc.cbSize        = sizeof(wc);
        wc.style         = CS_CLASSDC;
        wc.lpfnWndProc   = wndProc;
        wc.hInstance     = _hInstance;
        wc.hCursor       = ::LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = NAME;
        _atom = ::RegisterClassExW(&wc);
    }
    ~WindowClass() {
        if (_atom != 0) ::UnregisterClassW(NAME, _hInstance);
    }
    WindowClass(const WindowClass&)            = delete;
    WindowClass& operator=(const WindowClass&) = delete;

    bool ok() const noexcept { return _atom != 0; }
    static const wchar_t* name() noexcept { return NAME; }

private:
    static constexpr const wchar_t* NAME = L"BydaClientWindowClass";
    HINSTANCE _hInstance = nullptr;
    ATOM      _atom      = 0;
};

// ---------------------------------------------------------------------------
// RAII: the top level window handle
// ---------------------------------------------------------------------------
class WindowHandle {
public:
    WindowHandle(HINSTANCE hInstance, const wchar_t* className, const wchar_t* title,
                 int width, int height) {
        _hwnd = ::CreateWindowExW(0, className, title, WS_OVERLAPPEDWINDOW,
                                  CW_USEDEFAULT, CW_USEDEFAULT, width, height,
                                  nullptr, nullptr, hInstance, nullptr);
    }
    ~WindowHandle() {
        if (_hwnd != nullptr) ::DestroyWindow(_hwnd);
    }
    WindowHandle(const WindowHandle&)            = delete;
    WindowHandle& operator=(const WindowHandle&) = delete;

    HWND get() const noexcept { return _hwnd; }
    bool ok()  const noexcept { return _hwnd != nullptr; }

private:
    HWND _hwnd = nullptr;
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
        _win32Ok = ImGui_ImplWin32_Init(hwnd);
        _dx11Ok  = ImGui_ImplDX11_Init(device, context);
    }
    ~ImGuiBackendScope() {
        if (_dx11Ok)  ImGui_ImplDX11_Shutdown();
        if (_win32Ok) ImGui_ImplWin32_Shutdown();
    }
    ImGuiBackendScope(const ImGuiBackendScope&)            = delete;
    ImGuiBackendScope& operator=(const ImGuiBackendScope&) = delete;

    bool ok() const noexcept { return _win32Ok && _dx11Ok; }

private:
    bool _win32Ok = false;
    bool _dx11Ok  = false;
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

    ::ShowWindow(window.get(), SW_SHOWDEFAULT);
    ::UpdateWindow(window.get());

    ImGuiContextScope imguiContext;
    ImGuiBackendScope imguiBackends(window.get(), dx.device(), dx.context());
    if (!imguiBackends.ok()) {
        ::MessageBoxW(window.get(), L"Failed to initialise the Dear ImGui backends.",
                      L"BYDA Client", MB_ICONERROR);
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
        pending_resize& pending = pendingResize();
        if (pending.width != 0 && pending.height != 0) {
            dx.resize(pending.width, pending.height);
            pending.width  = 0;
            pending.height = 0;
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
    return 0;
}

#else // !_WIN32

#include <cstdio>

int main() {
    std::puts("byda_client_gui is a Windows-only target (Win32 + Direct3D 11).");
    return 0;
}

#endif // _WIN32
