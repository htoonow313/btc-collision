/**
 * @file sha256.h
 * @brief SHA-256 哈希算法声明
 * @details
 * 定义了 SHA-256 的状态上下文和核心接口。
 * 支持 Host 和 Device 双端调用。
 *
 * @author htoonow
 */

#pragma once
#include <cstddef>
#include <cstdint>

#include "common/Base.h"

/**
 * @brief SHA-256 上下文结构
 */
class Sha256 {
public:
    HOST_DEVICE Sha256();

    /**
     * @brief 初始化上下文
     * @details 重置状态向量 IV 和 长度计数器
     */
    HOST_DEVICE void init();

    /**
     * @brief 更新哈希状态 (流式输入)
     * @param data 输入数据指针
     * @param len 输入数据长度 (字节)
     */
    HOST_DEVICE void update(const uint8_t* data, size_t len);

    /**
     * @brief 结束哈希计算并输出结果
     * @param hash 输出的 32 字节哈希值
     */
    HOST_DEVICE void final(uint8_t* hash);

    /**
     * @brief 静态辅助函数：计算单次哈希
     * @param data 输入数据
     * @param len 长度
     * @param out 输出 (32字节)
     */
    HOST_DEVICE static void hash(const uint8_t* data, size_t len, uint8_t* out);

    /**
     * @brief 静态辅助函数：计算双重哈希 (Double SHA256)
     * @details 比特币协议中常用的 hash256(x) = sha256(sha256(x))
     * @param data 输入数据
     * @param len 长度
     * @param out 输出 (32字节)
     */
    HOST_DEVICE static void double_hash(const uint8_t* data, size_t len, uint8_t* out);

private:
    uint32_t state[8];   ///< H0 ~ H7 状态向量
    uint8_t buffer[64];  ///< 64字节 消息块缓冲区
    uint32_t bitlen[2];  ///< 消息总长度 (bit) [0]低32位, [1]高32位

    /**
     * @brief 核心压缩函数 (Block Transform)
     * @details 处理 64 字节的块，更新状态向量
     */
    HOST_DEVICE void transform(const uint8_t* data);
};