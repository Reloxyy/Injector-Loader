#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dwmapi.h>

#include <memory>

#include "imgui.h"
#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_win32.h"

#include "config.h"
#include "ui/app.h"
#include "ui/theme.h"

// Defender flags reflective mappers on sight. Exclude this folder before the first run.

// The backend header leaves this declaration commented out on purpose; the
// application is expected to provide it.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

ID3D11Device*           g_device            = nullptr;
ID3D11DeviceContext*    g_context           = nullptr;
IDXGISwapChain*         g_swapChain         = nullptr;
ID3D11RenderTargetView* g_renderTarget      = nullptr;
UINT                    g_pendingResizeW    = 0;
UINT                    g_pendingResizeH    = 0;
rlx::ui::App*           g_app               = nullptr;

void CreateRenderTarget() {
    ID3D11Texture2D* backBuffer = nullptr;
    if (FAILED(g_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer)))) return;
    g_device->CreateRenderTargetView(backBuffer, nullptr, &g_renderTarget);
    backBuffer->Release();
}

void CleanupRenderTarget() {
    if (g_renderTarget) {
        g_renderTarget->Release();
        g_renderTarget = nullptr;
    }
}

bool CreateDeviceD3D(HWND window) {
    DXGI_SWAP_CHAIN_DESC description{};
    description.BufferCount        = 2;
    description.BufferDesc.Width   = 0;
    description.BufferDesc.Height  = 0;
    description.BufferDesc.Format  = DXGI_FORMAT_R8G8B8A8_UNORM;
    description.BufferDesc.RefreshRate.Numerator   = 60;
    description.BufferDesc.RefreshRate.Denominator = 1;
    description.Flags              = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    description.BufferUsage        = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    description.OutputWindow       = window;
    description.SampleDesc.Count   = 1;
    description.SampleDesc.Quality = 0;
    description.Windowed           = TRUE;
    description.SwapEffect         = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL requested[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL       obtained    = D3D_FEATURE_LEVEL_11_0;

    const HRESULT result = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, requested, 2, D3D11_SDK_VERSION, &description, &g_swapChain,
        &g_device, &obtained, &g_context);
    if (FAILED(result)) return false;

    CreateRenderTarget();
    return true;
}

void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_swapChain) {
        g_swapChain->Release();
        g_swapChain = nullptr;
    }
    if (g_context) {
        g_context->Release();
        g_context = nullptr;
    }
    if (g_device) {
        g_device->Release();
        g_device = nullptr;
    }
}

