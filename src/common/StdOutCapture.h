/**
 * @file StdOutCapture.h
 * @brief 跨平台标准输出劫持与分流器
 * @details 
 * 职责：
 * 1. 劫持系统的 stdout 文件描述符（用于捕获 CUDA Kernel 的 printf）。
 * 2. 维护物理控制台的“逃生通道”，确保日志依然能在终端显示。
 * 3. 将捕获到的流实时切分为行，分发至 spdlog 文件流和 GUI 缓冲区。
 */

#pragma once

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace btc::common {

class StdOutCapture {
public:
    /**
     * @brief 获取单例实例
     */
    static StdOutCapture& instance();

    /**
     * @brief 启动劫持逻辑
     * @details 执行顺序：备份原始句柄 -> 创建管道 -> 重定向 stdout -> 启动异步读取线程。
     */
    void start();

    /**
     * @brief 停止劫持逻辑
     * @details 恢复原始重定向，关闭管道资源，同步退出读取线程。
     */
    void stop();

    /**
     * @brief 获取最近的日志行 (用于 GUI 渲染)
     */
    std::vector<std::string> get_recent_lines();

    /**
     * @brief 清空内存中的日志缓冲区
     */
    void clear();

    // --- 逃生通道访问器 (供 LoggerDual 使用) ---
#ifdef _WIN32
    void* get_raw_os_handle() const {
        return raw_os_handle_;
    }
#else
    int get_raw_os_fd() const {
        return old_stdout_fd_;
    }
#endif

private:
    StdOutCapture();
    ~StdOutCapture();

    // 禁止拷贝与移动
    StdOutCapture(const StdOutCapture&) = delete;
    StdOutCapture& operator=(const StdOutCapture&) = delete;

    /**
     * @brief 后台读取线程函数
     */
    void capture_worker();

    /**
     * @brief 处理读取到的原始字符块，按行拆分
     */
    void process_buffer(const char* buf, size_t len);

private:
    std::atomic<bool> capturing_{false};
    std::thread worker_thread_;

    // 内存缓冲区逻辑 (Ring Buffer)
    std::deque<std::string> lines_;
    std::string line_accumulator_;
    std::mutex lines_mutex_;
    const size_t MAX_LINES = 1000;

    // 平台特定的描述符/句柄
    int old_stdout_fd_ = -1;

#ifdef _WIN32
    void* pipe_read_ = nullptr;      // HANDLE
    void* pipe_write_ = nullptr;     // HANDLE
    void* raw_os_handle_ = nullptr;  // 复制的原始控制台句柄 (用于回写)
    int crt_out_fd_ = -1;            // CRT 层的管道写入端描述符
#else
    int pipe_fds_[2] = {-1, -1};  // [0]:read, [1]:write
#endif
};

}  // namespace btc::common