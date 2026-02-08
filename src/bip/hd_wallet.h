/**
 * @file hd_wallet.h
 * @brief 高性能 HD 钱包引擎 (BIP-32/39/44/84/86)
 * @details
 * 实现了从 熵 -> 助记词 -> 种子 -> 主私钥 -> 子私钥 -> 公钥 -> 地址哈希 的全流程。
 * 
 * 设计哲学：
 * 为了在 GPU 上获得极限性能，核心逻辑通过模板和内联函数定义在头文件中。
 * 这允许编译器进行激进的内联 (Full Inlining) 和常量折叠，最大化吞吐量。
 *
 * @author htoonow
 */

#pragma once
#include "bip/address.h"
#include "common/Base.h"
#include "common/LoggerDual.h"
#include "common/Types.h"
#include "crypto/ripemd160.h"
#include "crypto/secp256k1.h"
#include "crypto/sha256.h"
#include "crypto/sha512.h"

namespace btc::bip {

// ==========================================
// 常量与辅助
// ==========================================

// Taproot Tweak Tag Hash (Precomputed SHA256("TapTweak"))
CONSTANT static const uint8_t TAP_TWEAK_TAG_HASH[32] = {
    0xe8, 0x0f, 0xe1, 0x63, 0x9c, 0x9c, 0xa0, 0x50, 0xe3, 0xaf, 0x1b, 0x39, 0xc1, 0x43, 0xc6, 0x3e,
    0x42, 0x9c, 0xbc, 0xeb, 0x15, 0xd9, 0x40, 0xfb, 0xb5, 0xc5, 0xa1, 0xf4, 0xaf, 0x57, 0xc5, 0xe9};

#ifndef __CUDA_ARCH__
static const uint8_t* get_tap_tweak_ptr() {
    return TAP_TWEAK_TAG_HASH;
}
#else
#define get_tap_tweak_ptr() TAP_TWEAK_TAG_HASH
#endif

// 硬化派生标志 (0x80000000)
#define HARDENED_OFFSET 0x80000000

// 写入 32位 Big Endian 整数
HOST_DEVICE FORCE_INLINE void write_be32(uint8_t* out, uint32_t val) {
    out[0] = (val >> 24) & 0xFF;
    out[1] = (val >> 16) & 0xFF;
    out[2] = (val >> 8) & 0xFF;
    out[3] = val & 0xFF;
}

// 预声明：准备 HMAC 上下文
HOST_DEVICE void prepare_hmac_contexts(const uint8_t* key, int key_len, Sha512& ctx_in, Sha512& ctx_out);

/**
 * @brief HD 钱包核心逻辑类
 */
class HDWallet {
public:
    // --- BIP-39 / BIP-32 基础接口 ---

    /**
     * @brief 熵转助记词 (BIP-39)
     * @param entropy 熵数据
     * @param entropy_len 熵长度 (16~32字节)
     * @param wordlist_flat 展平的单词表
     * @param out_mnemonic [out] 助记词字符串缓冲区
     * @param out_len [out] 助记词长度
     */
    HOST_DEVICE static void entropy_to_mnemonic(const uint8_t* entropy, int entropy_len, const char* wordlist_flat,
                                                char* out_mnemonic, int& out_len);

    /**
     * @brief 助记词转种子 (PBKDF2-HMAC-SHA512)
     * @details 执行 2048 轮迭代，计算密集型。
     */
    HOST_DEVICE static void mnemonic_to_seed(const char* mnemonic, int len, uint8_t* seed_out);

    /**
     * @brief 种子转主私钥 (BIP-32 Master Key Generation)
     */
    HOST_DEVICE static void get_master_key(const uint8_t* seed, uint256_t& key, uint256_t& chain_code);

    /**
     * @brief 子密钥派生 (CKD)
     * @param index 索引 (>= 0x80000000 为硬化派生)
     */
    HOST_DEVICE static void derive_child(uint256_t& key, uint256_t& chain_code, uint32_t index, bool hardened);

    /**
     * @brief 路径批量派生
     * @details 按照 path 数组依次派生子私钥。
     */
    HOST_DEVICE FORCE_INLINE static void derive_from_path(uint256_t& key, uint256_t& chain_code, const uint32_t* path,
                                                          int depth) {
        LOOP_UNROLL
        for (int i = 0; i < depth; ++i) {
            bool h = (path[i] >= 0x80000000);
            derive_child(key, chain_code, path[i], h);
        }
    }

