/**
 * @file ProgressTracker.cpp
 * @brief ETL 进度追踪器实现
 * @details 
 * 移除了 fmt 库依赖，改用 printf/snprintf 实现格式化输出。
 * Dashboard 打印使用 \r 实现行内刷新。
 */

#include "etl/ProgressTracker.h"

#include <cmath>
#include <cstdio>
#include <ctime>
#include <iostream>
#include <vector>

#include "common/LoggerDual.h"
#include "etl/Utils.h"

namespace btc::utils {

ProgressTracker::ProgressTracker(uint32_t estimated_total_height, double alpha)
    : estimated_total_height_(estimated_total_height), alpha_(alpha) {
    start();
}

void ProgressTracker::start() {
    start_time_ = Clock::now();
    last_log_time_ = start_time_;
    last_file_log_time_ = start_time_;

    total_bytes_ = 0;
    total_txs_ = 0;
    total_blocks_ = 0;
    window_bytes_ = 0;
    window_txs_ = 0;
    window_blocks_ = 0;
    smoothed_bps_ = 0.0;
    last_block_time_ = 0;

    LOG_INFO("Progress Tracker Started. Target Height: %u", estimated_total_height_);
}

void ProgressTracker::update(size_t bytes, size_t txs) {
    total_bytes_ += bytes;
    total_txs_ += txs;
    total_blocks_++;

    window_bytes_ += bytes;
    window_txs_ += txs;
    window_blocks_++;
}

void ProgressTracker::update_block_time(uint32_t timestamp) {
    last_block_time_ = timestamp;
}

void ProgressTracker::maybe_print_status(uint32_t current_height, bool force) {
    auto now = Clock::now();

    // 1. 控制台仪表盘 (每 2 秒刷新)
    auto elapsed_console = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_log_time_);
    if (force || elapsed_console.count() >= 2000) {
        print_dashboard(current_height, now, elapsed_console);
        last_log_time_ = now;
    }

    // 2. 日志文件记录 (每 10 秒写入)
    auto elapsed_file = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_file_log_time_);
    if (elapsed_file.count() >= 10000) {
        double window_sec = elapsed_file.count() / 1000.0;
        double inst_mb_s = (window_bytes_ / (1024.0 * 1024.0)) / window_sec;
        double inst_tps = window_txs_ / window_sec;

        double progress_pct = (double)current_height / estimated_total_height_ * 100.0;
        double rss_gb = get_memory_usage_rss() / (1024.0 * 1024.0 * 1024.0);

        LOG_INFO("Progress: H=%u (%.1f%%) | Speed: %.1fMB/s | TPS: %.0f | Mem: %.2fGB", current_height, progress_pct,
                 inst_mb_s, inst_tps, rss_gb);

        // 重置窗口统计
        window_bytes_ = 0;
        window_txs_ = 0;
        window_blocks_ = 0;
        last_file_log_time_ = now;
    }
}

void ProgressTracker::print_dashboard(uint32_t current_height, TimePoint now,
                                      std::chrono::milliseconds window_duration) {
    double window_sec = window_duration.count() / 1000.0;
    if (window_sec <= 0) {
        window_sec = 0.001;
    }

    double inst_mb_s = (window_bytes_ / (1024.0 * 1024.0)) / window_sec;
    double inst_tps = window_txs_ / window_sec;
    double rss_gb = get_memory_usage_rss() / (1024.0 * 1024.0 * 1024.0);

    // 计算平滑速度 (EMA)
    if (smoothed_bps_ == 0.0) {
        smoothed_bps_ = (window_blocks_ / window_sec);
    } else {
        smoothed_bps_ = (alpha_ * (window_blocks_ / window_sec)) + ((1.0 - alpha_) * smoothed_bps_);
    }

    std::string eta_str = "--:--:--";
    double progress_pct = (double)current_height / estimated_total_height_ * 100.0;

    if (current_height < estimated_total_height_ && smoothed_bps_ > 0.01) {
        uint64_t remaining_blocks =
            (estimated_total_height_ > current_height) ? (estimated_total_height_ - current_height) : 0;
        eta_str = format_duration(static_cast<uint64_t>(remaining_blocks / smoothed_bps_));
    } else if (current_height >= estimated_total_height_) {
        progress_pct = 100.0;
        eta_str = "Done";
    }

    // 使用 printf + \r 实现行内刷新
    // \033[K 清除行尾残余字符
    printf("\rHeight: %7u (%5.1f%%) | Spd: %4.1fMB/s | TPS: %5.0f | Mem: %4.1fGB | ETA: %s \033[K", current_height,
           progress_pct, inst_mb_s, inst_tps, rss_gb, eta_str.c_str());
    fflush(stdout);
}

std::string ProgressTracker::format_duration(uint64_t total_seconds) {
    if (total_seconds > 86400 * 30) {
        return "> 30 days";
    }
    uint64_t days = total_seconds / 86400;
    total_seconds %= 86400;
    uint64_t hours = total_seconds / 3600;
    uint64_t minutes = (total_seconds % 3600) / 60;
    uint64_t seconds = total_seconds % 60;

    char buf[64];
    if (days > 0) {
        snprintf(buf, sizeof(buf), "%llud %02lluh%02llum", (unsigned long long)days, (unsigned long long)hours,
                 (unsigned long long)minutes);
    } else {
        snprintf(buf, sizeof(buf), "%02llu:%02llu:%02llu", (unsigned long long)hours, (unsigned long long)minutes,
                 (unsigned long long)seconds);
    }
    return std::string(buf);
}

std::string ProgressTracker::format_unix_time(uint32_t ts) {
    std::time_t t = static_cast<std::time_t>(ts);
    std::tm tm_buf{};
#if defined(_MSC_VER)
    localtime_s(&tm_buf, &t);
#else
    localtime_r(&t, &tm_buf);
#endif
    char buf[64];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_buf);
    return std::string(buf);
}

void ProgressTracker::print_final_summary() {
    std::string time_str = (last_block_time_ > 0) ? format_unix_time(last_block_time_) : "N/A";

    // 换行，防止覆盖最后一行 dashboard
    printf("\n");

    LOG_INFO("------------------------------------------------");
    LOG_INFO("ETL Summary:");
    LOG_INFO("  - Total Txs   : %llu", (unsigned long long)total_txs_);
    LOG_INFO("  - Total Blocks: %llu", (unsigned long long)total_blocks_);
    LOG_INFO("  - Last Block  : %s (Unix: %u)", time_str.c_str(), last_block_time_);
    LOG_INFO("------------------------------------------------");
}

}  // namespace btc::utils