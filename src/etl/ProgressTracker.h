/**
 * @file ProgressTracker.h
 * @brief ETL 进度追踪器
 * @details 
 * 用于统计区块解析速度、TPS、剩余时间预估 (ETA) 以及内存占用。
 * 使用指数移动平均 (EMA) 平滑显示速度。
 *
 * @author htoonow
 */

#pragma once
#include <chrono>
#include <cstdint>
#include <string>

namespace btc::utils {

class ProgressTracker {
public:
    /**
     * @param estimated_total_height 预估总区块高度 (用于计算百分比)
     * @param alpha EMA 平滑系数 (0~1)
     */
    explicit ProgressTracker(uint32_t estimated_total_height = 934000, double alpha = 0.1);

    void start();

    // 更新统计数据
    void update(size_t bytes, size_t txs);
    void update_block_time(uint32_t timestamp);

    // 尝试打印状态 (受时间间隔限制)
    void maybe_print_status(uint32_t current_height, bool force = false);

    // 打印最终总结
    void print_final_summary();

private:
    using Clock = std::chrono::steady_clock;
    using TimePoint = std::chrono::time_point<Clock>;

    // 内部打印逻辑
    void print_dashboard(uint32_t current_height, TimePoint now, std::chrono::milliseconds window_duration);
    std::string format_duration(uint64_t total_seconds);
    std::string format_unix_time(uint32_t ts);

    uint32_t estimated_total_height_;
    double alpha_;

    TimePoint start_time_;
    TimePoint last_log_time_;
    TimePoint last_file_log_time_;

    uint64_t total_bytes_{0};
    uint64_t total_txs_{0};
    uint64_t total_blocks_{0};

    // 时间窗口内的统计 (用于计算瞬时速度)
    uint64_t window_bytes_{0};
    uint64_t window_txs_{0};
    uint64_t window_blocks_{0};

    double smoothed_bps_{0.0};  // Blocks Per Second (Smoothed)
    uint32_t last_block_time_{0};
};

}  // namespace btc::utils