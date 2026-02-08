/**
 * @file Utils.h
 * @brief ETL 通用工具函数
 * @details 
 * 提供流式数据读取 (SpanReader)、内存监控、日志初始化以及 UTXOKey 定义。
 * 移除了对 OpenSSL 的直接依赖，改用内部 Sha256 类。
 *
 * @author htoonow
 */

#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

// 前置声明，避免循环依赖或过度包含
class Sha256;

namespace btc::utils {

/**
 * @brief 初始化 ETL 日志系统
 * @param log_dir 日志目录
 */
void init_logging(const std::string& log_dir);

/**
 * @brief 获取当前时间戳字符串
 */
std::string get_timestamp();

/**
 * @brief 将字节数组转换为 Hex 字符串
 */
std::string to_hex(std::span<const uint8_t> data);

/**
 * @brief 获取当前进程的物理内存使用量 (RSS)
 * @return 字节数
 */
size_t get_memory_usage_rss();

/**
 * @brief UTXO 唯一键
 * @details Hash(32) + Index(4)
 */
struct UTXOKey {
    uint8_t hash[32];
    uint32_t index;

    bool operator==(const UTXOKey& other) const;

    // 转为 RocksDB Key 字符串
    std::string to_db_key() const;
};

/**
 * @brief 内存数据流读取器 (Zero-Copy)
 * @details 封装对 std::span 的读取操作，支持 VarInt 解码。
 */
class SpanReader {
public:
    SpanReader(std::span<const uint8_t> data);

    size_t remaining() const;
    const uint8_t* current_ptr() const;
    size_t get_pos() const;

    // 调试辅助：打印当前位置的 Hex
    void dump_hex(size_t len) const;

    // 搜索魔数
    bool seek_to_magic(uint32_t magic);

    // 预读
    uint32_t peek_u32() const;
    uint8_t peek() const;

    void skip(size_t n);
    void reset_pos(const uint8_t* p);

    /**
     * @brief 读取基础类型 (POD)
     */
    template <typename T>
    T read() {
        if (remaining() < sizeof(T)) {
            throw std::runtime_error("Buffer underrun");
        }
        T v;
        std::memcpy(&v, &data_[pos_], sizeof(T));
        pos_ += sizeof(T);
        return v;
    }

    /**
     * @brief 读取 N 字节 (返回 Span, Zero-Copy)
     */
    std::span<const uint8_t> read_bytes(size_t n);

    /**
     * @brief 读取比特币 VarInt (Variable Length Integer)
     * @details < 0xFD: 1 byte; 0xFD: 3 bytes; 0xFE: 5 bytes; 0xFF: 9 bytes
     */
    uint64_t read_varint();

    /**
     * @brief 读取 VarInt 并更新哈希上下文
     * @param ctx 内部 Sha256 实例指针
     */
    uint64_t read_varint_and_hash_size(Sha256* ctx);

private:
    std::span<const uint8_t> data_;
    size_t pos_;
};

}  // namespace btc::utils

// 特化 std::hash 以支持 unordered_map<UTXOKey>
namespace std {
template <>
struct hash<btc::utils::UTXOKey> {
    size_t operator()(const btc::utils::UTXOKey& k) const {
        // 简单哈希策略：取 TxHash 的前几个字节与 Index 异或
        size_t h;
        std::memcpy(&h, k.hash, sizeof(size_t));
        return h ^ (static_cast<size_t>(k.index) << 32);
    }
};
}  // namespace std