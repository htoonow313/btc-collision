/**
 * @file PipelineController.cpp
 * @brief 核心流水线控制器实现 (工业级完整版)
 * @details 
 * 整合了生产、计算、同步和汇报四大异步链路，并支持 Windows 下的暂停/恢复和状态统计。
 * 
 * 设计哲学：
 * 1. 生产者 (Producer): 从 StateEngine 获取大区间并切割。
 * 2. 消费者 (GPU Worker): 高频调用 CUDA 内核处理 Mini-Batch。
 * 3. 同步器 (Sync Thread): 处理分布式状态对齐。
 * 4. 汇报器 (Report Thread): 处理算力监控与微信告警。
 */

#include "pipeline/PipelineController.h"

#include <chrono>
#include <iomanip>
#include <random>
#include <sstream>

#include "common/Config.h"
#include "common/LoggerDual.h"
#include "device/launcher.h"

// --- 全局信号定义 (用于主线程与信号处理器通信) ---
std::atomic<bool> g_stop_requested{false};
std::mutex g_stop_mutex;
std::condition_variable g_stop_cv;

namespace btc::pipeline {

PipelineController::PipelineController(std::shared_ptr<state::StateEngine> state_engine,
                                       std::shared_ptr<notification::WechatNotifier> notifier, const Config& config)
    : state_engine_(state_engine), notifier_(notifier), config_(config) {
    // 初始化任务缓冲池，深度设为 20 以平滑 GPU 任务链
    entropy_pool_ = std::make_shared<EntropyPool>(20);
    start_time_ = std::chrono::steady_clock::now();
}

void PipelineController::start() {
    if (running_) {
        // 若已运行但处于暂停状态，start 行为等同于恢复
        if (paused_) {
            resume();
        }
        return;
    }
    running_ = true;
    paused_ = false;                                 // 确保初始状态未暂停
    start_time_ = std::chrono::steady_clock::now();  // 重置会话启动时间

    LOG_INFO("Pipeline: Starting middle-ware threads (BatchSize=%zu, Assignment=%zu)", config_.batch_size,
             config_.assignment_size);

    // 1. 启动异步结果后处理器 (Secondary verification)
    result_processor_ = std::make_shared<ResultProcessor>(notifier_, balance_db_);
    result_processor_->start();

    // 2. 创建并启动四个业务线程
    workers_.emplace_back(&PipelineController::producer_thread_func, this);
    workers_.emplace_back(&PipelineController::gpu_worker_func, this);
    workers_.emplace_back(&PipelineController::sync_thread_func, this);
    workers_.emplace_back(&PipelineController::report_thread_func, this);

    LOG_INFO("Pipeline: All systems go.");
}

void PipelineController::stop() {
    // 1. 如果已经停止，直接返回
    bool current_running = running_.exchange(false);  // 原子操作：设为 false 并获取旧值
    if (!current_running) {
        return;
    }

    LOG_INFO("Pipeline: Graceful shutdown initiated...");

    // 2. 无论是否暂停，强制广播唤醒信号
    // 我们手动操作锁，不调用 resume()，因为 resume() 可能会检查 running 状态
    {
        std::lock_guard<std::mutex> lock(pause_mutex_);
        paused_ = false;  // 强制解除暂停状态
    }
    // 广播唤醒所有卡在 check_pause_point 的线程
    pause_cv_.notify_all();

    // 唤醒可能卡在温度保护 sleep 中的线程
    sleep_cv_.notify_all();

    // 3. 停止并清空任务池
    // 这会让所有阻塞在 pop() 的消费者立刻返回 std::nullopt
    if (entropy_pool_) {
        entropy_pool_->stop();
    }

    // 4. 等待线程回收
    for (auto& t : workers_) {
        if (t.joinable()) {
            t.join();
        }
    }
    workers_.clear();

    // 5. (可选) 最终状态同步
    // 终极状态同步：确保程序退出前最后一次状态上传到云端
    if (state_engine_) {
        LOG_INFO("Pipeline: Performing final state synchronization to OSS...");
        int sync_res = state_engine_->sync_to_oss();
        if (sync_res == 0) {
            LOG_INFO("Pipeline: Final state sync successful.");
        } else {
            LOG_WARN("Pipeline: Final state sync skipped or failed (code: %d).", sync_res);
        }
    }

    // 6. 停止结果处理器
    if (result_processor_) {
        result_processor_->stop();
    }

    LOG_INFO("Pipeline: System shut down safely.");
}

void PipelineController::pause() {
    if (running_ && !paused_) {
        LOG_INFO("Pipeline: Execution paused by user/automation.");
        paused_ = true;
    }
}

void PipelineController::resume() {
    if (running_ && paused_) {
        LOG_INFO("Pipeline: Execution resumed.");
        {
            std::lock_guard<std::mutex> lock(pause_mutex_);
            paused_ = false;
        }
        // 唤醒所有卡在 check_pause_point 的工作线程
        pause_cv_.notify_all();
    }
}

void PipelineController::check_pause_point() {
    if (paused_ && running_) {
        std::unique_lock<std::mutex> lock(pause_mutex_);
        // 阻塞当前线程直到 paused 变为 false 或 running 变为 false
        pause_cv_.wait(lock, [this] {
            return !paused_ || !running_;
        });
    }
}

PipelineStats PipelineController::get_stats() {
    PipelineStats s;
    auto now = std::chrono::steady_clock::now();

    s.total_hashes = total_hashes_.load();
    s.current_hashrate = inst_hashrate_.load();
    s.is_running = running_.load();
    s.is_paused = paused_.load();

    // 程序启动总时长
    s.app_uptime_sec = (uint32_t)std::chrono::duration_cast<std::chrono::seconds>(now - start_time_).count();

    // 有效计算总时长 (Mining Uptime)
    uint64_t m_ms = mining_time_ms_.load();
    s.mining_uptime_sec = (uint32_t)(m_ms / 1000);

    // 计算会话平均算力
    if (s.mining_uptime_sec > 0) {
        s.average_hashrate = (double)s.total_hashes / s.mining_uptime_sec;
    } else {
        s.average_hashrate = 0.0;
    }

    // 从 StateEngine 获取 RocksDB 记录的全局覆盖进度
    if (state_engine_) {
        s.total_keys_checked = state_engine_->get_total_keys_covered();
    }

    return s;
}

// --- 线程 A: 生产者 (Producer) ---
void PipelineController::producer_thread_func() {
    LOG_INFO("Pipeline: Producer thread active.");

    while (running_) {
        check_pause_point();  // 检查暂停

        // 醒来第一件事检查是否已停止
        if (!running_) {
            LOG_INFO("Producer detecting forced stop when in assignment, aborting immediately.");
            break;
        }

        // 向状态机申请任务 (Assignment)
        auto task = state_engine_->get_next_entropy_batch(config_.assignment_size);

        // 如果状态机发出停止信号（如 Fixed Mode 已跑完）
        if (task.should_stop) {
            LOG_INFO("Pipeline: Producer received STOP signal from StateEngine.");
            // 等待 GPU 消费完当前排队的任务再完全退出
            while (pending_batch_count_ > 0 && running_) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            g_stop_requested = true;
            g_stop_cv.notify_all();
            break;
        }

        if (!task.valid) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        // 大任务切割：将 Assignment 切分为多个可由 GPU 处理的 Mini-Batch
        // 确定本次 Assignment 的总长度
        // 如果 task 指定了 req_count (用于断点补全)，则使用它；否则使用默认配置
        uint64_t total_assignment = (task.req_count > 0) ? task.req_count : config_.assignment_size;

        uint64_t remain = total_assignment;
        uint256_t current_start = task.start_entropy;

        // 大任务切割循环
        while (remain > 0 && running_) {
            check_pause_point();  // [Pause Check] 切割循环中也支持暂停
            // 醒来第一件事检查是否已停止
            if (!running_) {
                LOG_INFO("Producer detecting forced stop when in batch, aborting immediately.");
                break;
            }

            // 计算当前 Mini-Batch 大小 (取余数和 batch_size 的较小值)
            uint64_t current_step = std::min((uint64_t)config_.batch_size, remain);

            EntropyBatch batch;
            batch.start_entropy = current_start;
            batch.count = current_step;
            batch.entropy_len = task.entropy_bytes;

            // 阻塞推入（满则产生背压，防止内存暴涨）
            entropy_pool_->push(batch);
            pending_batch_count_++;

            current_start = current_start.add(current_step);
            remain -= current_step;
        }
    }
    LOG_INFO("Pipeline: Producer thread exited.");
}

// --- 线程 B: GPU 消费者 (GPU Worker) ---
void PipelineController::gpu_worker_func() {
    LOG_INFO("Pipeline: GPU Worker active (Target GPU: %d).", config_.gpu_id);

    // 1. 初始化显存资源 (BIP39 单词表与 ECC 表)
    init_device();

    if (!bloom_filter_) {
        LOG_CRITICAL("Pipeline: GPU Worker failed because BloomFilter is nullptr!");
        return;
    }
    auto bloom_params = bloom_filter_->get_device_params();

    while (running_) {
        check_pause_point();  // 暂停检查点

        // 醒来第一件事检查是否已停止
        if (!running_) {
            break;
        }

        // 2. 从池中取出待计算批次 (若池空则阻塞等待)
        auto batch_opt = entropy_pool_->pop();
        if (!batch_opt.has_value() || !running_) {
            break;
        }

        auto batch = batch_opt.value();
        std::vector<KernelHit> hits;
        WalletKernelOutput debug_out;

        // [Stats] 开始计时
        auto start_calc = std::chrono::steady_clock::now();

        // 3. 调用核心计算内核 (Launcher 实现)
        launch_compute_kernel_batch(batch, bloom_params, hits, debug_out);

        // 4. 处理命中结果
        if (!hits.empty()) {
            result_processor_->push_hits(hits);
        }

        // 5. 提交完成的区间：触发内存合并与持久化更新
        WorkRange r = {batch.start_entropy, batch.count, (uint64_t)std::time(nullptr), (uint32_t)batch.entropy_len};
        state_engine_->commit_range(r);

        // [Stats] 累加计算量与计算耗时
        total_hashes_ += batch.count;
        auto end_calc = std::chrono::steady_clock::now();
        mining_time_ms_ += std::chrono::duration_cast<std::chrono::milliseconds>(end_calc - start_calc).count();

        pending_batch_count_--;

        // 6. [Logic] 功耗/温度保护间歇
        if (config_.batch_interval_ms > 0 && running_) {
            std::unique_lock<std::mutex> lock(sleep_mutex_);
            sleep_cv_.wait_for(lock, std::chrono::milliseconds(config_.batch_interval_ms));
        }
    }
    LOG_INFO("Pipeline: GPU Worker exited.");
}

// --- 线程 C: 状态同步 (Sync Thread) ---
void PipelineController::sync_thread_func() {
    LOG_INFO("Pipeline: OSS sync scheduler active (Interval: %ds).", g_config.state.oss_sync_interval_sec);

    // 初始化随机数生成器用于抖动 (Jitter)
    std::mt19937 gen(std::random_device{}());
    std::uniform_int_distribution<> jitter_dist(0, 180);  // 0~3 分钟随机偏差

    // 计算下一次同步时间
    auto next_sync = std::chrono::steady_clock::now() +
                     std::chrono::seconds(g_config.state.oss_sync_interval_sec + jitter_dist(gen));

    while (running_) {
        // 短轮询以便快速响应 Stop/Pause 信号
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (!running_) {
            break;
        }

        check_pause_point();  // 允许在等待期间暂停
        // 醒来第一件事检查是否已停止
        if (!running_) {
            break;
        }

        auto now = std::chrono::steady_clock::now();
        if (now >= next_sync) {
            LOG_INFO("Pipeline: Triggering scheduled background OSS synchronization...");

            // 调用分布式状态机执行同步
            int res = state_engine_->sync_to_oss();

            // 计算包含抖动的新周期
            int jitter = jitter_dist(gen);
            next_sync = now + std::chrono::seconds(g_config.state.oss_sync_interval_sec + jitter);

            if (res == 0) {
                LOG_INFO("Pipeline: Scheduled sync successful. Next run in ~%ds.",
                         g_config.state.oss_sync_interval_sec + jitter);
            } else if (res == 2) {
                // 若锁被占用，缩短重试时间
                LOG_DEBUG("Pipeline: OSS lock busy, will retry in 30s.");
                next_sync = now + std::chrono::seconds(30);
            }
        }
    }
    LOG_INFO("Pipeline: Sync scheduler thread exited.");
}

// --- 线程 D: 算力汇报 (Report Thread) ---
void PipelineController::report_thread_func() {
    LOG_INFO("Pipeline: Statistics report thread started.");

    const int REPORT_INTERVAL = 600;         // 微信通知间隔 (10分钟)
    const int CONSOLE_REPORT_INTERVAL = 10;  // 控制台打印间隔 (10秒)

    uint64_t last_total_hashes = 0;
    auto last_sample_time = std::chrono::steady_clock::now();
    auto last_wechat_time = last_sample_time;
    auto last_console_time = last_sample_time;

    while (running_) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (!running_) {
            break;
        }

        auto now = std::chrono::steady_clock::now();
        uint64_t current_total = total_hashes_.load();

        // 1. [Stats] 计算瞬时算力 (采样周期 ~2秒)
        double delta_secs =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - last_sample_time).count() / 1000.0;
        if (delta_secs >= 1.0) {
            uint64_t delta_hashes = current_total - last_total_hashes;
            // 若处于暂停状态，算力强制归零
            inst_hashrate_ = paused_ ? 0.0 : ((double)delta_hashes / delta_secs);

            last_total_hashes = current_total;
            last_sample_time = now;
        }

