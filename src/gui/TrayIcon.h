/**
 * @file TrayIcon.h
 * @brief Windows 系统托盘图标管理类
 * @details 
 * 职责：封装 Shell_NotifyIcon 接口，提供托盘挂载、气泡通知和状态更新。
 * 
 * 为何这样设计：
 * 1. 显式使用 NOTIFYICONDATAW 以支持 Unicode 环境。
 * 2. 严格控制头文件顺序，防止 shellapi.h 找不到 DECLSPEC_IMPORT。
 */

#pragma once

#ifdef _WIN32
// 必须先包含 windows.h 以建立基础宏环境
#include <windows.h>
#include <shellapi.h>

#include <string>

namespace btc::gui {

class TrayIcon {
public:
    TrayIcon();
    ~TrayIcon();

    /**
     * @brief 初始化托盘资源
     * @param hwnd 绑定的主窗口句柄
     * @param callback_msg_id 回调消息 ID (例如 WM_USER + 1)
     */
    bool init(HWND hwnd, UINT callback_msg_id);

    /**
     * @brief 显示/隐藏托盘图标
     */
    void show();
    void hide();

    /**
     * @brief 发送系统气泡通知
     * @param title 标题 (UTF-8)
     * @param msg 内容 (UTF-8)
     */
    void show_balloon(const std::string& title, const std::string& msg);

    /**
     * @brief 更新托盘悬停提示
     * @param text 提示文本 (UTF-8)
     */
    void set_tooltip(const std::string& text);

private:
    NOTIFYICONDATAW nid_;  // 显式宽字符版本
    bool visible_ = false;
    HWND hwnd_ = nullptr;
};

}  // namespace btc::gui

#endif  // _WIN32