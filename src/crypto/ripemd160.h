/**
 * @file ripemd160.h
 * @brief RIPEMD-160 哈希算法声明
 * @details
 * 比特币地址生成中用于生成 Hash160 (RIPEMD160(SHA256(K)))。
 * 输出为 20 字节。
 *
 * @author htoonow
 */

#pragma once
#include <cstddef>
#include <cstdint>

#include "common/Base.h"

class Ripemd160 {
public:
    HOST_DEVICE Ripemd160();

    /**
     * @brief 初始化上下文
     */
    HOST_DEVICE void init();

    /**
     * @brief 更新哈希状态
     */
    HOST_DEVICE void update(const uint8_t* data, size_t len);

    /**
     * @brief 结束计算并输出 20 字节哈希
     */
    HOST_DEVICE void final(uint8_t* hash);

    /**
     * @brief 静态辅助函数
     */
    HOST_DEVICE static void hash(const uint8_t* data, size_t len, uint8_t* out);

private:
    uint32_t state[5];   ///< 5个 32位状态字 (共 160 bits)
    uint8_t buffer[64];  ///< 消息缓冲区
    uint64_t count;      ///< 已处理字节数

    /**
     * @brief 核心压缩函数
     * @details 使用双路并行计算（Left Line & Right Line）并合并结果
     */
    HOST_DEVICE void transform(const uint8_t* block);
};