        // 2. 控制台周期性状态打印
        double console_delta = std::chrono::duration_cast<std::chrono::seconds>(now - last_console_time).count();
        if (console_delta >= CONSOLE_REPORT_INTERVAL) {
            // double mhs = inst_hashrate_.load() / 1000000.0;
            double mhs = inst_hashrate_.load() / 1000.0;
            if (paused_) {
                LOG_INFO("Pipeline Status: [PAUSED] | Global Coverage: %llu Keys",
                         (unsigned long long)state_engine_->get_total_keys_covered());
            } else {
                LOG_INFO("Pipeline Status: [WORKING] | Speed: %.2f kH/s | Session Total: %llu", mhs,
                         (unsigned long long)current_total);
            }
            last_console_time = now;
        }

        // 3. 微信远程状态同步汇报 (每 10 分钟)
        double wechat_delta = std::chrono::duration_cast<std::chrono::seconds>(now - last_wechat_time).count();
        if (wechat_delta >= REPORT_INTERVAL) {
            // double mhs = inst_hashrate_.load() / 1000000.0;
            double mhs = inst_hashrate_.load() / 1000.0;
            std::stringstream ss;
            ss << "📊 BTC Miner Status Report\n"
               << "State: " << (paused_ ? "PAUSED" : "RUNNING") << "\n"
               << "Real-time: " << std::fixed << std::setprecision(2) << mhs << " kH/s\n"
               << "Global Total: " << (state_engine_->get_total_keys_covered() / 1000000) << " M keys\n"
               << "Uptime: " << std::chrono::duration_cast<std::chrono::hours>(now - start_time_).count() << " hours";

            if (notifier_ && g_config.wechat.enabled) {
                notifier_->send(notification::Channel::STATUS, ss.str());
                LOG_INFO("Pipeline: Sent periodic status update to WeChat.");
            }
            last_wechat_time = now;
        }
    }
    LOG_INFO("Pipeline: Report thread exited.");
}

}  // namespace btc::pipeline