/**
 * @file StdOutCapture.cpp
 * @brief StdOut 劫持器实现逻辑
 */

#include "common/StdOutCapture.h"

#include <cstdio>
#include <iostream>

#include "common/LoggerDual.h"

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace btc::common {

StdOutCapture& StdOutCapture::instance() {
    static StdOutCapture inst;
    return inst;
}

StdOutCapture::StdOutCapture() {
}

StdOutCapture::~StdOutCapture() {
    stop();
}

void StdOutCapture::start() {
    if (capturing_) {
        return;
    }

    // 1. 刷新当前缓冲区，确保旧数据不被误捕获
    std::cout.flush();
    fflush(stdout);

#ifdef _WIN32
    // --- Windows 实现 ---
    // A. 复制一份绝对原始的 Win32 控制台句柄，用于绕过劫持直接写屏
    HANDLE hStdOut = GetStdHandle(STD_OUTPUT_HANDLE);
    DuplicateHandle(GetCurrentProcess(), hStdOut, GetCurrentProcess(), &raw_os_handle_, 0, TRUE, DUPLICATE_SAME_ACCESS);

    // B. 备份当前的 C-Runtime stdout 描述符
    old_stdout_fd_ = _dup(1);

    // C. 创建匿名管道
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    HANDLE hRead, hWrite;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) {
        return;
    }
    pipe_read_ = hRead;
    pipe_write_ = hWrite;

    // D. 将 OS 句柄关联回 C 运行时描述符，并重定向 fd 1 (stdout)
    crt_out_fd_ = _open_osfhandle((intptr_t)hWrite, _O_TEXT);
    if (crt_out_fd_ != -1) {
        _dup2(crt_out_fd_, 1);
    }

    // E. 禁用 C 运行时缓冲，确保 printf 实时进入管道
    setvbuf(stdout, NULL, _IONBF, 0);

#else
    // --- Linux/macOS 实现 ---
    // A. 备份原始 fd 1，这是通往屏幕的物理通道
    old_stdout_fd_ = dup(1);

    // B. 创建 POSIX 管道
    if (pipe(pipe_fds_) == -1) {
        return;
    }

    // C. 劫持 fd 1 到管道写入端
    dup2(pipe_fds_[1], 1);

    // D. 禁用缓冲
    setvbuf(stdout, NULL, _IONBF, 0);
#endif

    // 2. 启动异步消费线程
    capturing_ = true;
    worker_thread_ = std::thread(&StdOutCapture::capture_worker, this);
}

void StdOutCapture::stop() {
    if (!capturing_) {
        return;
    }
    capturing_ = false;

    // 恢复原始重定向
#ifdef _WIN32
    if (old_stdout_fd_ != -1) {
        _dup2(old_stdout_fd_, 1);
        _close(old_stdout_fd_);
        old_stdout_fd_ = -1;
    }
    if (crt_out_fd_ != -1) {
        _close(crt_out_fd_);
        crt_out_fd_ = -1;
    }
    if (pipe_read_) {
        CloseHandle((HANDLE)pipe_read_);
    }
    if (raw_os_handle_) {
        CloseHandle((HANDLE)raw_os_handle_);
    }
#else
    if (old_stdout_fd_ != -1) {
        dup2(old_stdout_fd_, 1);
        close(old_stdout_fd_);
        old_stdout_fd_ = -1;
    }
    close(pipe_fds_[0]);
    close(pipe_fds_[1]);
#endif

    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
}

void StdOutCapture::capture_worker() {
    char buffer[1024];
    while (capturing_) {
        int bytes_read = 0;
        bool has_data = false;

#ifdef _WIN32
        DWORD avail = 0;
        // 使用 PeekPipe 进行非阻塞检查，防止线程由于 ReadFile 阻塞而无法退出
        if (PeekNamedPipe((HANDLE)pipe_read_, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            DWORD n;
            if (ReadFile((HANDLE)pipe_read_, buffer, sizeof(buffer) - 1, &n, NULL)) {
                bytes_read = (int)n;
                has_data = true;
            }
        }
#else
        // Linux 下由于 read 管道是阻塞的，为了响应 stop 信号，通常会设置超时或使用 select
        // 这里简化处理：每隔一段时间尝试非阻塞 read
        int flags = fcntl(pipe_fds_[0], F_GETFL, 0);
        fcntl(pipe_fds_[0], F_SETFL, flags | O_NONBLOCK);
        bytes_read = read(pipe_fds_[0], buffer, sizeof(buffer) - 1);
        if (bytes_read > 0) {
            has_data = true;
        }
#endif

        if (has_data && bytes_read > 0) {
            // --- 核心改动点：Tee 逻辑 ---
            // 1. 回写到物理控制台，确保 Terminal 依然能看到输出
#ifdef _WIN32
            if (raw_os_handle_) {
                DWORD written;
                WriteFile((HANDLE)raw_os_handle_, buffer, (DWORD)bytes_read, &written, NULL);
            }
#else
            if (old_stdout_fd_ != -1) {
                ::write(old_stdout_fd_, buffer, bytes_read);
            }
#endif

            // 2. 进一步处理缓冲区，分发给 spdlog 文件和 ImGui
            process_buffer(buffer, bytes_read);
        } else {
            // 无数据时休眠，防止空转消耗 CPU
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
}

void StdOutCapture::process_buffer(const char* buf, size_t len) {
    std::lock_guard<std::mutex> lock(lines_mutex_);

    for (size_t i = 0; i < len; ++i) {
        if (buf[i] == '\n') {
            // 当检测到完整的一行日志时

            // A. 写入由 spdlog 管理的 Kernel 专用滚动文件 (gui_kernel.log)
            // 该接口定义在 LoggerDual.cpp 中
            LogKernelRaw(line_accumulator_);

            // B. 存入内存队列供 GUI 的 Tab 页显示
            lines_.push_back(line_accumulator_);
            if (lines_.size() > MAX_LINES) {
                lines_.pop_front();
            }

            line_accumulator_.clear();
        } else if (buf[i] != '\r') {
            // 累加字符，忽略 Windows 换行符中的 \r
            line_accumulator_ += buf[i];
        }
    }
}

std::vector<std::string> StdOutCapture::get_recent_lines() {
    std::lock_guard<std::mutex> lock(lines_mutex_);
    // 返回副本，GUI 渲染时可能持有较久
    return {lines_.begin(), lines_.end()};
}

void StdOutCapture::clear() {
    std::lock_guard<std::mutex> lock(lines_mutex_);
    lines_.clear();
    line_accumulator_.clear();
}

}  // namespace btc::common