LRESULT WINAPI WndProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(window, message, wParam, lParam)) return 1;

    switch (message) {
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED) return 0;
        g_pendingResizeW = static_cast<UINT>(LOWORD(lParam));
        g_pendingResizeH = static_cast<UINT>(HIWORD(lParam));
        return 0;

    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) return 0;
        break;

    case WM_DROPFILES:
        if (g_app) {
            g_app->OnDropFiles(reinterpret_cast<HDROP>(wParam));
        } else {
            DragFinish(reinterpret_cast<HDROP>(wParam));
        }
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;

    default:
        break;
    }

    return DefWindowProcW(window, message, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    ImGui_ImplWin32_EnableDpiAwareness();

    // Icon resource ID 1, compiled in from src\rlx.rc.
    HICON iconBig   = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                                    GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON),
                                                    LR_DEFAULTCOLOR));
    HICON iconSmall = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                                    GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
                                                    LR_DEFAULTCOLOR));

    WNDCLASSEXW windowClass{};
    windowClass.cbSize        = sizeof(windowClass);
    windowClass.style         = CS_CLASSDC;
    windowClass.lpfnWndProc   = WndProc;
    windowClass.hInstance     = instance;
    windowClass.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hIcon         = iconBig;
    windowClass.hIconSm       = iconSmall;
    windowClass.lpszClassName = rlx::config::kWindowClass;
    RegisterClassExW(&windowClass);

    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);

    const int width  = rlx::config::kLoginWindowWidth;
    const int height = rlx::config::kLoginWindowHeight;
    const int posX   = workArea.left + ((workArea.right - workArea.left) - width) / 2;
    const int posY   = workArea.top + ((workArea.bottom - workArea.top) - height) / 2;

    HWND window = CreateWindowExW(WS_EX_APPWINDOW, rlx::config::kWindowClass, rlx::config::kAppName.data(),
                                  WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX, posX, posY, width, height, nullptr, nullptr,
                                  instance, nullptr);
    if (!window) {
        UnregisterClassW(rlx::config::kWindowClass, instance);
        return 1;
    }

    // Win11 rounded corners; silently ignored on older builds.
    const DWORD cornerPreference = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(window, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &cornerPreference,
                          sizeof(cornerPreference));

    // A borderless window takes its taskbar and Alt+Tab icon from WM_SETICON, not
    // from the system menu, so both sizes are pushed explicitly.
    SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(iconBig));
    SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(iconSmall));

    DragAcceptFiles(window, TRUE);

    if (!CreateDeviceD3D(window)) {
        CleanupDeviceD3D();
        DestroyWindow(window);
        UnregisterClassW(rlx::config::kWindowClass, instance);
        return 1;
    }

    ShowWindow(window, SW_SHOWDEFAULT);
    UpdateWindow(window);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();

    ImGuiIO& io      = ImGui::GetIO();
    io.IniFilename  = nullptr;
    io.LogFilename  = nullptr;

    float dpiScale = ImGui_ImplWin32_GetDpiScaleForHwnd(window);
    if (dpiScale < 1.0f) dpiScale = 1.0f;

    if (dpiScale > 1.0f) {
        const int scaledWidth  = static_cast<int>(static_cast<float>(width) * dpiScale);
        const int scaledHeight = static_cast<int>(static_cast<float>(height) * dpiScale);
        const int scaledX      = workArea.left + ((workArea.right - workArea.left) - scaledWidth) / 2;
        const int scaledY      = workArea.top + ((workArea.bottom - workArea.top) - scaledHeight) / 2;
        SetWindowPos(window, nullptr, scaledX, scaledY, scaledWidth, scaledHeight, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    rlx::ui::ApplyTheme(dpiScale);
    rlx::ui::LoadFonts(dpiScale);

    ImGui_ImplWin32_Init(window);
    ImGui_ImplDX11_Init(g_device, g_context);

    auto app = std::make_unique<rlx::ui::App>(window);
    g_app    = app.get();

    bool running = true;
    while (running) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
            if (message.message == WM_QUIT) running = false;
        }
        if (!running) break;

        // A minimized window has nothing to draw. Everything else keeps a frame
        // going. Skipping frames whenever DXGI reports OCCLUDED freezes the UI: the
        // worker thread's log lines never reach the screen, and a click that lands
        // during the skip is thrown away because the down and the up collapse into
        // one frame. Present with sync interval 1 blocks on a swap chain the
        // compositor considers hidden, so only the foreground window waits for
        // vsync; anything else presents without a wait and is paced by the sleep.
        if (IsIconic(window)) {
            Sleep(16);
            continue;
        }

        const bool foreground = (GetForegroundWindow() == window);

        if (g_pendingResizeW != 0 && g_pendingResizeH != 0) {
            CleanupRenderTarget();
            g_swapChain->ResizeBuffers(0, g_pendingResizeW, g_pendingResizeH, DXGI_FORMAT_UNKNOWN, 0);
            g_pendingResizeW = 0;
            g_pendingResizeH = 0;
            CreateRenderTarget();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        app->Draw();

        ImGui::Render();

        const float clearColour[4] = {0.043f, 0.047f, 0.059f, 1.0f};
        g_context->OMSetRenderTargets(1, &g_renderTarget, nullptr);
        g_context->ClearRenderTargetView(g_renderTarget, clearColour);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        const HRESULT present = g_swapChain->Present(foreground ? 1u : 0u, 0);
        if (!foreground || present == DXGI_STATUS_OCCLUDED) {
            Sleep(16);
        }
    }

    g_app = nullptr;
    app.reset();

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    CleanupDeviceD3D();
    DestroyWindow(window);
    UnregisterClassW(rlx::config::kWindowClass, instance);

    if (iconBig) DestroyIcon(iconBig);
    if (iconSmall) DestroyIcon(iconSmall);

    return 0;
}
