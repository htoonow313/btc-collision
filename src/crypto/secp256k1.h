/**
 * @file secp256k1.h
 * @brief Secp256k1 椭圆曲线算法库 (CUDA Optimized)
 * @details
 * 实现了基于预计算表的高性能 ECC 运算。
 * 支持：私钥转公钥、公钥压缩、标量加法 (Scalar Add)、私钥取反。
 * 核心逻辑支持 Host 和 Device 端执行。
 *
 * @author htoonow
 */

#pragma once
#include "common/Types.h"

namespace secp256k1 {

/**
 * @brief 初始化预计算表 (Windowed Method)
 * @details 在 Host 端生成 64KB 的预计算表，并拷贝至 GPU Constant/Global Memory。
 *          必须在启动 Kernel 前调用。
 */
void init();

/**
 * @brief 清理 Host 端资源
 */
void cleanup();

/**
 * @brief 生成公钥 (P = k * G)
 * @param priv_key [in] 256位私钥
 * @param pub_key  [out] 结果公钥 (Jacobian 坐标)
 */
HOST_DEVICE void generate_public_key(const uint256_t& priv_key, secp256k1_point_t& pub_key);

/**
 * @brief 序列化并压缩公钥 (33 字节)
 * @param pub [in] 公钥点
 * @param out [out] 33字节缓冲区 (02/03 + X)
 */
HOST_DEVICE void serialize_pubkey_compressed(const secp256k1_point_t& pub, uint8_t* out);

/**
 * @brief 标量加法 (Scalar Addition mod N)
 * @details 用于 BIP32 派生中的私钥推导: child = (parent + tweak) mod n
 * @param a [in/out] 第一个标量，结果存回此处
 * @param b [in] 第二个标量
 */
HOST_DEVICE void scalar_add(uint256_t& a, const uint256_t& b);

/**
 * @brief 私钥取反 (Negate mod N)
 * @details 用于 Taproot 中的 Even-Y 调整: k = N - k
 * @param key [in/out] 私钥
 */
HOST_DEVICE void negate_private_key(uint256_t& key);

}  // namespace secp256k1