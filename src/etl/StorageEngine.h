/**
 * @file StorageEngine.h
 * @brief ETL 存储引擎接口
 * @details 
 * 封装 RocksDB 操作，管理区块链数据的持久化。
 * 使用 Column Family (列族) 将不同类型的数据物理隔离：
 * - Default: Address -> Balance/Timestamp (核心查询数据)
 * - UTXO: TxID+Index -> Value/Address (未花费输出，用于追踪余额变动)
 * - Orphan: 孤块/乱序交易缓存
 * - Meta: 进度断点信息
 *
 * @author htoonow
 */

#pragma once
#include <rocksdb/db.h>
#include <rocksdb/options.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "etl/Types.h"

namespace btc::storage {

// 列族名称常量
extern const std::string CF_ADDRESS;
extern const std::string CF_UTXO;
extern const std::string CF_ORPHAN;
extern const std::string CF_META;

/**
 * @brief 存储引擎配置
 */
struct StorageConfig {
    int max_background_jobs = 4;
    size_t write_buffer_size = 128 * 1024 * 1024;        // 128MB MemTable
    size_t block_cache_size = 2LL * 1024 * 1024 * 1024;  // 2GB Cache
};

class StorageEngine {
public:
    StorageEngine();
    ~StorageEngine();
    StorageEngine(const StorageEngine&) = delete;
    StorageEngine& operator=(const StorageEngine&) = delete;

    /**
     * @brief 打开数据库
     * @details 会自动创建缺失的目录和列族。
     */
    void open(const std::string& db_path, const StorageConfig& config = StorageConfig{});

    /**
     * @brief 关闭数据库
     * @details 释放资源，确保数据落盘。
     */
    void close();

    // --- 查询接口 ---
    std::optional<AddressRecord> get_address(const std::string& addr);
    std::optional<UTXORecord> get_utxo(const std::string& key);
    std::optional<std::string> get_orphan(const std::string& key);

    /**
     * @brief 遍历孤儿池
     * @param callback 回调函数 (Key, Value)
     */
    void load_orphans(std::function<void(const std::string&, const std::string&)> callback);

    /**
     * @brief 获取断点进度
     */
    ProgressState get_progress();

    // --- 批量写入接口 (Stage) ---
    // 数据先暂存到 WriteBatch，调用 commit_batch 时统一提交
    void stage_address(const std::string& k, const AddressRecord& r);
    void stage_utxo(const std::string& k, const UTXORecord& r);
    void stage_remove_utxo(const std::string& k);
    void stage_orphan(const std::string& k, const std::string& v);
    void stage_remove_orphan(const std::string& k);
    void stage_progress(const ProgressState& s);

    /**
     * @brief 提交当前 Batch
     */
    void commit_batch();

    size_t batch_count() const;

    /**
     * @brief 获取地址迭代器
     * @return 用于遍历所有地址数据的 RocksDB 迭代器
     */
    std::unique_ptr<rocksdb::Iterator> get_address_iterator();

private:
    std::unique_ptr<rocksdb::DB> db_;
    // Column Family Handles (由 DB 管理生命周期，关闭时需销毁)
    rocksdb::ColumnFamilyHandle* cf_address_{nullptr};
    rocksdb::ColumnFamilyHandle* cf_utxo_{nullptr};
    rocksdb::ColumnFamilyHandle* cf_orphan_{nullptr};
    rocksdb::ColumnFamilyHandle* cf_meta_{nullptr};

    std::unique_ptr<rocksdb::WriteBatch> batch_;
};
}  // namespace btc::storage