/**
 * @file RocksDBAdapter.h
 * @brief 隔离化持久化存储适配器
 * @details 
 * 负责与本地 RocksDB 交互，支持：
 * 1. 物理隔离存储：Key 格式为 "I_<len>_<hex_start>"，确保不同长度的熵空间不重叠。
 * 2. 原子变更集：支持通过 DBChangeSet 在一个 WriteBatch 中提交多项区间更新。
 * 3. 元数据维护：存储 OSS 同步的 ETag 等关键状态。
 * 
 * @author htoonow
 * @date 2026-02-04
 */

#pragma once
#include <rocksdb/db.h>
#include <rocksdb/write_batch.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "common/Types.h"

namespace btc::state {

/**
 * @brief 数据库变更集 (Atomic Unit)
 * @details 描述了一次合并或同步操作引起的数据库状态变化。
 */
struct DBChangeSet {
    /// 需要从数据库中移除的旧区间：pair<起始熵, 熵长度>
    std::vector<std::pair<uint256_t, uint32_t>> intervals_to_remove;
    /// 需要写入数据库的新区间记录
    std::vector<WorkRange> intervals_to_put;
    /// 需要更新的元数据：pair<Key, Value>
    std::vector<std::pair<std::string, std::string>> meta_updates;
};

class RocksDBAdapter {
public:
    /**
     * @brief 构造函数
     * @param db_path 数据库存放目录路径
     */
    explicit RocksDBAdapter(const std::string& db_path);

    /**
     * @brief 析构函数，确保资源释放
     */
    virtual ~RocksDBAdapter();

    // 禁止拷贝，防止 DB 句柄管理混乱
    RocksDBAdapter(const RocksDBAdapter&) = delete;
    RocksDBAdapter& operator=(const RocksDBAdapter&) = delete;

    /**
     * @brief 打开数据库
     * @details 配置 LZ4 压缩和高性能写缓冲参数。
     * @return true 成功打开或已经打开
     */
    virtual bool open();

    /**
     * @brief 关闭数据库
     */
    virtual void close();

    /**
     * @brief 加载数据库中存储的所有区间记录
     * @details 用于启动时初始化内存区间树。
     * @return 包含所有历史区间的列表
     */
    virtual std::vector<WorkRange> load_all_intervals();

    /**
     * @brief 应用变更集 (原子操作)
     * @details 内部使用 rocksdb::WriteBatch，保证变更要么全部成功，要么全部失败。
     * @param changeset 变更内容描述
     */
    virtual void apply_change_set(const DBChangeSet& changeset);

    /**
     * @brief 获取元数据
     * @param key 元数据键名 (自动增加前缀)
     * @return 存储的字符串，若不存在则返回空
     */
    virtual std::string get_meta(const std::string& key);

    /**
     * @brief 设置元数据 (立即落盘)
     * @param key 元数据键名
     * @param value 值内容
     */
    virtual void set_meta(const std::string& key, const std::string& value);

private:
    /**
     * @brief 生成带有长度前缀的区间 Key
     * @details 格式: I_<len>_<hex_start>
     */
    std::string make_interval_key(const uint256_t& start, uint32_t len);

    std::string db_path_;
    rocksdb::DB* db_ = nullptr;
    bool opened_ = false;
};

}  // namespace btc::state