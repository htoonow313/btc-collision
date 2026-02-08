/**
 * @file GuiEngine.h
 * @brief GUI 核心引擎 (Win32 + DX11 + ImGui)
 * @details 
 * 负责：
 * 1. 创建应用程序主窗口。
 * 2. 初始化 DirectX 11 设备和交换链。
 * 3. 初始化 ImGui 上下文。
 * 4. 提供 run() 主循环，处理消息分发和渲染回调。
 */

#pragma once

#ifdef _WIN32
#include <windows.h> // 必须第一位
#include <d3d11.h>

#include <functional>
#include <memory>
#include <string>

#include "gui/TrayIcon.h"

namespace btc::gui {

class GuiEngine {
public:
    GuiEngine();
    ~GuiEngine();

    /**
     * @brief 初始化 GUI 环境
     * @param title 窗口标题
     * @param width 初始宽度
     * @param height 初始高度
     * @return true 初始化成功
     */
    bool init_gui(const std::string& title, int width, int height);

    /**
     * @brief 进入主循环 (阻塞)
     * @details 包含 Win32 消息泵和渲染循环。
     * @param render_cb 每一帧调用的渲染函数 (在此函数内调用 ImGui::Begin 等)
     * @param close_cb 用户点击关闭按钮时的回调 (返回 true 则退出，false 则取消/最小化)
     */
    void run(std::function<void()> render_cb, std::function<bool()> close_cb);

    /**
     * @brief 彻底释放资源
     */
    void shutdown_gui();

    /**
     * @brief 显示/隐藏(最小化到托盘)窗口
     */
    void show_window();
    void hide_window();

    // 访问器
    HWND get_hwnd() const {
        return hwnd_;
    }
    TrayIcon& get_tray_icon() {
        return tray_icon_;
    }

private:
    // DX11 内部维护
    bool create_device_d3d(HWND hwnd);
    void cleanup_device_d3d();
    void create_render_target();
    void cleanup_render_target();

    // 窗口过程函数
    static LRESULT WINAPI wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

private:
    HWND hwnd_ = nullptr;
    WNDCLASSEXW wcx_ = {0};
    std::string title_;
    bool initialized_ = false;

    // DX11 接口指针
    ID3D11Device* pd3d_device_ = nullptr;
    ID3D11DeviceContext* pd3d_device_context_ = nullptr;
    IDXGISwapChain* p_swap_chain_ = nullptr;
    ID3D11RenderTargetView* main_render_target_view_ = nullptr;

    TrayIcon tray_icon_;
};

}  // namespace btc::gui

#endif  // _WIN32