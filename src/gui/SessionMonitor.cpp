/**
 * @file SessionMonitor.cpp
 * @brief 会话监听实现
 */

#include "gui/SessionMonitor.h"

#include "common/LoggerDual.h"

#ifdef _WIN32
// 链接 WtsApi32.lib
#pragma comment(lib, "wtsapi32.lib")

namespace btc::gui {

SessionMonitor::SessionMonitor() {
}

SessionMonitor::~SessionMonitor() {
    shutdown();
}

bool SessionMonitor::init(HWND hwnd, Callback cb) {
    hwnd_ = hwnd;
    callback_ = cb;

    // 注册会话通知
    if (!WTSRegisterSessionNotification(hwnd_, NOTIFY_FOR_THIS_SESSION)) {
        LOG_ERROR("WTSRegisterSessionNotification failed. Error: %d", GetLastError());
        return false;
    }

    LOG_INFO("SessionMonitor initialized.");
    return true;
}

void SessionMonitor::shutdown() {
    if (hwnd_) {
        WTSUnRegisterSessionNotification(hwnd_);
        hwnd_ = nullptr;
    }
}

void SessionMonitor::handle_message(WPARAM wParam, LPARAM lParam) {
    if (!callback_) {
        return;
    }

    switch (wParam) {
        case WTS_SESSION_LOCK:
            LOG_INFO("Session Locked.");
            is_locked_ = true;
            callback_(true);
            break;
        case WTS_SESSION_UNLOCK:
            LOG_INFO("Session Unlocked.");
            is_locked_ = false;
            callback_(false);
            break;
        // 其他事件 (Login, Logout 等) 可按需处理
        default:
            break;
    }
}

}  // namespace btc::gui

#endif