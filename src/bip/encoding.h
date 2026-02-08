/**
 * @file encoding.h
 * @brief 比特币通用编码接口
 * @details
 * 目的：统一 Base58Check 和 Bech32 编码逻辑，供 Miner (GPU/CPU) 和 Analyzer (ETL) 复用。
 * 避免维护两套相似代码。
 *
 * @author htoonow
 */

#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "common/Base.h"

namespace btc::bip {

/**
 * @brief Base58Check 编码
 * @details 用于 Legacy P2PKH (1...) 和 P2SH (3...) 地址。
 *          流程: [Version] + [Payload] -> DoubleSHA256 -> Checksum -> Base58 Encode
 * 
 * @param version 地址前缀 (如 0x00 为 P2PKH, 0x05 为 P2SH)
 * @param payload 数据载荷 (通常是 Hash160, 20字节)
 * @param len 载荷长度
 * @return std::string 编码后的地址字符串
 */
std::string base58_encode_check(uint8_t version, const uint8_t* payload, size_t len);

/**
 * @brief Bech32 / Bech32m 编码
 * @details 用于 SegWit (bc1q...) 和 Taproot (bc1p...) 地址。
 *          流程: Payload -> 5-bit转换 -> Polymod Checksum -> Bech32 Charset
 * 
 * @param hrp Human Readable Part (通常为 "bc" for mainnet)
 * @param witness_version 见证版本: 0 (Bech32), 1~16 (Bech32m)
 * @param program Witness Program (20字节或32字节)
 * @param len Program 长度
 * @return std::string 编码后的地址字符串
 */
std::string bech32_encode(const char* hrp, int witness_version, const uint8_t* program, size_t len);

}  // namespace btc::bip