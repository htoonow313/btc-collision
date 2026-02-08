/**
 * @file address.cu
 * @brief 地址工厂实现
 * @details 包含了 Base58/Bech32 解码逻辑、Taproot Tweak 算法以及公钥到地址的转换流程。
 */

#include <cstring>

#include "bip/address.h"
#include "bip/encoding.h"
#include "common/LoggerDual.h"
#include "common/Types.h"
#include "crypto/ripemd160.h"
#include "crypto/secp256k1.h"
#include "crypto/sha256.h"

namespace btc::bip {

// Taproot Tweak 的标准 Tag (BIP86)
// SHA256("TapTweak")
static const uint8_t TAP_TWEAK_TAG[32] = {0xe8, 0x0f, 0xe1, 0x63, 0x9c, 0x9c, 0xa0, 0x50, 0xe3, 0xaf, 0x1b,
                                          0x39, 0xc1, 0x43, 0xc6, 0x3e, 0x42, 0x9c, 0xbc, 0xeb, 0x15, 0xd9,
                                          0x40, 0xfb, 0xb5, 0xc5, 0xa1, 0xf4, 0xaf, 0x57, 0xc5, 0xe9};

// --- Base58 辅助字符映射表 ---
static const int8_t b58_digits_map[] = {
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0,  1,  2,
    3,  4,  5,  6,  7,  8,  -1, -1, -1, -1, -1, -1, -1, 9,  10, 11, 12, 13, 14, 15, 16, -1, 17, 18, 19, 20,
    21, -1, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, -1, -1, -1, -1, -1, -1, 33, 34, 35, 36, 37, 38, 39,
    40, 41, 42, 43, -1, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, -1, -1, -1, -1, -1,
};

// --- Bech32 辅助 (SegWit / Taproot) ---

// Bech32 字符集映射
static const int8_t bech32_digits_map[] = {
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 15, -1, 10, 17,
    21, 20, 26, 30, 7,  5,  -1, -1, -1, -1, -1, -1, -1, 29, -1, 24, 13, 25, 9,  8,  23, -1, 18, 22, 31, 27,
    19, -1, 1,  0,  3,  16, 11, 28, 12, 14, 6,  4,  2,  -1, -1, -1, -1, -1, -1, 29, -1, 24, 13, 25, 9,  8,
    23, -1, 18, 22, 31, 27, 19, -1, 1,  0,  3,  16, 11, 28, 12, 14, 6,  4,  2,  -1, -1, -1, -1, -1};

static uint32_t bech32_polymod(const std::vector<uint8_t>& values) {
    uint32_t chk = 1;
    for (uint8_t v : values) {
        uint8_t top = chk >> 25;
        chk = (chk & 0x1ffffff) << 5 ^ v;
        chk ^= (top & 1) ? 0x3b6a57b2 : 0;
        chk ^= (top & 2) ? 0x26508e6d : 0;
        chk ^= (top & 4) ? 0x1ea119fa : 0;
        chk ^= (top & 8) ? 0x3d4233dd : 0;
        chk ^= (top & 16) ? 0x2a1462b3 : 0;
    }
    return chk;
}

static std::vector<uint8_t> bech32_expand_hrp(const std::string& hrp) {
    std::vector<uint8_t> ret;
    ret.reserve(hrp.size() * 2 + 1);
    for (char c : hrp) {
        ret.push_back(c >> 5);
    }
    ret.push_back(0);
    for (char c : hrp) {
        ret.push_back(c & 31);
    }
    return ret;
}

static bool convert_bits(const std::vector<uint8_t>& in, int frombits, int tobits, bool pad,
                         std::vector<uint8_t>& out) {
    int acc = 0;
    int bits = 0;
    int maxv = (1 << tobits) - 1;
    int max_acc = (1 << (frombits + tobits - 1)) - 1;
    for (uint8_t value : in) {
        if ((value >> frombits) != 0) {
            return false;
        }
        acc = ((acc << frombits) | value) & max_acc;
        bits += frombits;
        while (bits >= tobits) {
            bits -= tobits;
            out.push_back((acc >> bits) & maxv);
        }
    }
    if (pad) {
        if (bits) {
            out.push_back((acc << (tobits - bits)) & maxv);
        }
    } else if (bits >= frombits || ((acc << (tobits - bits)) & maxv)) {
        return false;
    }
    return true;
}

// --- 实现 ---

void AddressFactory::calc_hash160(const uint8_t* data, size_t len, uint8_t* out_20) {
    uint8_t sha[32];
    Sha256::hash(data, len, sha);
    Ripemd160::hash(sha, 32, out_20);
}

/**
 * @brief 解析 Bech32 地址，提取 Witness Program
 * @details
 * 支持 bc1q (Segwit v0, 20 bytes) 和 bc1p (Taproot v1, 32 bytes)
 */
static bool decode_bech32_address(const char* addr_str, uint8_t* out_data, int& out_len) {
    std::string str(addr_str);
    // 1. Check HRP
    if (str.substr(0, 3) != "bc1") {
        return false;
    }

    // 2. Data part
    std::vector<uint8_t> data;
    for (size_t i = 3; i < str.size(); ++i) {
        char c = str[i];
        if (c < 33 || c > 126) {
            return false;
        }
        // to lower (though usually lower)
        if (c >= 'A' && c <= 'Z') {
            c += 32;
        }

        int8_t val = bech32_digits_map[(int)c];
        if (val == -1) {
            return false;
        }
        data.push_back(val);
    }
    if (data.size() < 6) {
        return false;  // Checksum is 6 chars
    }

    // 3. Verify Checksum
    auto chk_data = bech32_expand_hrp("bc");
    chk_data.insert(chk_data.end(), data.begin(), data.end());
    uint32_t polymod = bech32_polymod(chk_data);

    // Bech32 (v0) uses constant 1, Bech32m (v1) uses 0x2bc830a3
    // We accept both if signature matches
    bool is_v0 = (polymod == 1);
    bool is_v1 = (polymod == 0x2bc830a3);

    if (!is_v0 && !is_v1) {
        return false;
    }

    // 4. Decode Witness Program
    // data 包含: [ver] [program...] [checksum(6)]
    std::vector<uint8_t> payload_5bit(data.begin() + 1, data.end() - 6);  // Skip ver and checksum
    std::vector<uint8_t> program;

    if (!convert_bits(payload_5bit, 5, 8, false, program)) {
        return false;
    }

    // Output
    // P2WPKH (v0) length 20
    // P2TR (v1) length 32
    if (program.size() == 20) {
        std::memcpy(out_data, program.data(), 20);
        out_len = 20;
        return true;
    } else if (program.size() == 32) {
        // 对于 Taproot，暂时拷贝完整 32 字节，后续由 BalanceLoader 处理 Hash 逻辑
        std::memcpy(out_data, program.data(), 32);
        out_len = 32;
        return true;
    }

    return false;
}

static bool decode_base58_p2pkh(const char* addr_str, uint8_t* out_hash160) {
    size_t len = strlen(addr_str);
    if (len == 0) {
        return false;
    }
    size_t bin_size = len * 733 / 1000 + 1;
    std::vector<uint8_t> bin(bin_size, 0);

    for (size_t i = 0; i < len; ++i) {
        if (addr_str[i] & 0x80) {
            return false;
        }
        int8_t val = b58_digits_map[(int)addr_str[i]];
        if (val == -1) {
            return false;
        }
        int carry = val;
        for (auto it = bin.rbegin(); it != bin.rend(); ++it) {
            carry += 58 * (*it);
            *it = carry % 256;
            carry /= 256;
        }
    }
    size_t first_nonzero = 0;
    while (first_nonzero < bin.size() && bin[first_nonzero] == 0) {
        first_nonzero++;
    }
    size_t ones = 0;
    while (ones < len && addr_str[ones] == '1') {
        ones++;
    }
    std::vector<uint8_t> full_bytes;
    full_bytes.reserve(ones + (bin.size() - first_nonzero));
    for (size_t i = 0; i < ones; ++i) {
        full_bytes.push_back(0);
    }
    for (size_t i = first_nonzero; i < bin.size(); ++i) {
        full_bytes.push_back(bin[i]);
    }

    if (full_bytes.size() != 25) {
        return false;
    }
    if (full_bytes[0] != 0x00) {
        return false;  // Must be P2PKH (0x00)
    }
    std::memcpy(out_hash160, full_bytes.data() + 1, 20);
    return true;
}

bool AddressFactory::decode_addr_to_hash160(const std::string& addr, uint8_t* out_20) {
    if (addr.empty()) {
        LOG_INFO("address decode fail with empty, addr: %s", addr.c_str());
        return false;
    }

    // 1. Base58 (P2PKH) - Starts with '1'
    if (addr[0] == '1') {
        if (decode_base58_p2pkh(addr.c_str(), out_20)) {
            LOG_INFO("decode addr, addr: %s, hash160 hex: %s", addr.c_str(), ::bytes_to_hex(out_20, 20).c_str());
            return true;
        }
    } else if (addr.substr(0, 3) == "bc1") {  // SegWit / Taproot, Starts with bc1
        int len = 0;
        if (decode_bech32_address(addr.c_str(), out_20, len)) {
            if (len == 20) {
                return true;
            } else if (len == 32) {
                // P2TR (Taproot): 原地转换为 Hash160(PubKey)
                // 原因：GPU Kernel 输出的是 Hash160，为了在 Bloom Filter 中匹配，
                // 我们需要将余额表里的 Taproot 公钥也哈希化。
                uint8_t h160[20];
                calc_hash160(out_20, 32, h160);
                std::memcpy(out_20, h160, 20);
                return true;
            }
        }
    }

    LOG_INFO("address decode fail, addr: %s", addr.c_str());
    return false;
}

std::string AddressFactory::pubkey_to_p2pkh(const uint8_t* pub_33) {
    uint8_t h160[20];
    calc_hash160(pub_33, 33, h160);
    return base58_encode_check(0x00, h160, 20);
}

std::string AddressFactory::pubkey_to_p2wpkh(const uint8_t* pub_33) {
    uint8_t h160[20];
    calc_hash160(pub_33, 33, h160);
    return bech32_encode("bc", 0, h160, 20);
}

std::string AddressFactory::xonly_pubkey_to_p2tr(const uint8_t* x_32) {
    return bech32_encode("bc", 1, x_32, 32);
}

std::string AddressFactory::to_p2pkh(const uint256_t& priv_key) {
    secp256k1_point_t pub;
    secp256k1::generate_public_key(priv_key, pub);
    uint8_t comp[33];
    secp256k1::serialize_pubkey_compressed(pub, comp);
    return pubkey_to_p2pkh(comp);
}

std::string AddressFactory::to_p2wpkh(const uint256_t& priv_key) {
    secp256k1_point_t pub;
    secp256k1::generate_public_key(priv_key, pub);
    uint8_t comp[33];
    secp256k1::serialize_pubkey_compressed(pub, comp);
    return pubkey_to_p2wpkh(comp);
}

std::string AddressFactory::to_p2tr(const uint256_t& priv_key) {
    // [EDU] 关键逻辑：Taproot (BIP86) Tweak 流程
    // 1. 生成原始公钥 P = k * G
    uint256_t k = priv_key;
    secp256k1_point_t pub;
    secp256k1::generate_public_key(k, pub);

    // 2. 强制 Even-Y (BIP340 规范)
    // 如果 Y 是奇数，则私钥取反 (k = N - k)，确保公钥 Y 为偶数
    uint8_t comp[33];
    secp256k1::serialize_pubkey_compressed(pub, comp);
    if (comp[0] == 0x03) {
        secp256k1::negate_private_key(k);
        secp256k1::generate_public_key(k, pub);  // 重新生成公钥以更新坐标
    }

    // 3. 计算 Tweak: h = TaggedHash("TapTweak", X)
    Sha256 sha;
    sha.init();
    sha.update(TAP_TWEAK_TAG, 32);  // SHA256("TapTweak")
    sha.update(TAP_TWEAK_TAG, 32);
    sha.update(comp + 1, 32);  // X 坐标 (32 bytes)
    uint8_t tweak_bytes[32];
    sha.final(tweak_bytes);

    // 4. 应用 Tweak: k_final = k + h (mod N)
    uint256_t tweak_int = uint256_t::from_hex(::bytes_to_hex(tweak_bytes, 32));
    secp256k1::scalar_add(k, tweak_int);

    // 5. 生成最终 X-Only 公钥 (P_final = k_final * G)
    secp256k1::generate_public_key(k, pub);
    secp256k1::serialize_pubkey_compressed(pub, comp);

    // Taproot 地址直接编码最终公钥的 X 坐标 (32字节)
    return xonly_pubkey_to_p2tr(comp + 1);
}

}  // namespace btc::bip