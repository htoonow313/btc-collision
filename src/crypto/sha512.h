/**
 * @file sha512.h
 * @brief SHA-512 哈希算法声明
 * @details
 * 定义了 64位 字长的 SHA-512 算法接口。
 * 主要用于 BIP-32 (HD Wallet) 的主种子生成 (HMAC-SHA512)。
 *
 * @author htoonow
 */

#pragma once
#include <cstddef>
#include <cstdint>

#include "common/Base.h"

/**
 * @brief SHA-512 上下文结构
 */
class Sha512 {
public:
    HOST_DEVICE Sha512();

    /**
     * @brief 初始化上下文
     * @details 设置 IV (Initial Vector) 和 长度计数器
     */
    HOST_DEVICE void init();

    /**
     * @brief 更新哈希状态
     * @param data 输入数据
     * @param len 长度
     */
    HOST_DEVICE void update(const uint8_t* data, size_t len);

    /**
     * @brief 结束计算并输出结果
     * @param hash 输出缓冲区 (64 字节)
     */
    HOST_DEVICE void final(uint8_t* hash);

    /**
     * @brief 静态辅助函数：计算单次 SHA-512
     */
    HOST_DEVICE static void hash(const uint8_t* data, size_t len, uint8_t* out);

    /**
     * @brief 静态辅助函数：计算 HMAC-SHA512
     * @details 用于 BIP-32 种子派生 (Key="Bitcoin seed")
     * @param key 密钥
     * @param key_len 密钥长度
     * @param data 消息数据
     * @param data_len 消息长度
     * @param out 输出缓冲区 (64 字节)
     */
    HOST_DEVICE static void hmac(const uint8_t* key, size_t key_len, const uint8_t* data, size_t data_len,
                                 uint8_t* out);

public:
    uint64_t state[8];               ///< 8个 64位状态字 (H0~H7)
    alignas(8) uint8_t buffer[128];  ///< 128字节 消息块缓冲区 (SHA-512 Block Size)
    uint64_t count[2];               ///< 长度计数器 [0]低64位, [1]高64位 (实际上 SHA512 用 128位 记录 bit 长度)

    /**
     * @brief 核心压缩函数 (Block Transform)
     */
    HOST_DEVICE void transform(const uint8_t* block);
};