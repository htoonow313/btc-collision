/**
 * @file QueryEngine.cpp
 * @brief 查询引擎实现
 * @details 移除了 fmt 依赖，使用标准 IO 流进行 JSON 构造。
 */

#include "etl/QueryEngine.h"

#include <cstdio>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>

#include "common/LoggerDual.h"  // [Refactor] 替换 Logger.h
#include "etl/BitcoinDataFormat.h"

namespace btc::query {

QueryEngine::QueryEngine(storage::StorageEngine& db) : db_(db) {
}

void QueryEngine::execute(const QueryParams& params) {
    auto it = db_.get_address_iterator();

    std::ofstream json_ofs;
    bool export_json = !params.json_output_path.empty();
    if (export_json) {
        json_ofs.open(params.json_output_path);
        if (!json_ofs) {
            throw std::runtime_error("Cannot open JSON output file");
        }
        json_ofs << "[\n";
    }

    std::unique_ptr<btc_export::Writer> bin_writer;
    bool export_bin = !params.bin_output_path.empty();
    if (export_bin) {
        bin_writer = std::make_unique<btc_export::Writer>(params.bin_output_path);
    }

    size_t count = 0;
    size_t valid_hits = 0;
    bool first_json_entry = true;

    LOG_INFO("Scanning RocksDB Address CF... Filter: MinBal=%llu, MinTime=%llu", (unsigned long long)params.min_balance,
             (unsigned long long)params.min_timestamp);

    for (it->SeekToFirst(); it->Valid(); it->Next()) {
        std::string key = it->key().ToString();
        std::string val = it->value().ToString();

        // 过滤非地址数据 (如 Metadata "prog")
        if (key == "prog" || val.size() < 21) {
            continue;
        }

        auto record = btc::AddressRecord::deserialize(val);
        if (record.balance < params.min_balance) {
            continue;
        }
        if (record.last_timestamp < params.min_timestamp) {
            continue;
        }

        valid_hits++;

        // 导出 JSON (手动格式化以移除 fmt 依赖)
        if (export_json) {
            if (!first_json_entry) {
                json_ofs << ",\n";
            }

            // 使用 snprintf 格式化每一行
            // buffer size: address(64) + balance(20) + height(10) + time(20) + other json chars ~ 200
            char buf[256];
            std::string time_str = format_time(record.last_timestamp);

            snprintf(
                buf, sizeof(buf),
                "  { \"address\": \"%s\", \"balance\": %llu, \"height\": %u, \"last_time\": \"%s\", \"pruned\": %s }",
                key.c_str(), (unsigned long long)record.balance, record.block_height, time_str.c_str(),
                record.is_pruned ? "true" : "false");

            json_ofs << buf;
            first_json_entry = false;
        }

        // 导出 Binary
        if (export_bin) {
            btc_export::Record bin_rec(key, record.balance, record.last_timestamp);
            bin_writer->append(bin_rec);
        }

        count++;
        if (count % 200000 == 0) {
            LOG_INFO("  - Scanned: %zu, Hits: %zu", count, valid_hits);
        }
    }

    if (export_json) {
        json_ofs << "\n]\n";
        json_ofs.close();
    }
    if (export_bin) {
        bin_writer->close();
    }

    LOG_INFO("Query Complete. Total: %zu, Hits: %zu", count, valid_hits);
}

std::string QueryEngine::format_time(uint64_t ts) {
    if (ts == 0) {
        return "N/A";
    }
    std::time_t t = static_cast<std::time_t>(ts);
    std::tm tm_buf{};
#if defined(_MSC_VER)
    localtime_s(&tm_buf, &t);
#else
    localtime_r(&t, &tm_buf);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_buf);
    return std::string(buf);
}
}  // namespace btc::query