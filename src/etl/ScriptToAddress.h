/**
 * @file ScriptToAddress.h
 * @brief 比特币脚本到地址转换工具
 * @details 
 * 提供从 ScriptPubKey 字节序列派生标准地址字符串的通用函数。
 * 支持 P2PKH, P2SH, P2WPKH, P2WSH, P2TR, P2PK。
 *
 * @author htoonow
 */

#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace btc::etl {

/**
 * @brief 从锁定脚本派生地址
 * @param script 脚本字节序列 (ScriptPubKey)
 * @return 地址字符串，如果无法识别或不支持则返回空字符串
 */
std::string ScriptToAddress(std::span<const uint8_t> script);

}  // namespace btc::etl