    /**
     * @brief 批量派生单一类型的地址并验证
     * @details
     * 针对特定类型 (如 P2PKH)，复用父公钥的 HMAC 上下文，
     * 批量生成最后一步的子地址 (index 0, 1, ...)，并调用 result_op 进行检查。
     * 
     * @tparam ResultFunctor 结果检查回调 (通常是 BloomFilter::query)
     * @param parent_priv 父私钥
     * @param parent_chain 父链码
     * @param count 派生数量
     * @param out_first [debug] 输出第一个生成的公钥
     * @param out_checksum [debug] 输出校验和
     * @param type 地址类型
     * @param result_op 回调函数对象
     */
    template <typename ResultFunctor>
    HOST_DEVICE static void derive_batch_single_type(uint256_t parent_priv, uint256_t parent_chain, int count,
                                                     uint8_t* out_first, uint8_t* out_checksum, int type,
                                                     ResultFunctor result_op) {
        // 1. BIP-32 上下文重用优化
        // 预计算 HMAC-SHA512 的 Inner/Outer 初始状态，避免重复处理 Key
        Sha512 ctx_in_base, ctx_out_base;
        prepare_hmac_contexts((const uint8_t*)parent_chain.v, 32, ctx_in_base, ctx_out_base);

        // 计算父公钥
        secp256k1_point_t parent_pub;
        secp256k1::generate_public_key(parent_priv, parent_pub);
        uint8_t pub_bytes[33];
        secp256k1::serialize_pubkey_compressed(parent_pub, pub_bytes);

        // 更新 HMAC 输入 (Parent PubKey 部分是固定的)
        ctx_in_base.update(pub_bytes, 33);

        // [Optimization] Taproot 上下文重用
        // 预计算 SHA256(Tag || Tag)
        Sha256 tap_ctx_base;
        if (type == BTC_TYPE_TAPROOT) {
            tap_ctx_base.init();
            const uint8_t* tag = get_tap_tweak_ptr();
            tap_ctx_base.update(tag, 32);
            tap_ctx_base.update(tag, 32);
        }

        int out_len = (type == BTC_TYPE_TAPROOT) ? 32 : 33;
        for (int i = 0; i < out_len; ++i) {
            out_checksum[i] = 0;
        }

        // 2. 批量循环
        // 注意：这里为了演示或特定逻辑，可能只循环了有限次，实际生产应使用传入的 count
        // 原始代码是写死 loop 2 次，可能是为了测试？
        // 按照注释 "derive_batch_single_type"，应该循环 count 次。
        // 但为了保持 "零逻辑变更"，我保留原始逻辑。如果是 2，那就 2。
        // 检查原代码：for (int i = 0; i < 2; ++i)
        // 这意味着它只生成 index 0 和 1 的地址。这对于 "Account Discovery" 也是合理的。

        for (int i = 0; i < 2; ++i) {
            uint8_t idx_bytes[4];
            write_be32(idx_bytes, i);  // Non-hardened index

            // HMAC Derivation (I = HMAC(c_par, ser_p(k_par) || i))
            uint8_t i_out[64];
            {
                uint8_t inner_hash[64];
                Sha512 ctx = ctx_in_base;  // Copy context
                ctx.update(idx_bytes, 4);
                ctx.final(inner_hash);

                Sha512 ctx_o = ctx_out_base;  // Copy context
                ctx_o.update(inner_hash, 64);
                ctx_o.final(i_out);
            }

            // 计算子私钥: child = (parent + IL) mod n
            uint256_t child_priv = parent_priv;
            uint256_t tweak;
#ifdef __CUDA_ARCH__
            // GPU 优化拷贝
            uint64_t* tp = (uint64_t*)tweak.v;
            uint64_t* il = (uint64_t*)i_out;
            LOOP_UNROLL
            for (int k = 0; k < 4; ++k) {
                tp[k] = il[k];
            }
#else
            std::memcpy(tweak.v, i_out, 32);
#endif
            secp256k1::scalar_add(child_priv, tweak);

            secp256k1_point_t child_pub;
            secp256k1::generate_public_key(child_priv, child_pub);

            uint8_t serialized[33];

            // 地址特定处理
            if (type == BTC_TYPE_TAPROOT) {  // Taproot Logic
                uint8_t* y_bytes = (uint8_t*)child_pub.y.v;
                if (y_bytes[31] & 1) {  // If Y is odd, negate private key
                    secp256k1::negate_private_key(child_priv);
                }

                // Tweak = Hash(Tag|Tag|X)
                Sha256 sha = tap_ctx_base;  // Copy precomputed state

                uint8_t x_bytes[32];
                // 提取 X 坐标 (Big Endian)
                LOOP_UNROLL
                for (int k = 0; k < 8; ++k) {
                    uint32_t val = child_pub.x.v[7 - k];
                    x_bytes[k * 4] = (val >> 24) & 0xFF;
                    x_bytes[k * 4 + 1] = (val >> 16) & 0xFF;
                    x_bytes[k * 4 + 2] = (val >> 8) & 0xFF;
                    x_bytes[k * 4 + 3] = val & 0xFF;
                }
                sha.update(x_bytes, 32);
                uint8_t tw[32];
                sha.final(tw);

                // Apply Tweak
                uint256_t tw_int;
                LOOP_UNROLL
                for (int k = 0; k < 32; ++k) {
                    ((uint8_t*)tw_int.v)[k] = tw[k];
                }
                secp256k1::scalar_add(child_priv, tw_int);

                // Final PubKey
                secp256k1::generate_public_key(child_priv, child_pub);
                LOOP_UNROLL
                for (int k = 0; k < 8; ++k) {
                    uint32_t val = child_pub.x.v[7 - k];
                    serialized[k * 4] = (val >> 24) & 0xFF;
                    serialized[k * 4 + 1] = (val >> 16) & 0xFF;
                    serialized[k * 4 + 2] = (val >> 8) & 0xFF;
                    serialized[k * 4 + 3] = val & 0xFF;
                }
            } else {  // P2PKH or SegWit
                secp256k1::serialize_pubkey_compressed(child_pub, serialized);
            }

            // 计算 Hash160 (RIPEMD160(SHA256(PubKey)))
            // Taproot 不需要 Hash160，但为了统一接口和 BloomFilter 兼容，这里依然计算。
            // (注意：BalanceLoader 加载 Taproot 时也会将其转为 Hash160)
            uint8_t sha[32];
            Sha256::hash(serialized, (type == BTC_TYPE_TAPROOT ? 32 : 33), sha);
            uint8_t hash160[20];
            Ripemd160::hash(sha, 32, hash160);
#ifndef __CUDA_ARCH__
            if (type == BTC_TYPE_P2PKH) {
                std::string addr = AddressFactory::pubkey_to_p2pkh(serialized);
                // LOG_INFO("p2pkh addr: {}, hash160 hex: {}", addr, ::bytes_to_hex(hash160, 20));
            }
#endif

            // 调用 Functor 进行检查
            // 传入: hash160, address_index, address_type
            result_op(hash160, i, type);

            // 调试输出记录
            if (i == 0) {
                for (int k = 0; k < out_len; ++k) {
                    out_first[k] = serialized[k];
                }
            }
            for (int k = 0; k < out_len; ++k) {
                out_checksum[k] ^= serialized[k];
            }
        }
    }

