/**
 * @file PipelineController.h
 * @brief 核心流水线控制器
 * @details 
 * 系统的中枢神经，负责协调以下组件：
 * 1. StateEngine: 提供带去重和跳跃逻辑的任务区间。
 * 2. EntropyPool: 缓存切割后的小批次 (Mini-Batch)。
 * 3. GPU Worker: 执行密码学计算内核。
 * 4. ResultProcessor: 后处理命中结果并分发通知。
 * 5. 定时同步器: 带抖动的分布式状态同步逻辑。
 * 6. 支持暂停/恢复控制和统计信息导出。
 * 
 * @author htoonow
 * @date 2026-02-04
 */

#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "common/Types.h"
#include "data/BalanceDatabase.h"
#include "data/BloomFilter.cuh"
#include "notification/WechatNotifier.h"
#include "pipeline/EntropyPool.h"
#include "pipeline/ResultProcessor.h"
#include "state/StateEngine.h"

// 全局控制信号 (用于主线程与信号处理器通信)
extern std::atomic<bool> g_stop_requested;
extern std::mutex g_stop_mutex;
extern std::condition_variable g_stop_cv;

namespace btc::pipeline {

/**
 * @brief 实时统计快照
 */
struct PipelineStats {
    uint64_t total_hashes = 0;        ///< 本次会话总计算量
    uint64_t total_keys_checked = 0;  ///< 全局覆盖的 Key 数量 (DB累积)
    double current_hashrate = 0.0;    ///< 实时算力 (H/s)
    double average_hashrate = 0.0;    ///< 会话平均速度 (H/s)
    uint32_t app_uptime_sec = 0;      ///< 程序总运行时间
    uint32_t mining_uptime_sec = 0;   ///< 实际有效计算时间
    bool is_running = false;
    bool is_paused = false;
};

class PipelineController {
public:
    /**
     * @brief 运行时配置参数
     */
    struct Config {
        int gpu_id = 0;
        size_t batch_size = 1000000;         ///< Mini-Batch: 单次 GPU Kernel 处理的钱包数
        size_t assignment_size = 100000000;  ///< Assignment: 单次向状态机申请的大区间
        uint32_t batch_interval_ms = 0;      ///< 批次间歇 (温度控制)
    };

    PipelineController(std::shared_ptr<state::StateEngine> state_engine,
                       std::shared_ptr<notification::WechatNotifier> notifier, const Config& config);

    /**
     * @brief 启动流水线
     */
    void start();

    /**
     * @brief 优雅停止流程
     * @details 包含：停止生产 -> 等待 GPU 完成 -> 强制 OSS 同步 -> 线程 Join。
     */
    void stop();

    /**
     * @brief 暂停计算 (挂起线程)
     */
    void pause();

    /**
     * @brief 恢复计算
     */
    void resume();

    bool is_paused() const {
        return paused_;
    }
    bool is_running() const {
        return running_;
    }

    /**
     * @brief 获取当前所有统计指标
     */
    PipelineStats get_stats();

    void set_bloom_filter(std::shared_ptr<data::BloomFilter> bf) {
        bloom_filter_ = bf;
    }
    void set_balance_db(std::shared_ptr<data::BalanceDatabase> db) {
        balance_db_ = db;
    }

private:
    /**
     * @brief 生产者线程函数
     * @details 从 StateEngine 申请大任务，切片后推入 EntropyPool。
     */
    void producer_thread_func();

    /**
     * @brief GPU 消费者线程函数
     * @details 执行计算、提交已完成区间。
     */
    void gpu_worker_func();

    /**
     * @brief 定时状态同步线程 (OSS)
     * @details 实现带随机抖动的分布式同步。
     */
    void sync_thread_func();
    void report_thread_func();

    /**
     * @brief 检查暂停状态，如果已暂停则阻塞当前线程
     */
    void check_pause_point();

    // 基础组件
    std::shared_ptr<state::StateEngine> state_engine_;
    std::shared_ptr<EntropyPool> entropy_pool_;
    std::shared_ptr<ResultProcessor> result_processor_;
    std::shared_ptr<data::BloomFilter> bloom_filter_;
    std::shared_ptr<data::BalanceDatabase> balance_db_;
    std::shared_ptr<notification::WechatNotifier> notifier_;

    Config config_;
    std::atomic<bool> running_{false};
    std::atomic<bool> paused_{false};

    // 同步原语
    std::mutex pause_mutex_;
    std::condition_variable pause_cv_;
    std::mutex sleep_mutex_;
    std::condition_variable sleep_cv_;

    std::vector<std::thread> workers_;

    // 统计计数
    std::atomic<uint64_t> total_hashes_{0};
    std::atomic<uint64_t> mining_time_ms_{0};  ///< 累计处于运行状态的毫秒数
    std::chrono::steady_clock::time_point start_time_;
    std::atomic<double> inst_hashrate_{0.0};
    std::atomic<int> pending_batch_count_{0};
};

}  // namespace btc::pipeline