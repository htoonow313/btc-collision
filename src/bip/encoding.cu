/**
 * @file encoding.cu
 * @brief 通用编码实现 (Host Only)
 * @details
 * 包含 Base58 和 Bech32 的 CPU 端实现。
 * 这里的 .cu 扩展名是为了统一构建系统，但代码主要运行在 Host 端。
 */

#include <algorithm>
#include <string>
#include <vector>

#include "bip/encoding.h"
#include "crypto/sha256.h"

namespace btc::bip {

// --- Base58 常量与实现 ---
static const char* B58_ALPHABET = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";

std::string base58_encode_check(uint8_t version, const uint8_t* payload, size_t len) {
    // 1. 准备数据: [Version] + [Payload]
    std::vector<uint8_t> data;
    data.reserve(1 + len + 4);
    data.push_back(version);
    data.insert(data.end(), payload, payload + len);

    // 2. 计算校验和: Double SHA256
    uint8_t hash[32];
    // 使用 crypto 库中的静态方法
    Sha256::double_hash(data.data(), 1 + len, hash);

    // 取前 4 字节作为校验和
    data.push_back(hash[0]);
    data.push_back(hash[1]);
    data.push_back(hash[2]);
    data.push_back(hash[3]);

    // 3. Base58 转换 (大数除法)
    std::vector<uint8_t> digits;
    digits.push_back(0);

    for (uint8_t byte : data) {
        int carry = byte;
        for (size_t i = 0; i < digits.size(); ++i) {
            int val = digits[i] * 256 + carry;
            digits[i] = val % 58;
            carry = val / 58;
        }
        while (carry > 0) {
            digits.push_back(carry % 58);
            carry /= 58;
        }
    }

    // 4. 转换为字符串
    std::string res;
    // 前导零字节需要转换为 '1'
    for (size_t i = 0; i < 1 + len; ++i) {
        if (data[i] == 0) {
            res += '1';
        } else {
            break;
        }
    }
    for (auto it = digits.rbegin(); it != digits.rend(); ++it) {
        res += B58_ALPHABET[*it];
    }
    return res;
}

// --- Bech32 常量与实现 ---
static const char* BECH32_CHARSET = "qpzry9x8gf2tvdw0s3jn54khce6mua7l";

// Bech32 多项式校验和算法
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

// 扩展 HRP (Human Readable Part) 用于校验和计算
static std::vector<uint8_t> expand_hrp(const std::string& hrp) {
    std::vector<uint8_t> ret;
    for (char c : hrp) {
        ret.push_back(c >> 5);
    }
    ret.push_back(0);
    for (char c : hrp) {
        ret.push_back(c & 31);
    }
    return ret;
}

// 8-bit 到 5-bit 数据转换
static bool convert_bits(const uint8_t* data, size_t len, int from, int to, bool pad, std::vector<uint8_t>& out) {
    int acc = 0;
    int bits = 0;
    int maxv = (1 << to) - 1;
    for (size_t i = 0; i < len; ++i) {
        int value = data[i];
        acc = (acc << from) | (value & 0xff);
        bits += from;
        while (bits >= to) {
            bits -= to;
            out.push_back((acc >> bits) & maxv);
        }
    }
    if (pad) {
        if (bits > 0) {
            out.push_back((acc << (to - bits)) & maxv);
        }
    } else if (bits >= from || ((acc << (to - bits)) & maxv)) {
        return false;
    }
    return true;
}

std::string bech32_encode(const char* hrp, int witness_version, const uint8_t* program, size_t len) {
    // 1. 将 8-bit 数据转换为 5-bit (Base32)
    std::vector<uint8_t> data_5bit;
    convert_bits(program, len, 8, 5, true, data_5bit);

    // 2. 准备校验和输入
    std::string hrp_s(hrp);
    std::vector<uint8_t> chk_in = expand_hrp(hrp_s);
    chk_in.push_back(witness_version);
    chk_in.insert(chk_in.end(), data_5bit.begin(), data_5bit.end());
    // 占位 6 个字节
    for (int i = 0; i < 6; ++i) {
        chk_in.push_back(0);
    }

    // 3. 计算 Polymod
    uint32_t polymod = bech32_polymod(chk_in);

    // BIP-350: Bech32m (Witness Version >= 1) 使用常量 0x2bc830a3
    // BIP-173: Bech32  (Witness Version == 0) 使用常量 1
    uint32_t CONST_VAL = (witness_version == 0) ? 1 : 0x2bc830a3;
    polymod ^= CONST_VAL;

    // 4. 构造结果字符串
    std::string res = hrp_s + "1";
    res += BECH32_CHARSET[witness_version];
    for (uint8_t val : data_5bit) {
        res += BECH32_CHARSET[val];
    }
    for (int i = 0; i < 6; ++i) {
        // 提取校验和的每 5 位
        res += BECH32_CHARSET[(polymod >> (5 * (5 - i))) & 31];
    }
    return res;
}

}  // namespace btc::bip