/**
 * @file RocksDBAdapter.cpp
 * @brief 隔离化持久化存储适配器实现
 * @details 实现了基于 Key 前缀的数据隔离和 WriteBatch 原子操作。
 */

#include "state/RocksDBAdapter.h"

#include <cstdio>
#include <filesystem>

#include "common/LoggerDual.h"

namespace btc::state {

// 区间记录前缀：Interval -> "I_"
static const std::string PREFIX_INTERVAL = "I_";
// 元数据前缀：Metadata -> "M_"
static const std::string PREFIX_META = "M_";

RocksDBAdapter::RocksDBAdapter(const std::string& db_path) : db_path_(db_path) {
}

RocksDBAdapter::~RocksDBAdapter() {
    close();
}

bool RocksDBAdapter::open() {
    if (opened_) {
        return true;
    }

    rocksdb::Options options;
    options.create_if_missing = true;
    options.compression = rocksdb::kLZ4Compression;

    // HPC 性能优化：增加写缓冲和背景任务数
    options.max_background_jobs = 4;
    options.write_buffer_size = 64 * 1024 * 1024;  // 64MB 写缓冲
    options.level0_file_num_compaction_trigger = 4;

    try {
        std::filesystem::create_directories(db_path_);
        rocksdb::Status status = rocksdb::DB::Open(options, db_path_, &db_);
        if (!status.ok()) {
            LOG_ERROR("RocksDB: Open failed at %s. Error: %s", db_path_.c_str(), status.ToString().c_str());
            return false;
        }
    } catch (const std::exception& e) {
        LOG_ERROR("RocksDB: Exception during open: %s", e.what());
        return false;
    }

    opened_ = true;
    LOG_INFO("RocksDB: Successfully opened at %s", db_path_.c_str());
    return true;
}

void RocksDBAdapter::close() {
    if (opened_ && db_) {
        // RocksDB 建议手动 Delete 实例以确保刷盘
        delete db_;
        db_ = nullptr;
        opened_ = false;
        LOG_INFO("RocksDB: Closed safely.");
    }
}

std::string RocksDBAdapter::make_interval_key(const uint256_t& start, uint32_t len) {
    // 关键设计：将长度 len 格式化为 2 位数字，确保 Key 在 RocksDB 内部按长度有序排列
    // 格式如：I_16_0000... (128位熵区间)
    char buf[128];
    snprintf(buf, sizeof(buf), "%s%02u_%s", PREFIX_INTERVAL.c_str(), len, start.to_hex().c_str());
    return std::string(buf);
}

std::vector<WorkRange> RocksDBAdapter::load_all_intervals() {
    std::vector<WorkRange> result;
    if (!db_) {
        return result;
    }

    LOG_INFO("RocksDB: Scanning for stored intervals...");

    std::unique_ptr<rocksdb::Iterator> it(db_->NewIterator(rocksdb::ReadOptions()));

    // 只扫描以 "I_" 开头的区间 Key
    for (it->Seek(PREFIX_INTERVAL); it->Valid() && it->key().starts_with(PREFIX_INTERVAL); it->Next()) {
        try {
            std::string key_str = it->key().ToString();

            // 解析格式: I_LL_HHHH... (L=Len, H=HexStart)
            // 索引: 012345
            //       I_32_
            if (key_str.size() < 6) {
                continue;
            }

            uint32_t len = static_cast<uint32_t>(std::stoi(key_str.substr(2, 2)));
            std::string hex_start = key_str.substr(5);

            auto j = nlohmann::json::parse(it->value().ToString());

            WorkRange r;
            r.start = uint256_t::from_hex(hex_start);
            r.count = j.value("c", 0ULL);
            r.timestamp = j.value("t", 0ULL);
            r.entropy_len = len;

            result.push_back(r);
        } catch (const std::exception& e) {
            LOG_ERROR("RocksDB: Failed to parse key %s, error: %s", it->key().data(), e.what());
        }
    }

    LOG_INFO("RocksDB: Load complete. Found %zu records.", result.size());
    return result;
}

void RocksDBAdapter::apply_change_set(const DBChangeSet& changeset) {
    if (!db_) {
        return;
    }

    rocksdb::WriteBatch batch;

    // 1. 删除过时区间 (由于合并被吞噬的区间)
    for (const auto& item : changeset.intervals_to_remove) {
        batch.Delete(make_interval_key(item.first, item.second));
    }

    // 2. 写入新区间或合并后的区间
    for (const auto& r : changeset.intervals_to_put) {
        // 存储时仅保存 Count 和 Timestamp，Start 由 Key 携带
        nlohmann::json j;
        j["c"] = r.count;
        j["t"] = r.timestamp;
        batch.Put(make_interval_key(r.start, r.entropy_len), j.dump());
    }

    // 3. 应用元数据更新 (如 ETag)
    for (const auto& p : changeset.meta_updates) {
        batch.Put(PREFIX_META + p.first, p.second);
    }

    // 4. 原子执行提交
    rocksdb::WriteOptions wo;
    wo.disableWAL = false;  // 必须保留 WAL 保证宕机不丢数据

    rocksdb::Status s = db_->Write(wo, &batch);
    if (!s.ok()) {
        LOG_CRITICAL("RocksDB: WriteBatch failure! State may be inconsistent. Error: %s", s.ToString().c_str());
        throw std::runtime_error("Database write failure");
    }

    // 详细 Debug 日志记录变更详情
    if (!changeset.intervals_to_remove.empty() || !changeset.intervals_to_put.empty()) {
        LOG_DEBUG("RocksDB: Applied ChangeSet (Rem: %zu, Put: %zu, Meta: %zu)", changeset.intervals_to_remove.size(),
                  changeset.intervals_to_put.size(), changeset.meta_updates.size());
    }
}

std::string RocksDBAdapter::get_meta(const std::string& key) {
    if (!db_) {
        return "";
    }
    std::string val;
    rocksdb::Status s = db_->Get(rocksdb::ReadOptions(), PREFIX_META + key, &val);
    return s.ok() ? val : "";
}

void RocksDBAdapter::set_meta(const std::string& key, const std::string& value) {
    if (!db_) {
        return;
    }
    rocksdb::Status s = db_->Put(rocksdb::WriteOptions(), PREFIX_META + key, value);
    if (!s.ok()) {
        LOG_ERROR("RocksDB: Failed to set meta %s. Error: %s", key.c_str(), s.ToString().c_str());
    }
}

}  // namespace btc::state