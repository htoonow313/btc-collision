/**
 * @file BalanceDatabase.h
 * @brief 高性能内存余额数据库
 * @details 
 * 使用排序数组 (Sorted Array) 存储 Hash160 -> Balance 映射，支持 O(log N) 二分查找。
 * 相比 `std::map` 或 `std::unordered_map`，这种结构极大减少了内存开销（无指针、无节点头）。
 * 1亿条数据仅需约 2.8GB 内存 (28 bytes * 10^8)。
 *
 * @author htoonow
 */

#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <numeric>
#include <optional>
#include <string>
#include <vector>

#include "common/LoggerDual.h"

namespace btc::data {

/**
 * @brief 20字节 Hash160 包装器
 * @details 提供比较操作符以支持 std::sort 和 std::lower_bound。
 */
struct Hash160 {
    uint8_t data[20];

    bool operator<(const Hash160& other) const {
        return std::memcmp(data, other.data, 20) < 0;
    }
    bool operator==(const Hash160& other) const {
        return std::memcmp(data, other.data, 20) == 0;
    }
};

class BalanceDatabase {
public:
    /**
     * @brief 预分配内存
     * @param size 预计条目数
     */
    void reserve(size_t size) {
        keys_.reserve(size);
        values_.reserve(size);
    }

    /**
     * @brief 添加数据
     * @details 注意：添加顺序不限，但在查询前必须调用 finalize() 进行排序。
     */
    void add(const uint8_t* hash160, uint64_t balance) {
        Hash160 h;
        std::memcpy(h.data, hash160, 20);
        keys_.push_back(h);
        values_.push_back(balance);
    }

    /**
     * @brief 构建索引 (排序)
     * @details 
     * 采用 Structure of Arrays (SoA) 布局，keys_ 和 values_ 分开存储。
     * 为了保持关联性，先生成索引排列 p，对 p 排序，然后重组两个数组。
     */
    void finalize() {
        if (keys_.empty()) {
            return;
        }

        LOG_INFO("Sorting BalanceDatabase (%zu items)...", keys_.size());

        // 1. 创建索引置换数组
        std::vector<size_t> p(keys_.size());
        std::iota(p.begin(), p.end(), 0);

        // 2. 对索引进行排序 (比较 keys_)
        std::sort(p.begin(), p.end(), [&](size_t i, size_t j) {
            return keys_[i] < keys_[j];
        });

        // 3. 根据索引重组数据 (物理排序以提高缓存局部性)
        std::vector<Hash160> sorted_keys;
        std::vector<uint64_t> sorted_values;
        sorted_keys.reserve(keys_.size());
        sorted_values.reserve(keys_.size());

        for (size_t i : p) {
            sorted_keys.push_back(keys_[i]);
            sorted_values.push_back(values_[i]);
        }

        keys_ = std::move(sorted_keys);
        values_ = std::move(sorted_values);

        LOG_INFO("BalanceDatabase finalized. RAM Usage: ~%.2f MB", (double)(keys_.size() * 28) / (1024.0 * 1024.0));
    }

    /**
     * @brief 查询余额 (Hash160 -> Balance)
     * @param hash160 目标地址哈希
     * @return std::optional<uint64_t> 余额 (若存在)
     */
    std::optional<uint64_t> query(const uint8_t* hash160) const {
        Hash160 target;
        std::memcpy(target.data, hash160, 20);

        // 二分查找
        auto it = std::lower_bound(keys_.begin(), keys_.end(), target);

        // 检查是否精确匹配
        if (it != keys_.end() && *it == target) {
            size_t idx = std::distance(keys_.begin(), it);
            return values_[idx];
        }
        return std::nullopt;
    }

    size_t size() const {
        return keys_.size();
    }

private:
    std::vector<Hash160> keys_;     ///< 键数组 (20 bytes per item)
    std::vector<uint64_t> values_;  ///< 值数组 (8 bytes per item)
};

}  // namespace btc::data