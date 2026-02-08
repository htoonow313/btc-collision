/**
 * @file GuiEngine.cpp
 * @brief GUI 引擎实现
 */

#include "gui/GuiEngine.h"

#include "common/LoggerDual.h"

#ifdef _WIN32
#include <dwmapi.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

// 静态链接库
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

// 托盘自定义消息 ID
#define WM_TRAYICON (WM_USER + 1)

// 引用 ImGui 的处理函数
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace btc::gui {

// 全局指针用于 WndProc 访问
static GuiEngine* g_gui_instance = nullptr;

GuiEngine::GuiEngine() {
    g_gui_instance = this;
}

GuiEngine::~GuiEngine() {
    shutdown_gui();
    g_gui_instance = nullptr;
}

bool GuiEngine::init_gui(const std::string& title, int width, int height) {
    title_ = title;

    // 1. 注册 Unicode 窗口类
    wcx_.cbSize = sizeof(WNDCLASSEXW);
    wcx_.style = CS_CLASSDC;
    wcx_.lpfnWndProc = wnd_proc;
    wcx_.hInstance = GetModuleHandleW(NULL);
    wcx_.lpszClassName = L"BTC_Miner_GUI_Class";

    if (!::RegisterClassExW(&wcx_)) {
        LOG_ERROR("GuiEngine: Failed to register window class.");
        return false;
    }

    // 2. 创建窗口
    int wlen = MultiByteToWideChar(CP_UTF8, 0, title.c_str(), -1, NULL, 0);
    std::wstring wtitle(wlen, 0);
    MultiByteToWideChar(CP_UTF8, 0, title.c_str(), -1, &wtitle[0], wlen);

    hwnd_ = ::CreateWindowExW(0, wcx_.lpszClassName, wtitle.c_str(), WS_OVERLAPPEDWINDOW, 100, 100, width, height, NULL,
                              NULL, wcx_.hInstance, NULL);

    if (!hwnd_) {
        LOG_ERROR("GuiEngine: Failed to create window.");
        return false;
    }

    // 3. 初始化 DirectX 11
    if (!create_device_d3d(hwnd_)) {
        LOG_ERROR("GuiEngine: D3D11 Initialization failed.");
        return false;
    }

    ::ShowWindow(hwnd_, SW_SHOWDEFAULT);
    ::UpdateWindow(hwnd_);

    // 4. 初始化 ImGui
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::StyleColorsDark();
    ImGui_ImplWin32_Init(hwnd_);
    ImGui_ImplDX11_Init(pd3d_device_, pd3d_device_context_);

    // 5. 初始化托盘
    tray_icon_.init(hwnd_, WM_TRAYICON);
    tray_icon_.show();

    initialized_ = true;
    LOG_INFO("GuiEngine: GUI system initialized successfully.");
    return true;
}

void GuiEngine::run(std::function<void()> render_cb, std::function<bool()> close_cb) {
    MSG msg;
    ZeroMemory(&msg, sizeof(msg));

    while (msg.message != WM_QUIT) {
        // 1. 消息处理
        if (::PeekMessageW(&msg, NULL, 0U, 0U, PM_REMOVE)) {
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
            continue;
        }

        // 2. 帧渲染开始
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        // 3. 调用业务渲染
        if (render_cb) {
            render_cb();
        }

        // 4. 提交 DX11 指令
        ImGui::Render();
        const float clear_color[4] = {0.1f, 0.1f, 0.1f, 1.0f};
        pd3d_device_context_->OMSetRenderTargets(1, &main_render_target_view_, NULL);
        pd3d_device_context_->ClearRenderTargetView(main_render_target_view_, clear_color);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        p_swap_chain_->Present(1, 0);  // 垂直同步开启
    }
}

void GuiEngine::shutdown_gui() {
    if (!initialized_) {
        return;
    }
    tray_icon_.hide();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    cleanup_device_d3d();
    ::DestroyWindow(hwnd_);
    ::UnregisterClassW(wcx_.lpszClassName, wcx_.hInstance);
    initialized_ = false;
    LOG_INFO("GuiEngine: GUI system shut down.");
}

void GuiEngine::show_window() {
    ::ShowWindow(hwnd_, SW_RESTORE);
    ::SetForegroundWindow(hwnd_);
}

void GuiEngine::hide_window() {
    ::ShowWindow(hwnd_, SW_HIDE);
}

// DX11 样板代码实现
bool GuiEngine::create_device_d3d(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    D3D_FEATURE_LEVEL featureLevel;
    const D3D_FEATURE_LEVEL featureLevelArray[2] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};

    HRESULT hr =
        D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, featureLevelArray, 2, D3D11_SDK_VERSION,
                                      &sd, &p_swap_chain_, &pd3d_device_, &featureLevel, &pd3d_device_context_);

    if (hr != S_OK) {
        return false;
    }

    create_render_target();
    return true;
}

void GuiEngine::create_render_target() {
    ID3D11Texture2D* pBackBuffer;
    p_swap_chain_->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer));
    pd3d_device_->CreateRenderTargetView(pBackBuffer, NULL, &main_render_target_view_);
    pBackBuffer->Release();
}

void GuiEngine::cleanup_render_target() {
    if (main_render_target_view_) {
        main_render_target_view_->Release();
        main_render_target_view_ = nullptr;
    }
}

void GuiEngine::cleanup_device_d3d() {
    cleanup_render_target();
    if (p_swap_chain_) {
        p_swap_chain_->Release();
        p_swap_chain_ = nullptr;
    }
    if (pd3d_device_context_) {
        pd3d_device_context_->Release();
        pd3d_device_context_ = nullptr;
    }
    if (pd3d_device_) {
        pd3d_device_->Release();
        pd3d_device_ = nullptr;
    }
}

LRESULT WINAPI GuiEngine::wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam))
        return true;

    switch (msg) {
        case WM_SIZE:
            if (g_gui_instance && g_gui_instance->pd3d_device_ && wparam != SIZE_MINIMIZED) {
                g_gui_instance->cleanup_render_target();
                g_gui_instance->p_swap_chain_->ResizeBuffers(0, (UINT)LOWORD(lparam), (UINT)HIWORD(lparam), DXGI_FORMAT_UNKNOWN, 0);
                g_gui_instance->create_render_target();
            }
            return 0;
        case WM_SYSCOMMAND:
            if ((wparam & 0xfff0) == SC_MINIMIZE) {
                g_gui_instance->hide_window();
                return 0;
            }
            break;
        case WM_CLOSE:
            // 点叉时最小化到托盘
            g_gui_instance->hide_window();
            return 0; 
        case WM_TRAYICON:
            if (lparam == WM_LBUTTONDBLCLK) {
                g_gui_instance->show_window();
            }
            return 0;
        case WM_DESTROY:
            ::PostQuitMessage(0);
            return 0;
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

}  // namespace btc::gui

#endif