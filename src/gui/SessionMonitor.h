/**
 * @file SessionMonitor.h
 * @brief Windows 会话状态监听器
 * @details 监听锁屏 (Lock) 和 解锁 (Unlock) 事件。
 */

#pragma once

#ifdef _WIN32
#include <windows.h>
#include <wtsapi32.h>

#include <functional>

namespace btc::gui {

class SessionMonitor {
public:
    using Callback = std::function<void(bool is_locked)>;

    SessionMonitor();
    ~SessionMonitor();

    /**
     * @brief 初始化监听
     * @param hwnd 窗口句柄 (必须在窗口创建后调用)
     * @param cb 状态变更回调
     */
    bool init(HWND hwnd, Callback cb);

    /**
     * @brief 销毁监听
     */
    void shutdown();

    /**
     * @brief 处理窗口消息
     * @details 在主窗口 WndProc 中调用此函数处理 WM_WTSSESSION_CHANGE
     */
    void handle_message(WPARAM wParam, LPARAM lParam);

private:
    HWND hwnd_ = nullptr;
    Callback callback_;
    bool is_locked_ = false;
};

}  // namespace btc::gui

#endif  // _WIN32