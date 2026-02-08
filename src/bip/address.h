/**
 * @file address.h
 * @brief 比特币地址生成工厂
 *
 * @details
 * 职责：将原始私钥或公钥转换为标准的比特币地址字符串。
 * 支持：P2PKH (Legacy), P2WPKH (SegWit v0), P2TR (Taproot v1)。
 *
 * 设计目标 (Why):
 * 1. 统一算法：确保 Miner 和 Analyzer 使用完全相同的 Tweak 和编码逻辑。
 * 2. 简化调用：上层逻辑只需关注私钥派生，地址转换细节由本工厂负责。
 *
 * @author htoonow
 */

#pragma once
#include <string>

#include "common/Base.h"
#include "common/Types.h"

namespace btc::bip {

class AddressFactory {
public:
    // --- 核心转换接口 (Private Key -> Address) ---

    /**
     * @brief 转换为 P2PKH (Legacy) 地址: 1...
     * @param priv_key 原始私钥
     */
    static std::string to_p2pkh(const uint256_t& priv_key);

    /**
     * @brief 转换为 Native SegWit (P2WPKH) 地址: bc1q...
     * @param priv_key 原始私钥
     */
    static std::string to_p2wpkh(const uint256_t& priv_key);

    /**
     * @brief 转换为 Taproot (P2TR/BIP86) 地址: bc1p...
     * @details 
     * 涉及 BIP340 Schnorr 签名规格:
     * 1. 强制公钥 Y 坐标为偶数 (Even-Y Adjustment)。
     * 2. 执行 Key Tweak (P + H(P|c)G)。
     * 
     * @param priv_key 原始私钥（未经过 Tweak 的派生私钥）
     */
    static std::string to_p2tr(const uint256_t& priv_key);

    // --- 内部辅助 (也可用于直接转换公钥) ---

    static std::string pubkey_to_p2pkh(const uint8_t* pub_compressed_33);
    static std::string pubkey_to_p2wpkh(const uint8_t* pub_compressed_33);
    static std::string xonly_pubkey_to_p2tr(const uint8_t* x_only_pub_32);

    /**
     * @brief 统一地址解码接口
     * @details
     * 将地址字符串解码为 20字节 的指纹 (用于 BloomFilter 和 BalanceDatabase)。
     * - P2PKH: Base58Decode -> Payload
     * - P2WPKH: Bech32Decode -> Program
     * - P2TR: Bech32mDecode -> Program(32B) -> Hash160 -> 20B (特殊映射以适配 BloomFilter)
     * 
     * @param addr 目标地址字符串
     * @param out_20 输出的 20 字节缓冲区
     * @return true 解码成功
     */
    static bool decode_addr_to_hash160(const std::string& addr, uint8_t* out_20);

private:
    /**
     * @brief 计算 Hash160: RIPEMD160(SHA256(data))
     */
    static void calc_hash160(const uint8_t* data, size_t len, uint8_t* out_20);
};

}  // namespace btc::bip