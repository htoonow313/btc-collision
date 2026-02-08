/**
 * @file QueryEngine.h
 * @brief ETL 查询导出引擎
 * @details 
 * 提供从 RocksDB 导出数据的功能。支持：
 * 1. 按余额/时间过滤。
 * 2. 导出为 JSON (可读性好)。
 * 3. 导出为 Binary (供 Miner 加载)。
 *
 * @author htoonow
 */

#pragma once
#include <string>

#include "etl/StorageEngine.h"

namespace btc::query {

struct QueryParams {
    uint64_t min_balance = 0;      ///< 最小余额过滤 (Sats)
    uint64_t min_timestamp = 0;    ///< 最小活跃时间过滤
    std::string json_output_path;  ///< JSON 导出路径 (可选)
    std::string bin_output_path;   ///< 二进制导出路径 (可选)
};

class QueryEngine {
public:
    explicit QueryEngine(storage::StorageEngine& db);

    /**
     * @brief 执行查询并导出
     * @details 遍历 RocksDB 默认列族，应用过滤条件，写入文件。
     */
    void execute(const QueryParams& params);

private:
    std::string format_time(uint64_t ts);
    storage::StorageEngine& db_;
};
}  // namespace btc::query