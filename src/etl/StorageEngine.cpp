/**
 * @file StorageEngine.cpp
 * @brief ETL 存储引擎实现
 * @details 配置 RocksDB 的高性能参数（BloomFilter, LZ4压缩, 大BlockCache）。
 */

#include "etl/StorageEngine.h"

#include <rocksdb/filter_policy.h>
#include <rocksdb/table.h>
#include <rocksdb/write_batch.h>

#include <chrono>
#include <iostream>
#include <stdexcept>

#include "common/LoggerDual.h"

namespace btc::storage {

const std::string CF_ADDRESS = "default";
const std::string CF_UTXO = "utxo";
const std::string CF_ORPHAN = "orphan";
const std::string CF_META = "metadata";

StorageEngine::StorageEngine() = default;

StorageEngine::~StorageEngine() {
    close();
}

void StorageEngine::open(const std::string& db_path, const StorageConfig& config) {
    rocksdb::Options options;
    options.create_if_missing = true;
    options.create_missing_column_families = true;

    // 性能优化配置
    options.max_background_jobs = config.max_background_jobs;
    options.write_buffer_size = config.write_buffer_size;
    options.max_write_buffer_number = 4;
    options.target_file_size_base = 128 * 1024 * 1024;
    options.level0_file_num_compaction_trigger = 4;
    options.compression = rocksdb::kLZ4Compression;

    // Block Based Table 配置
    rocksdb::BlockBasedTableOptions table_options;
    table_options.block_cache = rocksdb::NewLRUCache(config.block_cache_size);
    // 10 bits per key BloomFilter, 减少读放大
    table_options.filter_policy.reset(rocksdb::NewBloomFilterPolicy(10));
    options.table_factory.reset(rocksdb::NewBlockBasedTableFactory(table_options));

    // 定义列族
    std::vector<rocksdb::ColumnFamilyDescriptor> column_families;
    column_families.push_back({rocksdb::kDefaultColumnFamilyName, rocksdb::ColumnFamilyOptions(options)});
    column_families.push_back({CF_UTXO, rocksdb::ColumnFamilyOptions(options)});
    column_families.push_back({CF_ORPHAN, rocksdb::ColumnFamilyOptions(options)});
    column_families.push_back({CF_META, rocksdb::ColumnFamilyOptions(options)});

    std::vector<rocksdb::ColumnFamilyHandle*> handles;
    rocksdb::DB* db_ptr = nullptr;
    rocksdb::Status status = rocksdb::DB::Open(options, db_path, column_families, &handles, &db_ptr);

    if (!status.ok()) {
        throw std::runtime_error("RocksDB Open Failed: " + status.ToString());
    }

    db_.reset(db_ptr);
    cf_address_ = handles[0];
    cf_utxo_ = handles[1];
    cf_orphan_ = handles[2];
    cf_meta_ = handles[3];
    batch_ = std::make_unique<rocksdb::WriteBatch>();

    LOG_INFO("StorageEngine opened at: %s", db_path.c_str());
}

void StorageEngine::close() {
    if (db_) {
        auto start = std::chrono::steady_clock::now();

        // 必须先销毁 Handle，再销毁 DB
        db_->DestroyColumnFamilyHandle(cf_address_);
        cf_address_ = nullptr;
        db_->DestroyColumnFamilyHandle(cf_utxo_);
        cf_utxo_ = nullptr;
        db_->DestroyColumnFamilyHandle(cf_orphan_);
        cf_orphan_ = nullptr;
        db_->DestroyColumnFamilyHandle(cf_meta_);
        cf_meta_ = nullptr;

        db_.reset();

        auto ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        LOG_INFO("RocksDB safely closed. Duration: %lldms", (long long)ms);
    }
}

std::optional<AddressRecord> StorageEngine::get_address(const std::string& addr) {
    std::string val;
    rocksdb::Status s = db_->Get(rocksdb::ReadOptions(), cf_address_, addr, &val);
    if (s.ok()) {
        return AddressRecord::deserialize(val);
    }
    return std::nullopt;
}

std::optional<UTXORecord> StorageEngine::get_utxo(const std::string& key) {
    std::string val;
    rocksdb::Status s = db_->Get(rocksdb::ReadOptions(), cf_utxo_, key, &val);
    if (s.ok()) {
        return UTXORecord::deserialize(val);
    }
    return std::nullopt;
}

std::optional<std::string> StorageEngine::get_orphan(const std::string& key) {
    std::string val;
    rocksdb::Status s = db_->Get(rocksdb::ReadOptions(), cf_orphan_, key, &val);
    if (s.ok()) {
        return val;
    }
    return std::nullopt;
}

void StorageEngine::load_orphans(std::function<void(const std::string&, const std::string&)> callback) {
    std::unique_ptr<rocksdb::Iterator> it(db_->NewIterator(rocksdb::ReadOptions(), cf_orphan_));
    size_t count = 0;
    LOG_INFO("Loading orphans from disk...");

    for (it->SeekToFirst(); it->Valid(); it->Next()) {
        callback(it->key().ToString(), it->value().ToString());
        count++;
        if (count % 500000 == 0) {
            LOG_INFO("  - Loaded %zu orphans...", count);
        }
    }
    LOG_INFO("Orphan load complete: %zu", count);
}

ProgressState StorageEngine::get_progress() {
    std::string val;
    rocksdb::Status s = db_->Get(rocksdb::ReadOptions(), cf_meta_, "prog", &val);
    if (s.ok()) {
        return ProgressState::deserialize(val);
    }
    return {};
}

void StorageEngine::stage_address(const std::string& k, const AddressRecord& r) {
    batch_->Put(cf_address_, k, r.serialize());
}

void StorageEngine::stage_utxo(const std::string& k, const UTXORecord& r) {
    batch_->Put(cf_utxo_, k, r.serialize());
}

void StorageEngine::stage_remove_utxo(const std::string& k) {
    batch_->Delete(cf_utxo_, k);
}

void StorageEngine::stage_orphan(const std::string& k, const std::string& v) {
    batch_->Put(cf_orphan_, k, v);
}

void StorageEngine::stage_remove_orphan(const std::string& k) {
    batch_->Delete(cf_orphan_, k);
}

void StorageEngine::stage_progress(const ProgressState& s) {
    batch_->Put(cf_meta_, "prog", s.serialize());
}

void StorageEngine::commit_batch() {
    if (!db_ || batch_->Count() == 0) {
        return;
    }
    rocksdb::WriteOptions wo;
    wo.disableWAL = false;  // 确保数据安全性
    rocksdb::Status s = db_->Write(wo, batch_.get());
    if (!s.ok()) {
        throw std::runtime_error("RocksDB Commit Failed: " + s.ToString());
    }
    batch_->Clear();
}

size_t StorageEngine::batch_count() const {
    return batch_->Count();
}

std::unique_ptr<rocksdb::Iterator> StorageEngine::get_address_iterator() {
    return std::unique_ptr<rocksdb::Iterator>(db_->NewIterator(rocksdb::ReadOptions(), cf_address_));
}
}  // namespace btc::storage