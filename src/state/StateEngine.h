/**
 * @file StateEngine.h
 * @brief 核心状态机引擎
 * @details 
 * 1. 采用嵌套 Map 结构实现多维区间树，支持不同长度（16~32字节）熵空间的物理隔离。
 * 2. 实现了基于有序映射的 $O(\log N)$ 区间合并算法。
 * 3. 固定熵模式下支持“智能跳跃”与“断点续传”，具备安全阀设计。
 * 4. 集成了基于 OSS 分布式锁的强一致性同步逻辑。
 * 
 * @author htoonow
 * @date 2026-02-04
 */

#pragma once
#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

#include "common/Types.h"
#include "state/OSSSync.h"
#include "state/RocksDBAdapter.h"

namespace btc::state {

/**
 * @brief 熵任务描述包
 */
struct EntropyTask {
    uint256_t start_entropy;   ///< 起始熵
    int entropy_bytes;         ///< 熵字节长度 (16, 20, 24, 28, 32)
    bool valid = false;        ///< 任务是否有效
    bool should_stop = false;  ///< 是否触发生命周期终点

    /**
     * @brief 限制本次任务的最大计算量
     * @details 
     * 0: 表示不限制，使用默认的 Assignment Size (用于随机/固定模式的标准任务)。
     * >0: 表示强制限制数量 (用于断点续算时的缝隙填补)。
     */
    uint64_t req_count = 0;
};

class StateEngine {
public:
    /**
     * @brief 默认构造函数，从全局配置初始化
     */
    StateEngine();

    /**
     * @brief 依赖注入构造函数（用于单元测试）
     */
    StateEngine(std::shared_ptr<RocksDBAdapter> db, std::shared_ptr<OSSSync> oss);

    /**
     * @brief 析构函数，负责停止后台线程
     */
    ~StateEngine();

    /**
     * @brief 初始化引擎
     * @details 加载本地索引、初始化长度分布器并执行首次 OSS 强同步。
     * @return true 初始化成功
     */
    bool init();

    /**
     * @brief 获取下一批待计算的熵 (生产者接口)
     * @param batch_size 申请的 ID 数量 (Count)
     * @return EntropyTask 任务描述
     */
    EntropyTask get_next_entropy_batch(uint64_t batch_size);

    /**
     * @brief 提交已完成的区间 (消费者接口)
     * @details 触发区间合并算法并执行 RocksDB 原子落盘。
     * @param range 完成的区间
     */
    void commit_range(const WorkRange& range);

    /**
     * @brief 执行分布式 OSS 同步 (锁-拉-并-推-换)
     * @return 0:成功, 1:无数据, 2:锁占用, 3:IO错误
     */
    int sync_to_oss();

    /**
     * @brief 获取总完成记录数 (所有区间总数)
     */
    size_t get_interval_count() const;

    /**
     * @brief 获取总覆盖的 Key 数量
     * @details 遍历区间树，累加所有区间的 count。
     */
    uint64_t get_total_keys_covered() const;

private:
    // --- 持久化层 ---
    std::shared_ptr<RocksDBAdapter> db_;
    std::shared_ptr<OSSSync> oss_;
    std::string machine_id_;

    // --- 核心区间树 ---
    // 外层 Key: 熵长度 (16, 20, 24, 28, 32)
    // 内层 Key: 起始熵 (Start Entropy)
    std::map<uint32_t, std::map<uint256_t, WorkRange>> intervals_;
    mutable std::mutex mutex_;

    // --- 同步元数据 ---
    std::string last_synced_etag_;
    std::string oss_state_file_ = "global_state.json";
    std::string oss_lock_file_ = "global_state.lock";

    // --- 固定模式状态机 ---
    uint256_t fixed_cursor_;
    bool fixed_mode_initialized_ = false;
    uint32_t fixed_entropy_bytes_ = 32;
    size_t fixed_batches_generated_ = 0;
    const size_t FIXED_BATCHES_LIMIT = 1;  // 默认完成一个 Assignment 后停机

    // --- 随机分布与熵池 ---
    std::mt19937_64 rng_engine_;
    struct PooledEntropy {
        uint256_t val;
        int bytes;
    };
    std::deque<PooledEntropy> entropy_pool_;
    std::mutex pool_mtx_;
    std::condition_variable pool_cv_;
    std::thread replenish_thread_;
    std::atomic<bool> stop_replenish_{false};
    const size_t POOL_TARGET_SIZE = 1000;

    std::vector<int> available_lengths_;
    std::discrete_distribution<int> length_dist_;

    // 优先任务队列 (用于断点续算)
    std::deque<EntropyTask> incomplete_tasks_;

    // --- 内部算法 ---
    void load_local_index();
    void init_hybrid_rng();
    void init_length_distribution();

    /**
     * @brief 合并区间并落盘
     */
    bool merge_and_commit(WorkRange range);

    /**
     * @brief 后台补充线程
     */
    void replenish_pool_loop();

    /**
     * @brief 生成原始 256 位熵
     */
    uint256_t generate_raw_entropy();

    /**
     * @brief 批量合并远程区间
     */
    size_t merge_remote_ranges(const std::vector<WorkRange>& remote_ranges);

    /**
     * @brief 序列化全量区间树为 JSON
     */
    std::string serialize_state_to_json();

    /**
     * @brief 解析远程状态 JSON
     */
    std::vector<WorkRange> parse_json_state(const std::string& json_str);
};

}  // namespace btc::state