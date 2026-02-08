/**
 * @file Types.h
 * @brief 全局基础数据类型定义
 * @details 
 * 1. 增强了 uint256_t 的大数算术运算（加法、减法、全量比较），支持区间逻辑计算。
 * 2. 扩展了 WorkRange 结构，引入 entropy_len 以支持多长度熵空间的物理隔离。
 * 3. 严格遵循 Google C++ Style Guide 和 C++20 标准。
 * 
 * @author htoonow
 * @date 2026-02-04
 */

#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <nlohmann/json.hpp>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "common/Base.h"

// ==========================================
// 比特币地址类型常量 (BIP Purpose)
// ==========================================
// 使用 constexpr 确保在 Host 和 Device 端都可用作编译期常量
constexpr uint32_t BTC_TYPE_P2PKH = 44;    ///< Legacy P2PKH (1...)
constexpr uint32_t BTC_TYPE_SEGWIT = 84;   ///< Native SegWit P2WPKH (bc1q...)
constexpr uint32_t BTC_TYPE_TAPROOT = 86;  ///< Taproot P2TR (bc1p...)

// ==========================================
// 基础数据结构
// ==========================================

/**
 * @brief 256位大整数 (Fixed size 256-bit integer)
 * @details 
 * 内存布局为 Big Endian (v[0] 是最高位)，与比特币协议一致。
 * 必须 16 字节对齐以支持 CUDA 向量化加载和高性能算术。
 */
struct alignas(16) uint256_t {
    uint32_t v[8];  // Big Endian: v[0] is most significant

    /**
     * @brief 将所有位清零
     */
    HOST_DEVICE void set_zero() {
        for (int i = 0; i < 8; ++i) {
            v[i] = 0;
        }
    }

    /**
     * @brief 转换为十六进制字符串 (Host Only)
     */
    std::string to_hex() const {
        std::stringstream ss;
        ss << std::hex << std::setfill('0');
        for (int i = 0; i < 8; ++i) {
            ss << std::setw(8) << v[i];
        }
        return ss.str();
    }

    /**
     * @brief 从十六进制字符串解析 (Host Only)
     * @param hex 0x前缀可选的十六进制字符串
     */
    static uint256_t from_hex(const std::string& hex) {
        uint256_t res;
        res.set_zero();
        std::string s = hex;
        // 处理 0x 前缀
        if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
            s = s.substr(2);
        }
        // 截断超长字符串或补齐前导零
        if (s.length() > 64) {
            s = s.substr(s.length() - 64);
        } else if (s.length() < 64) {
            s = std::string(64 - s.length(), '0') + s;
        }

        for (int i = 0; i < 8; ++i) {
            std::string part = s.substr(i * 8, 8);
            res.v[i] = (uint32_t)std::strtoul(part.c_str(), nullptr, 16);
        }
        return res;
    }

    // --- 比较操作符 ---

    bool operator<(const uint256_t& other) const {
        for (int i = 0; i < 8; ++i) {
            if (v[i] < other.v[i]) {
                return true;
            }
            if (v[i] > other.v[i]) {
                return false;
            }
        }
        return false;
    }

    bool operator>(const uint256_t& other) const {
        return other < *this;
    }
    bool operator<=(const uint256_t& other) const {
        return !(*this > other);
    }
    bool operator>=(const uint256_t& other) const {
        return !(*this < other);
    }
    bool operator==(const uint256_t& other) const {
        for (int i = 0; i < 8; ++i) {
            if (v[i] != other.v[i]) {
                return false;
            }
        }
        return true;
    }
    bool operator!=(const uint256_t& other) const {
        return !(*this == other);
    }

    // --- 算术操作符 (区间合并核心) ---

    /**
     * @brief 256位大数加法 (mod 2^256)
     */
    uint256_t operator+(const uint256_t& other) const {
        uint256_t res;
        uint64_t carry = 0;
        // 从低位 (index 7) 向高位 (index 0) 逐个 word 相加
        for (int i = 7; i >= 0; --i) {
            uint64_t sum = (uint64_t)v[i] + other.v[i] + carry;
            res.v[i] = (uint32_t)sum;
            carry = sum >> 32;
        }
        return res;
    }

    /**
     * @brief 高性能加法（加一个 64 位整数）
     * @details 主要用于区间末端计算：end = start + count
     */
    uint256_t add(uint64_t val) const {
        uint256_t res = *this;
        uint64_t carry = val;
        for (int i = 7; i >= 0 && carry > 0; --i) {
            uint64_t sum = (uint64_t)res.v[i] + carry;
            res.v[i] = (uint32_t)sum;
            carry = sum >> 32;
        }
        return res;
    }

    /**
     * @brief 256位大数减法
     * @details 注意：由于区间合并逻辑保证 end > start，此处不处理负数结果（回绕处理）。
     */
    uint256_t operator-(const uint256_t& other) const {
        uint256_t res;
        int64_t borrow = 0;
        for (int i = 7; i >= 0; --i) {
            int64_t diff = (int64_t)v[i] - other.v[i] - borrow;
            if (diff < 0) {
                diff += 0x100000000ULL;  // 借位 2^32
                borrow = 1;
            } else {
                borrow = 0;
            }
            res.v[i] = (uint32_t)diff;
        }
        return res;
    }

    /**
     * @brief 将低 64 位转换为整数
     * @details 用于计算区间内包含的 ID 数量 (count)。
     */
    uint64_t to_u64() const {
        return ((uint64_t)v[6] << 32) | v[7];
    }
};

