/**
 * @file BitcoinCompression.h
 * @brief 比特币 Chainstate 数据解压缩算法
 * @details 
 * 移植自 Bitcoin Core 的 compressor.cpp。
 * 用于处理 LevelDB 中存储的 VarInt (Base-128)、压缩金额 (x*10^n) 和压缩脚本 (Special Scripts)。
 *
 * @author htoonow
 */

#pragma once
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

namespace btc::etl {

/**
 * @brief 解码 Base-128 VarInt (Variable Length Quantity)
 * @details 
 * 用于解析 LevelDB Key 中的 Index 和 Value 中的 Code/Amount。
 * 不同于 Block 序列化中的 CompactSize (VarInt)，这里采用大端序 VLQ：
 * 每个字节低7位是数据，最高位(0x80)是继续标志。
 * 
 * @param data [in/out] 数据视图，调用后会自动推进偏移量
 * @return 解码后的 uint64_t
 */
uint64_t DecodeVarInt(std::span<const uint8_t>& data);

/**
 * @brief 解压金额 (Sats)
 * @details 
 * Bitcoin Core 使用特殊的压缩算法存储金额：
 * n = (x * 10^e)
 * 压缩格式: 1 + 10*(9*n + d - 1) + e  (大概逻辑，具体见实现)
 * 解压逻辑: 反向计算基数和指数。
 * 
 * @param x 读取到的 VarInt 数值
 * @return 真实金额 (Satoshis)
 */
uint64_t DecompressAmount(uint64_t x);

/**
 * @brief 解压脚本 (ScriptPubKey)
 * @details 
 * Bitcoin Core 将常见的脚本类型（P2PKH, P2SH, P2PK, SegWit）压缩为特殊前缀。
 * - 0x00: P2PKH (20 bytes hash)
 * - 0x01: P2SH (20 bytes hash)
 * - 0x02/0x03: P2PK (33 bytes compressed pubkey)
 * - 0x04/0x05: P2WPKH / P2WSH
 * - >= 0x06: 原始脚本 (长度 = val - 6)
 * 
 * @param data [in/out] 数据视图 (指向 Value 中 Amount 之后的部分)
 * @return 完整的 ScriptPubKey 字节序列
 */
std::vector<uint8_t> DecompressScript(std::span<const uint8_t>& data);

}  // namespace btc::etl