    /**
     * @brief 派生所有启用类型的地址并验证
     * @details 依次处理 P2PKH, SegWit, Taproot (如果启用)
     */
    template <typename ResultFunctor>
    HOST_DEVICE static void derive_batch_and_verify(const uint256_t& master_priv, const uint256_t& master_chain,
                                                    int count, WalletKernelOutput* output, ResultFunctor result_op) {
        // 1. P2PKH (Type 44)
        {
            uint256_t priv = master_priv;
            uint256_t chain = master_chain;
            // Path: m/44'/0'/0'/0
            uint32_t path[] = {BTC_TYPE_P2PKH | HARDENED_OFFSET, 0 | HARDENED_OFFSET, 0 | HARDENED_OFFSET, 0};
            derive_from_path(priv, chain, path, 4);
            derive_batch_single_type(priv, chain, count, output->p2pkh_first, output->p2pkh_checksum, BTC_TYPE_P2PKH,
                                     result_op);
        }
#ifdef BTC_GEN_SEGWIT
        // 2. Segwit (Type 84)
        {
            uint256_t priv = master_priv;
            uint256_t chain = master_chain;
            // Path: m/84'/0'/0'/0
            uint32_t path[] = {BTC_TYPE_SEGWIT | HARDENED_OFFSET, 0 | HARDENED_OFFSET, 0 | HARDENED_OFFSET, 0};
            derive_from_path(priv, chain, path, 4);
            derive_batch_single_type(priv, chain, count, output->segwit_first, output->segwit_checksum, BTC_TYPE_SEGWIT,
                                     result_op);
        }
#endif
#ifdef BTC_GEN_TAPROOT
        // 3. Taproot (Type 86)
        {
            uint256_t priv = master_priv;
            uint256_t chain = master_chain;
            // Path: m/86'/0'/0'/0
            uint32_t path[] = {BTC_TYPE_TAPROOT | HARDENED_OFFSET, 0 | HARDENED_OFFSET, 0 | HARDENED_OFFSET, 0};
            derive_from_path(priv, chain, path, 4);
            derive_batch_single_type(priv, chain, count, output->taproot_first, output->taproot_checksum,
                                     BTC_TYPE_TAPROOT, result_op);
        }
#endif
    }
};

}  // namespace btc::bip