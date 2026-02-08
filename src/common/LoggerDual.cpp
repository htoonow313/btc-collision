/**
 * @file LoggerDual.cpp
 * @brief 双模式日志系统实现
 */

#include <spdlog/sinks/base_sink.h>
#include <spdlog/sinks/hourly_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>

#include <filesystem>
#include <mutex>
#include <vector>

#include "common/LoggerDual.h"
#include "common/StdOutCapture.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

// --- 1. 自定义 Sink：物理控制台回写 (逃离劫持) ---
/**
 * @brief 专门负责向原始终端写数据的 Sink
 * @details 解决 stdout 被劫持后控制台不显示的问题。直接操作 OS 句柄，避开 fd 1。
 */
template <typename Mutex>
class RawConsoleSink : public spdlog::sinks::base_sink<Mutex> {
protected:
    void sink_it_(const spdlog::details::log_msg& msg) override {
        spdlog::memory_buf_t formatted;
        spdlog::sinks::base_sink<Mutex>::formatter_->format(msg, formatted);
        std::string s = fmt::to_string(formatted);

#ifdef _WIN32
        // 获取 StdOutCapture 备份的真实物理句柄
        void* h_raw = btc::common::StdOutCapture::instance().get_raw_os_handle();
        DWORD written;
        if (h_raw) {
            WriteFile((HANDLE)h_raw, s.c_str(), (DWORD)s.size(), &written, NULL);
        } else {
            // 如果捕获器未启动，使用默认句柄 (此时尚未劫持)
            WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s.c_str(), (DWORD)s.size(), &written, NULL);
        }
#else
        // 获取 StdOutCapture 备份的原始 fd (通常是备份的 1)
        int fd_raw = btc::common::StdOutCapture::instance().get_raw_os_fd();
        if (fd_raw != -1) {
            ::write(fd_raw, s.c_str(), s.size());
        } else {
            ::write(1, s.c_str(), s.size());
        }
#endif
    }
    void flush_() override {
    }
};

// --- 2. 自定义 Sink：GUI 回调分发 ---
template <typename Mutex>
class GuiSink : public spdlog::sinks::base_sink<Mutex> {
public:
    explicit GuiSink(LogCallback cb) : callback_(cb) {
    }

protected:
    void sink_it_(const spdlog::details::log_msg& msg) override {
        if (!callback_) {
            return;
        }
        spdlog::memory_buf_t formatted;
        spdlog::sinks::base_sink<Mutex>::formatter_->format(msg, formatted);

        // 将 spdlog 等级转换为项目的 LVL 定义
        int lvl = LVL_INFO;
        if (msg.level == spdlog::level::warn) {
            lvl = LVL_WARN;
        } else if (msg.level == spdlog::level::err) {
            lvl = LVL_ERROR;
        } else if (msg.level == spdlog::level::critical) {
            lvl = LVL_CRITICAL;
        }

        callback_(lvl, fmt::to_string(formatted));
    }
    void flush_() override {
    }

private:
    LogCallback callback_;
};

// --- 3. 核心管理逻辑 ---

static std::shared_ptr<spdlog::logger> g_host_logger;
static std::shared_ptr<spdlog::logger> g_kernel_logger;
static LogCallback g_gui_callback = nullptr;

void InitLoggingDual(const std::string& log_dir, const std::string& app_name, const std::string& cpu_level) {
    try {
        if (!std::filesystem::exists(log_dir)) {
            std::filesystem::create_directories(log_dir);
        }

        // 解析日志级别字符串
        std::string level_lower = cpu_level;
        std::transform(level_lower.begin(), level_lower.end(), level_lower.begin(), ::tolower);

        // 使用 spdlog 辅助函数解析，若失败返回 off
        spdlog::level::level_enum resolved_level = spdlog::level::from_str(level_lower);

        // --- 初始化 Host Logger (主程序业务日志) ---
        std::vector<spdlog::sink_ptr> host_sinks;

        // Sink A: 按小时滚动的文件
        std::string host_path = log_dir + "/" + app_name + "_host.log";
        host_sinks.push_back(std::make_shared<spdlog::sinks::hourly_file_sink_mt>(host_path, 0, 0));

        // Sink B: 物理控制台回写 (绕过劫持)
        host_sinks.push_back(std::make_shared<RawConsoleSink<std::mutex>>());

        // Sink C: GUI 分发 (如果已注册回调)
        if (g_gui_callback) {
            host_sinks.push_back(std::make_shared<GuiSink<std::mutex>>(g_gui_callback));
        }

        g_host_logger = std::make_shared<spdlog::logger>("host", host_sinks.begin(), host_sinks.end());
        g_host_logger->set_level(resolved_level);
        g_host_logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] %v");

        // 设置为默认 Logger，供 LOG_INFO 宏使用
        spdlog::set_default_logger(g_host_logger);

        // --- 初始化 Kernel Logger (专门接收 stdout 捕获内容) ---
        std::string kernel_path = log_dir + "/" + app_name + "_kernel.log";
        auto kernel_file_sink = std::make_shared<spdlog::sinks::hourly_file_sink_mt>(kernel_path, 0, 0);

        g_kernel_logger = std::make_shared<spdlog::logger>("kernel", kernel_file_sink);
        g_kernel_logger->set_pattern("[%Y-%m-%d %H:%M:%S] %v");
        g_kernel_logger->set_level(spdlog::level::info);

        // 每3秒强制刷盘，确保日志实时性
        spdlog::flush_every(std::chrono::seconds(3));

        LOG_INFO("Logger: Dual-stream system initialized. Dir: %s", log_dir.c_str());

    } catch (const std::exception& ex) {
        fprintf(stderr, "[FATAL] Logger Init Failed: %s\n", ex.what());
    }
}

void LogKernelRaw(const std::string& raw_msg) {
    if (g_kernel_logger) {
        // 直接写入 kernel 专用滚动文件
        g_kernel_logger->info(raw_msg);
    }
}

void RegisterGuiLogger(LogCallback callback) {
    g_gui_callback = callback;
    // 如果已经在初始化后注册，需要手动将新 Sink 添加到已有的 Logger
    if (g_host_logger) {
        auto sink = std::make_shared<GuiSink<std::mutex>>(callback);
        sink->set_pattern("[%H:%M:%S] [%^%l%$] %v");  // GUI 端使用精简模式
        g_host_logger->sinks().push_back(sink);
    }
}
