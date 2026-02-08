/**
 * @file LoggerDual.h
 * @brief 双模式日志系统声明 (支持滚动文件、控制台回写与 GUI 分发)
 * @details 
 * 核心架构：
 * 1. Host 流 (CPU)：映射到 spdlog，分发至 gui_host.log (滚动)、物理控制台、及 GUI Host Tab。
 * 2. Kernel 流 (GPU)：由 StdOutCapture 捕获，分发至 gui_kernel.log (滚动) 及 GUI Kernel Tab。
 * 
 * 兼容性：支持 Windows/Linux/macOS，自动识别 CUDA 编译环境。
 *
 * 支持通过编译选项 -DGPU_LOG_LEVEL=n 来控制 GPU 端日志的编译剔除，
 * 以减小寄存器压力和二进制体积。
 *
 * @author htoonow
 */

#pragma once

#include <cstdio>
#include <functional>
#include <string>
#include <memory>

// --- 日志级别定义 (数值越大级别越高) ---
#define LVL_TRACE    0
#define LVL_DEBUG    1
#define LVL_INFO     2
#define LVL_WARN     3
#define LVL_ERROR    4
#define LVL_CRITICAL 5
#define LVL_OFF      6


/**
 * GPU_LOG_LEVEL 可以在编译时通过 -DGPU_LOG_LEVEL=数值 指定。
 * 例如：-DGPU_LOG_LEVEL=2 表示 GPU 链路仅编译 INFO 及以上级别的日志。
 * 默认级别为 INFO，即 INFO 及以上级别的日志会被编译进 CUDA Kernel。
 */
#ifndef GPU_LOG_LEVEL
#define GPU_LOG_LEVEL LVL_INFO
#endif

// --- GUI Log Callback ---
// 定义一个回调类型，用于将格式化后的日志消息传递给 GUI
using LogCallback = std::function<void(int level, const std::string& msg)>;

// =================================================================
// Host 端初始化与配置
// =================================================================

/**
 * @brief 初始化日志系统 (Host 端调用)
 * 
 * @param log_dir     日志存放目录 (若不存在则自动创建)
 * @param app_name    应用名称 (用于生成文件名: app_name.log)
 * @param cpu_level   CPU 端运行时的日志级别。可选值 (不区分大小写):
 *                    - "trace"    : 最详细的追踪信息
 *                    - "debug"    : 调试信息
 *                    - "info"     : 普通运行时信息 (默认值)
 *                    - "warn"     : 警告信息
 *                    - "error"    : 错误信息
 *                    - "critical" : 严重崩溃信息
 *                    - "off"      : 关闭所有日志输出
 *                    注意：若传入非法字符串，将强制降级使用 "info" 级别。
 */
void InitLoggingDual(const std::string& log_dir, const std::string& app_name, const std::string& cpu_level);

/**
 * @brief 专门用于将劫持到的 Kernel 原始流写入滚动文件
 * @details 该函数由 StdOutCapture 后台线程调用
 */
void LogKernelRaw(const std::string& raw_msg);

/**
 * @brief 注册 GUI 日志监听器
 * @details 注册后，所有通过 LOG_xxx 打印的内容会实时回调给 GUI 线程
 */
void RegisterGuiLogger(LogCallback callback);

