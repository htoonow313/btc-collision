/**
 * @file TrayIcon.cpp
 * @brief 托盘图标实现
 */

#include "gui/TrayIcon.h"

#ifdef _WIN32
#include <strsafe.h>

#include "common/LoggerDual.h"

// 内部辅助：UTF-8 转 UTF-16
static std::wstring utf8_to_wide(const std::string& str) {
    if (str.empty()) {
        return std::wstring();
    }
    int size = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, NULL, 0);
    std::wstring wstr(size, 0);
    MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, &wstr[0], size);
    // 移除 null 终止符
    if (!wstr.empty() && wstr.back() == 0) {
        wstr.pop_back();
    }
    return wstr;
}

namespace btc::gui {

TrayIcon::TrayIcon() {
    ZeroMemory(&nid_, sizeof(nid_));
}

TrayIcon::~TrayIcon() {
    hide();
}

bool TrayIcon::init(HWND hwnd, UINT callback_msg_id) {
    hwnd_ = hwnd;

    nid_.cbSize = sizeof(NOTIFYICONDATAW);
    nid_.hWnd = hwnd;
    nid_.uID = 1;
    nid_.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_INFO;
    nid_.uCallbackMessage = callback_msg_id;

    // 加载内置资源中的图标，若不存在则回退到系统默认
    nid_.hIcon = LoadIconW(GetModuleHandleW(NULL), L"IDI_ICON1");
    if (!nid_.hIcon) {
        nid_.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    }

    set_tooltip("BTC Miner - Initializing...");
    LOG_INFO("TrayIcon: Initialized with callback msg 0x%X", callback_msg_id);

    return true;
}

void TrayIcon::show() {
    if (!visible_ && hwnd_) {
        if (Shell_NotifyIconW(NIM_ADD, &nid_)) {
            visible_ = true;
            LOG_INFO("TrayIcon: Icon added to system tray.");
        } else {
            LOG_ERROR("TrayIcon: Failed to add icon. Error: %lu", GetLastError());
        }
    }
}

void TrayIcon::hide() {
    if (visible_) {
        Shell_NotifyIconW(NIM_DELETE, &nid_);
        visible_ = false;
        LOG_INFO("TrayIcon: Icon removed.");
    }
}

void TrayIcon::show_balloon(const std::string& title, const std::string& msg) {
    if (!visible_) {
        return;
    }

    std::wstring w_title = utf8_to_wide(title);
    std::wstring w_msg = utf8_to_wide(msg);

    StringCchCopyW(nid_.szInfoTitle, ARRAYSIZE(nid_.szInfoTitle), w_title.c_str());
    StringCchCopyW(nid_.szInfo, ARRAYSIZE(nid_.szInfo), w_msg.c_str());
    nid_.dwInfoFlags = NIIF_INFO;

    Shell_NotifyIconW(NIM_MODIFY, &nid_);
}

void TrayIcon::set_tooltip(const std::string& text) {
    std::wstring w_text = utf8_to_wide(text);
    // 截断以防溢出 (Tooltip 限制 128 chars)
    if (w_text.length() >= 128) {
        w_text = w_text.substr(0, 127);
    }

    StringCchCopyW(nid_.szTip, ARRAYSIZE(nid_.szTip), w_text.c_str());

    if (visible_) {
        Shell_NotifyIconW(NIM_MODIFY, &nid_);
    }
}

}  // namespace btc::gui

#endif