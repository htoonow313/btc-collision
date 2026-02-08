/**
 * @file hd_wallet.cu
 * @brief HD 钱包实现
 * @details 包含了 BIP-39 助记词生成和 BIP-32 密钥派生的核心实现。
 */

#include <cstdio>
#include <cstring>

#include "bip/hd_wallet.h"
#include "bip/wordlist.h"
#include "crypto/secp256k1.h"
#include "crypto/sha256.h"
#include "crypto/sha512.h"

namespace btc::bip {

// 辅助：读取 entropy 中的 11 bits (用于 BIP39 查表)
HOST_DEVICE static int read_11_bits(const uint8_t* entropy, int bit_offset) {
    int byte_idx = bit_offset / 8;
    int bit_rem = bit_offset % 8;
    // 读取 3 个字节以涵盖跨字节的 11 bits
    uint32_t val = entropy[byte_idx];
    val = (val << 8) | entropy[byte_idx + 1];
    val = (val << 8) | entropy[byte_idx + 2];
    // 提取并掩码
    return (val >> (13 - bit_rem)) & 0x7FF;
}

// 辅助：预计算 HMAC 的 Inner/Outer Key Pad (优化上下文重用)
HOST_DEVICE void prepare_hmac_contexts(const uint8_t* key, int key_len, Sha512& ctx_in, Sha512& ctx_out) {
    uint8_t k[128];
    uint8_t ipad[128];
    uint8_t opad[128];

    // Key 处理
    if (key_len > 128) {
        Sha512::hash(key, key_len, k);
        for (int i = 64; i < 128; ++i) {
            k[i] = 0;
        }
    } else {
        for (int i = 0; i < key_len; ++i) {
            k[i] = key[i];
        }
        for (int i = key_len; i < 128; ++i) {
            k[i] = 0;
        }
    }

    // 生成 Pads
    for (int i = 0; i < 128; ++i) {
        ipad[i] = k[i] ^ 0x36;
        opad[i] = k[i] ^ 0x5c;
    }

    // 初始化 Context 并预处理 Pad
    ctx_in.init();
    ctx_in.update(ipad, 128);
    ctx_out.init();
    ctx_out.update(opad, 128);
}

// --- BIP39 / BIP32 基础实现 ---

HOST_DEVICE void HDWallet::entropy_to_mnemonic(const uint8_t* entropy, int entropy_len, const char* wordlist_flat,
                                               char* out_mnemonic, int& out_len) {
    // 1. Checksum: SHA256(Entropy)
    uint8_t hash[32];
    Sha256::hash(entropy, entropy_len, hash);

    // 2. Append Checksum
    uint8_t combined[34];  // Max entropy 32 + 1 byte checksum
    for (int i = 0; i < entropy_len; ++i) {
        combined[i] = entropy[i];
    }
    combined[entropy_len] = hash[0];  // Take first byte is enough for < 256 bits

    // 3. Split into 11-bit chunks
    int word_count = (entropy_len * 8 + (entropy_len * 8 / 32)) / 11;
    int buf_offset = 0;

    for (int i = 0; i < word_count; ++i) {
        int word_idx = read_11_bits(combined, i * 11);

        // 查表 (wordlist_flat 是定长展平数组)
        const char* word = wordlist_flat + (word_idx * BIP39_MAX_WORD_LEN);

        // 复制单词
        int k = 0;
        while (word[k] != 0) {
            out_mnemonic[buf_offset++] = word[k++];
        }

        // 添加空格 (最后一个单词除外)
        if (i < word_count - 1) {
            out_mnemonic[buf_offset++] = ' ';
        }
    }
    out_mnemonic[buf_offset] = 0;  // Null terminator
    out_len = buf_offset;
}

HOST_DEVICE void HDWallet::mnemonic_to_seed(const char* mnemonic, int len, uint8_t* seed_out) {
    // PBKDF2-HMAC-SHA512
    // Password = mnemonic, Salt = "mnemonic" + passphrase (empty here)

    // 1. Prepare HMAC Contexts for Salt
    Sha512 ctx_in_pre, ctx_out_pre;
    prepare_hmac_contexts((const uint8_t*)mnemonic, len, ctx_in_pre, ctx_out_pre);

    uint8_t salt[12] = {'m', 'n', 'e', 'm', 'o', 'n', 'i', 'c', 0, 0, 0, 1};  // "mnemonic" + counter(1)

    // 2. First Iteration (U_1)
    uint8_t U[64], T[64];
    {
        uint8_t inner[64];
        Sha512 ctx = ctx_in_pre;
        ctx.update(salt, 12);  // "mnemonic" + INT_BE(1)
        ctx.final(inner);

        ctx = ctx_out_pre;
        ctx.update(inner, 64);
        ctx.final(U);
    }

    // T = U_1
    for (int i = 0; i < 64; ++i) {
        T[i] = U[i];
    }

    // 3. Iterations 2..2048
    for (int it = 1; it < 2048; ++it) {
        uint8_t inner[64];
        Sha512 ctx = ctx_in_pre;
        ctx.update(U, 64);  // H(P, U_{i-1})
        ctx.final(inner);

        ctx = ctx_out_pre;
        ctx.update(inner, 64);
        ctx.final(U);  // U_i

        // T ^= U_i
#ifdef __CUDA_ARCH__
        uint64_t* t = (uint64_t*)T;
        const uint64_t* u = (const uint64_t*)U;
        LOOP_UNROLL
        for (int k = 0; k < 8; ++k) {
            t[k] ^= u[k];
        }
#else
        for (int i = 0; i < 64; ++i) {
            T[i] ^= U[i];
        }
#endif
    }

    // Output 64 bytes seed
    for (int i = 0; i < 64; ++i) {
        seed_out[i] = T[i];
    }
}

HOST_DEVICE void HDWallet::get_master_key(const uint8_t* seed, uint256_t& key, uint256_t& chain_code) {
    const char* hmac_key = "Bitcoin seed";
    alignas(8) uint8_t hash[64];

    // HMAC-SHA512(Key="Bitcoin seed", Data=Seed)
    Sha512::hmac((const uint8_t*)hmac_key, 12, seed, 64, hash);

    // Left 32 -> Private Key, Right 32 -> Chain Code
#ifdef __CUDA_ARCH__
    uint64_t* h64 = (uint64_t*)hash;
    uint64_t* k64 = (uint64_t*)key.v;
    uint64_t* c64 = (uint64_t*)chain_code.v;
    LOOP_UNROLL
    for (int i = 0; i < 4; ++i) {
        k64[i] = h64[i];
    }
    LOOP_UNROLL
    for (int i = 0; i < 4; ++i) {
        c64[i] = h64[4 + i];
    }
#else
    std::memcpy(key.v, hash, 32);
    std::memcpy(chain_code.v, hash + 32, 32);
#endif
}

HOST_DEVICE void HDWallet::derive_child(uint256_t& key, uint256_t& chain_code, uint32_t index, bool hardened) {
    alignas(16) uint8_t data[48];

    // 1. Prepare Data
    if (hardened) {
        // Hardened: 0x00 || ser256(k_par) || ser32(i)
        data[0] = 0;
#ifdef __CUDA_ARCH__
        uint8_t* kb = (uint8_t*)key.v;
        LOOP_UNROLL
        for (int i = 0; i < 32; ++i) {
            data[1 + i] = kb[i];
        }
#else
        std::memcpy(data + 1, key.v, 32);
#endif
    } else {
        // Normal: serP(point(k_par)) || ser32(i)
        secp256k1_point_t pub;
        secp256k1::generate_public_key(key, pub);
        secp256k1::serialize_pubkey_compressed(pub, data);
    }
    // Append Index (Big Endian)
    write_be32(data + 33, index);

    // 2. HMAC-SHA512(c_par, data)
    alignas(8) uint8_t i_out[64];
    Sha512::hmac((const uint8_t*)chain_code.v, 32, data, 37, i_out);

    // 3. Update Chain Code (Right 32 bytes)
#ifdef __CUDA_ARCH__
    uint64_t* c = (uint64_t*)chain_code.v;
    uint64_t* ir = (uint64_t*)(i_out + 32);
    LOOP_UNROLL
    for (int i = 0; i < 4; ++i) {
        c[i] = ir[i];
    }
#else
    std::memcpy(chain_code.v, i_out + 32, 32);
#endif

    // 4. Update Private Key: key = (key + IL) mod n
    uint256_t tweak;
#ifdef __CUDA_ARCH__
    uint64_t* t = (uint64_t*)tweak.v;
    uint64_t* il = (uint64_t*)i_out;
    LOOP_UNROLL
    for (int i = 0; i < 4; ++i) {
        t[i] = il[i];
    }
#else
    std::memcpy(tweak.v, i_out, 32);
#endif
    secp256k1::scalar_add(key, tweak);
}

}  // namespace btc::bip