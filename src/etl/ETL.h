/**
 * @file ETL.h
 * @brief ETL 控制器头文件
 * @details 
 * 定义了区块链数据提取、转换和加载的核心逻辑。
 * 包含分片并行处理 (Sharding) 和 孤块处理 (Orphan Handling) 机制。
 *
 * @author htoonow
 */

#pragma once

#include <array>
#include <atomic>
#include <deque>
#include <filesystem>
#include <future>
#include <list>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "etl/BlockParser.h"
#include "etl/ProgressTracker.h"
#include "etl/StorageEngine.h"
#include "etl/ThreadPool.h"
#include "etl/Utils.h"

namespace btc::etl {
namespace fs = std::filesystem;

// 全局停止信号
extern std::atomic<bool> g_stop_requested;

struct ETLConfig {
    size_t worker_threads = 4;
    size_t cache_threshold = 5'000'000;        ///< 脏数据缓存阈值 (触发 Flush)
    size_t max_total_items = 15'000'000;       ///< 最大内存条目数
    size_t max_orphan_cache_size = 1'000'000;  ///< 孤儿池最大大小
};

/**
 * @brief 孤块/乱序输出 缓存值
 */
struct OrphanValue {
    uint32_t height;
    uint32_t time;
    std::string serialize() const;
    static OrphanValue deserialize(const std::string& s);
};

// 简单的 Array Hasher
struct BlockHashHasher {
    size_t operator()(const std::array<uint8_t, 32>& a) const noexcept {
        size_t h;
        std::memcpy(&h, a.data(), sizeof(size_t));
        return h;
    }
};

struct BlockMeta {
    std::array<uint8_t, 32> prev_hash;
    uint32_t file_idx;
    uint64_t offset;
    uint32_t size;
};

struct ChainLink {
    std::array<uint8_t, 32> hash;
    BlockMeta meta;
};

/**
 * @brief 并行处理分片
 * @details 将地址空间划分为多个 Shard，减少锁竞争。
 */
struct Shard {
    std::mutex mtx;

    // UTXO 映射: Key -> {Value, Address}
    struct UTXOEntry {
        storage::UTXORecord record;
        bool is_dirty = false;
        std::list<utils::UTXOKey>::iterator lru_it;
    };
    std::unordered_map<utils::UTXOKey, UTXOEntry> utxo_map;
    std::list<utils::UTXOKey> utxo_lru;

    // 地址映射: Address -> {Balance, Time}
    struct AddrEntry {
        btc::AddressRecord record;
        bool is_dirty = false;
        std::list<std::string>::iterator lru_it;
    };
    std::unordered_map<std::string, AddrEntry> addr_map;
    std::list<std::string> addr_lru;

    std::unordered_set<utils::UTXOKey> utxo_dirty_keys;
    std::unordered_set<std::string> addr_dirty_keys;
};

class ETLController {
public:
    ETLController(storage::StorageEngine& db, const ETLConfig& config);

    /**
     * @brief 执行导入流程
     * @details 包含 Pass 1 (索引构建) 和 Pass 2 (数据同步)。
     */
    void run_import(const std::string& blocks_dir);

private:
    // Pass 1: 扫描所有区块头，构建最长链
    void build_block_index(const std::vector<fs::path>& files);

    // Pass 2: 并行应用区块数据
    void apply_block_parallel(const parser::ParsedBlock& b, uint32_t h, uint32_t t);

    // 更新地址余额 (线程安全)
    void update_balance_safe(const std::string& a, int64_t d, uint32_t h, uint32_t t);

    // 刷盘逻辑
    void flush_with_progress(uint32_t height);
    void final_flush(uint32_t h);

    storage::StorageEngine& db_;
    utils::ThreadPool thread_pool_;
    ETLConfig config_;

    // Shards for lock splitting
    std::vector<std::unique_ptr<Shard>> shards_;

    // Orphan Pool (乱序交易处理)
    std::shared_mutex orphan_pool_mtx_;
    struct OrphanEntry {
        OrphanValue value;
        std::list<utils::UTXOKey>::iterator lru_it;
    };
    std::unordered_map<utils::UTXOKey, OrphanEntry> orphan_pool_;
    std::list<utils::UTXOKey> orphan_lru_;

    // Block Registry
    std::unordered_map<std::array<uint8_t, 32>, BlockMeta, BlockHashHasher> block_registry_;
    std::vector<ChainLink> linear_chain_;  // 最长链

    std::atomic<size_t> pending_count_{0};
    std::atomic<uint64_t> resolved_count_{0};
};
}  // namespace btc::etl