/**
 * @brief Secp256k1 雅可比坐标点 (Jacobian Point)
 */
struct alignas(16) secp256k1_point_t {
    uint256_t x;
    uint256_t y;
    uint256_t z;
};

/**
 * @brief Secp256k1 仿射坐标点 (Affine Point)
 */
struct alignas(16) SecpAffine {
    uint256_t x;
    uint256_t y;
};

// ==========================================
// 业务实体结构
// ==========================================

/**
 * @brief 工作区间 (Work Range)
 * @details 描述一段连续的熵空间，支持不同长度的熵隔离。
 * 范围表示为：[start, start + count) 左闭右开。
 */
struct WorkRange {
    uint256_t start;            ///< 起始熵
    uint64_t count;             ///< 包含的钱包数量
    uint64_t timestamp;         ///< 完成时间戳 (Unix epoch)
    uint32_t entropy_len = 32;  ///< 熵长度 (字节)：16, 20, 24, 28, 32, 默认设为 32，防止未初始化导致的逻辑隔离失效<

    /**
     * @brief 计算区间的结束点 (开区间边界)
     */
    uint256_t end() const {
        return start.add(count);
    }

    /**
     * @brief 检查两个区间是否重叠或邻接（同长度前提下）
     */
    bool can_merge_with(const WorkRange& other) const {
        if (entropy_len != other.entropy_len) {
            return false;
        }
        // [S1, E1) 和 [S2, E2)
        // 邻接或重叠条件：S1 <= E2 且 S2 <= E1
        return (start <= other.end()) && (other.start <= end());
    }

    /**
     * @brief JSON 序列化 (用于 OSS/RocksDB 存储)
     */
    nlohmann::json to_json() const {
        return {{"s", start.to_hex()}, {"c", count}, {"t", timestamp}, {"l", entropy_len}};
    }

    /**
     * @brief JSON 反序列化
     */
    static WorkRange from_json(const nlohmann::json& j) {
        WorkRange r;
        r.start = uint256_t::from_hex(j.value("s", "00"));
        r.count = j.value("c", 0ULL);
        r.timestamp = j.value("t", 0ULL);
        r.entropy_len = j.value("l", 32U);  // 默认 32 字节以兼容旧数据
        return r;
    }
};

/**
 * @brief GPU 内核命中结果
 */
struct alignas(16) KernelHit {
    uint256_t seed_entropy;  ///< 命中的原始熵
    uint32_t wallet_idx;     ///< 批次内的偏移索引
    uint32_t offset;         ///< 派生路径偏移 (0-99)
    uint8_t hash160[20];     ///< 命中的地址哈希
    uint32_t type;           ///< 地址类型 (BTC_TYPE_*)
};

/**
 * @brief GPU 结果缓冲区头部
 */
struct DeviceResultBuffer {
    uint32_t count;
    uint32_t max_capacity;
};

/**
 * @brief GPU Kernel 输出的调试信息
 * @details 用于回传生成的第一个地址公钥和校验和，验证逻辑正确性。
 */
struct alignas(16) WalletKernelOutput {
    uint8_t p2pkh_first[33];
    uint8_t p2pkh_checksum[33];
#ifdef BTC_GEN_SEGWIT
    uint8_t segwit_first[33];
    uint8_t segwit_checksum[33];
#endif
#ifdef BTC_GEN_TAPROOT
    uint8_t taproot_first[32];
    uint8_t taproot_checksum[32];
#endif
};

// ==========================================
// 辅助函数
// ==========================================

/**
 * @brief 十六进制字符串转字节向量
 */
static inline std::vector<uint8_t> hex_to_bytes(const std::string& hex) {
    std::vector<uint8_t> bytes;
    std::string clean_hex = hex;
    if (hex.size() >= 2 && hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X')) {
        clean_hex = hex.substr(2);
    }
    if (clean_hex.length() % 2 != 0) {
        clean_hex = "0" + clean_hex;
    }
    for (unsigned int i = 0; i < clean_hex.length(); i += 2) {
        std::string byteString = clean_hex.substr(i, 2);
        uint8_t byte = (uint8_t)strtol(byteString.c_str(), nullptr, 16);
        bytes.push_back(byte);
    }
    return bytes;
}

/**
 * @brief 字节数组转十六进制字符串
 */
static inline std::string bytes_to_hex(const uint8_t* data, size_t len) {
    std::stringstream ss;
    ss << std::hex << std::setfill('0');
    for (size_t i = 0; i < len; ++i) {
        ss << std::setw(2) << (int)data[i];
    }
    return ss.str();
}