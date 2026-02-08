/**
 * @file Types.h
 * @brief ETL 模块核心数据结构
 * @details 
 * 定义了 ETL 流程中用于 RocksDB 存储和内存处理的数据结构。
 * 包含序列化与反序列化方法。
 */

#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace btc {

/**
 * @brief 解析进度状态 (Progress State)
 * @details 记录 Block 解析器当前的文件位置、高度和哈希，用于断点续传。
 *          Key: "prog" (in Meta CF)
 */
struct ProgressState {
    uint32_t file_index{0};                      ///< 当前 blkXXXXX.dat 的索引
    uint64_t file_offset{0};                     ///< 文件内偏移量
    uint32_t block_height{0};                    ///< 当前区块高度
    std::array<uint8_t, 32> last_block_hash{0};  ///< 最新区块哈希

    std::string serialize() const;
    static ProgressState deserialize(const std::string& data);
};

/**
 * @brief 地址汇总记录 (Address Record)
 * @details 存储在 RocksDB Default CF 中。
 *          Key: Address String
 */
struct AddressRecord {
    uint64_t balance{0};         ///< 当前余额 (Sats)
    uint64_t last_timestamp{0};  ///< 最后一次变动时间
    uint32_t block_height{0};    ///< 最后一次变动高度
    bool is_pruned{false};       ///< 是否已被剪枝 (余额为0且久未活跃)

    std::string serialize() const;
    static AddressRecord deserialize(const std::string_view& data);
};

namespace storage {

/**
 * @brief UTXO 记录 (Unspent Transaction Output)
 * @details 存储在 RocksDB UTXO CF 中。
 *          Key: 'u' + TxHash(32) + Index(4)
 */
struct UTXORecord {
    uint64_t value{0};    ///< UTXO 金额
    std::string address;  ///< 所属地址 (变长字符串)

    std::string serialize() const;
    static std::optional<UTXORecord> deserialize(const std::string& data);
};

}  // namespace storage
}  // namespace btc