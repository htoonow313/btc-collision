#pragma once
#include <spdlog/spdlog.h>

#include <memory>

namespace btc::log {

void init(const std::string& log_dir, bool debug_mode);

}  // namespace btc::log

// 宏定义，方便使用
#define LOG_INFO(...) spdlog::info(__VA_ARGS__)
#define LOG_WARN(...) spdlog::warn(__VA_ARGS__)
#define LOG_ERROR(...) spdlog::error(__VA_ARGS__)
#define LOG_DEBUG(...) spdlog::debug(__VA_ARGS__)
// 关键日志（如碰撞）即使在 Debug 关闭时也应记录并强制 Flush
#define LOG_CRITICAL(...)                  \
    do {                                   \
        spdlog::critical(__VA_ARGS__);     \
        spdlog::default_logger()->flush(); \
    } while (0)