// =================================================================
// GPU (Device) 端内核实现 - 极致性能优化
// =================================================================
#if defined(__CUDA_ARCH__)

    // 内部基础打印宏：直接调用 GPU 侧 printf
    #define _INTERNAL_GPU_PRINT(lvl_name, __fmt, ...) \
        do { printf("[%s] " __fmt "\n", lvl_name, ##__VA_ARGS__); } while(0)

    // 内部二进制打印宏：手动展开以减少开销
    #define _INTERNAL_GPU_HEX(lvl_name, msg, ptr, len) \
        do { \
            printf("[%s] %s", lvl_name, msg); \
            for (int i = 0; i < (int)len; ++i) { printf("%02x", ((unsigned char*)ptr)[i]); } \
            printf("\n"); \
        } while(0)

    // --- 根据 GPU_LOG_LEVEL 动态决定宏的内容 ---

    #if GPU_LOG_LEVEL <= LVL_TRACE
        #define _MAP_TRACE(__fmt, ...) _INTERNAL_GPU_PRINT("TRACE", __fmt, ##__VA_ARGS__)
    #else
        #define _MAP_TRACE(__fmt, ...) do {} while(0)
    #endif

    #if GPU_LOG_LEVEL <= LVL_DEBUG
        #define _MAP_DEBUG(__fmt, ...) _INTERNAL_GPU_PRINT("DEBUG", __fmt, ##__VA_ARGS__)
        #define _MAP_HEX_DEBUG(msg, ptr, len) _INTERNAL_GPU_HEX("DEBUG", msg, ptr, len)
    #else
        #define _MAP_DEBUG(__fmt, ...) do {} while(0)
        #define _MAP_HEX_DEBUG(msg, ptr, len) do {} while(0)
    #endif

    #if GPU_LOG_LEVEL <= LVL_INFO
        #define _MAP_INFO(__fmt, ...) _INTERNAL_GPU_PRINT("INFO", __fmt, ##__VA_ARGS__)
        #define _MAP_HEX_INFO(msg, ptr, len) _INTERNAL_GPU_HEX("INFO", msg, ptr, len)
    #else
        #define _MAP_INFO(__fmt, ...) do {} while(0)
        #define _MAP_HEX_INFO(msg, ptr, len) do {} while(0)
    #endif

    #if GPU_LOG_LEVEL <= LVL_WARN
        #define _MAP_WARN(__fmt, ...) _INTERNAL_GPU_PRINT("WARN", __fmt, ##__VA_ARGS__)
    #else
        #define _MAP_WARN(__fmt, ...) do {} while(0)
    #endif

    #if GPU_LOG_LEVEL <= LVL_ERROR
        #define _MAP_ERROR(__fmt, ...) _INTERNAL_GPU_PRINT("ERROR", __fmt, ##__VA_ARGS__)
    #else
        #define _MAP_ERROR(__fmt, ...) do {} while(0)
    #endif

    #if GPU_LOG_LEVEL <= LVL_CRITICAL
        #define _MAP_CRITICAL(__fmt, ...) _INTERNAL_GPU_PRINT("CRITICAL", __fmt, ##__VA_ARGS__)
    #else
        #define _MAP_CRITICAL(__fmt, ...) do {} while(0)
    #endif

// =================================================================
// CPU (Host) 端实现 - 丰富功能与异步 IO
// =================================================================
#else

    #include <spdlog/spdlog.h>
    #include <fmt/printf.h>

    // 内部基础分发宏：映射到 spdlog
    #define _INTERNAL_HOST_LOG(lvl, __fmt, ...) \
        do { \
            try { \
                spdlog::log(lvl, fmt::sprintf(__fmt, ##__VA_ARGS__)); \
            } catch (const std::exception& e) { \
                spdlog::error("Log format error: {}", e.what()); \
            } \
        } while(0)

    // 内部二进制分发宏
    #define _INTERNAL_HOST_HEX(lvl, msg, ptr, len) \
        do { \
            std::string hex_str; \
            hex_str.reserve((len) * 2); \
            for (int i = 0; i < (int)(len); ++i) { \
                char buf[3]; snprintf(buf, 3, "%02x", ((unsigned char*)(ptr))[i]); \
                hex_str += buf; \
            } \
            spdlog::log(lvl, fmt::sprintf("%s%s", msg, hex_str.c_str())); \
        } while(0)

    #define _MAP_TRACE(__fmt, ...)    _INTERNAL_HOST_LOG(spdlog::level::trace, __fmt, ##__VA_ARGS__)
    #define _MAP_DEBUG(__fmt, ...)    _INTERNAL_HOST_LOG(spdlog::level::debug, __fmt, ##__VA_ARGS__)
    #define _MAP_INFO(__fmt, ...)     _INTERNAL_HOST_LOG(spdlog::level::info, __fmt, ##__VA_ARGS__)
    #define _MAP_WARN(__fmt, ...)     _INTERNAL_HOST_LOG(spdlog::level::warn, __fmt, ##__VA_ARGS__)
    #define _MAP_ERROR(__fmt, ...)    _INTERNAL_HOST_LOG(spdlog::level::err, __fmt, ##__VA_ARGS__)
    #define _MAP_CRITICAL(__fmt, ...) \
        do { \
            _INTERNAL_HOST_LOG(spdlog::level::critical, __fmt, ##__VA_ARGS__); \
            if (spdlog::default_logger()) spdlog::default_logger()->flush(); \
        } while(0)

    #define _MAP_HEX_DEBUG(msg, ptr, len) _INTERNAL_HOST_HEX(spdlog::level::debug, msg, ptr, len)
    #define _MAP_HEX_INFO(msg, ptr, len)  _INTERNAL_HOST_HEX(spdlog::level::info, msg, ptr, len)

#endif // __CUDA_ARCH__

// =================================================================
// 对外统一公共接口 (Public API)
// =================================================================
// 注意：必须使用 printf 风格格式化，例如 LOG_INFO("Value: %d", val);

#define LOG_TRACE(__fmt, ...)    _MAP_TRACE(__fmt, ##__VA_ARGS__)
#define LOG_DEBUG(__fmt, ...)    _MAP_DEBUG(__fmt, ##__VA_ARGS__)
#define LOG_INFO(__fmt, ...)     _MAP_INFO(__fmt, ##__VA_ARGS__)
#define LOG_WARN(__fmt, ...)     _MAP_WARN(__fmt, ##__VA_ARGS__)
#define LOG_ERROR(__fmt, ...)    _MAP_ERROR(__fmt, ##__VA_ARGS__)
#define LOG_CRITICAL(__fmt, ...) _MAP_CRITICAL(__fmt, ##__VA_ARGS__)

// 二进制数据打印接口
// msg: 提示信息前缀
// ptr: 数据指针
// len: 数据长度 (字节)
#define LOG_HEX_DEBUG(msg, ptr, len) _MAP_HEX_DEBUG(msg, ptr, len)
#define LOG_HEX_INFO(msg, ptr, len)  _MAP_HEX_INFO(msg, ptr, len)
