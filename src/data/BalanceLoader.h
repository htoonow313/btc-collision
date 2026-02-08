/**
 * @file BalanceLoader.h
 * @brief 余额数据加载器接口
 * @details 提供从二进制文件 (.bin) 或 JSON 文件加载数据到 BloomFilter 和 BalanceDatabase 的静态方法。
 *
 * @author htoonow
 */

#pragma once
#include <memory>
#include <string>

#include "data/BalanceDatabase.h"
#include "data/BloomFilter.cuh"

namespace btc::data {

/**
 * @brief 加载结果包
 */
struct LoadResult {
    std::shared_ptr<BloomFilter> bloom_filter;
    std::shared_ptr<BalanceDatabase> balance_db;
};

class BalanceLoader {
public:
    /**
     * @brief 统一加载接口 (智能判断文件类型)
     * @param data_file 数据源文件路径
     * @param bloom_cache_file 布隆过滤器缓存路径 (若存在则直接加载，加速启动)
     * @param estimated_items 预估数据量 (用于初始化)
     * @param fp_rate 布隆过滤器误报率
     * @return LoadResult 包含加载好的过滤器和数据库
     */
    static LoadResult load_all(const std::string& data_file, const std::string& bloom_cache_file,
                               size_t estimated_items = 50000000, double fp_rate = 0.0001);

private:
    /**
     * @brief 二进制加载 (High Performance)
     * @details 使用自定义的紧凑二进制格式 (BTCANA magic header)
     */
    static void build_from_bin(const std::string& bin_file, std::shared_ptr<BloomFilter> bf,
                               std::shared_ptr<BalanceDatabase> db);

    /**
     * @brief JSON 加载 (Compatibility)
     * @details 使用 SAX 解析器流式读取，避免内存暴涨
     */
    static void build_from_json(const std::string& json_file, std::shared_ptr<BloomFilter> bf,
                                std::shared_ptr<BalanceDatabase> db);
};

}  // namespace btc::data