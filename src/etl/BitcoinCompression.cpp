/**
 * @file BitcoinCompression.cpp
 * @brief 比特币压缩算法实现
 */

#include "etl/BitcoinCompression.h"

#include "common/LoggerDual.h"  // 用于异常时的日志

namespace btc::etl {

uint64_t DecodeVarInt(std::span<const uint8_t>& data) {
    uint64_t n = 0;
    while (true) {
        if (data.empty()) {
            throw std::runtime_error("DecodeVarInt: Data buffer underflow");
        }
        uint8_t ch = data[0];
        data = data.subspan(1);  // Advance span

        // Base-128 大端序累加
        // 检查溢出：n > (UINT64_MAX >> 7)
        if (n > (UINT64_MAX >> 7)) {
            throw std::runtime_error("DecodeVarInt: Integer overflow");
        }
        n = (n << 7) | (ch & 0x7F);

        if ((ch & 0x80) == 0) {
            // 最高位为 0，表示结束
            return n;
        }

        // 最高位为 1，继续读取下一字节
        n++;  // Bitcoin Core 序列化特性：每个后续字节的值增加了1 (canonical encoding)
    }
}

uint64_t DecompressAmount(uint64_t x) {
    // 逻辑源自 src/compressor.cpp -> DecompressAmount
    if (x == 0) {
        return 0;
    }
    x--;
    // 这里的压缩逻辑是：e (exponent) 存储在模 9 的余数中
    int e = x % 9;
    x /= 9;
    uint64_t n = x + 1;

    while (e--) {
        // 安全检查防止溢出 (最大总量 21M BTC = 2.1e15 Sats，远小于 uint64)
        if (n > UINT64_MAX / 10) {
            return 0;  // Should not happen for valid BTC amounts
        }
        n *= 10;
    }
    return n;
}

std::vector<uint8_t> DecompressScript(std::span<const uint8_t>& data) {
    // 1. 读取压缩后的大小/类型代码
    uint64_t size_code = DecodeVarInt(data);
    std::vector<uint8_t> script;

    if (size_code < 6) {
        // 特殊压缩类型
        switch (size_code) {
            case 0x00: {  // P2PKH (20 bytes)
                // Format: OP_DUP OP_HASH160 <20 bytes> OP_EQUALVERIFY OP_CHECKSIG
                if (data.size() < 20) {
                    throw std::runtime_error("DecompressScript: P2PKH underflow");
                }
                script.resize(25);
                script[0] = 0x76;  // OP_DUP
                script[1] = 0xa9;  // OP_HASH160
                script[2] = 0x14;  // Push 20 bytes
                std::memcpy(&script[3], data.data(), 20);
                script[23] = 0x88;  // OP_EQUALVERIFY
                script[24] = 0xac;  // OP_CHECKSIG
                data = data.subspan(20);
                break;
            }
            case 0x01: {  // P2SH (20 bytes)
                // Format: OP_HASH160 <20 bytes> OP_EQUAL
                if (data.size() < 20) {
                    throw std::runtime_error("DecompressScript: P2SH underflow");
                }
                script.resize(23);
                script[0] = 0xa9;  // OP_HASH160
                script[1] = 0x14;  // Push 20 bytes
                std::memcpy(&script[2], data.data(), 20);
                script[22] = 0x87;  // OP_EQUAL
                data = data.subspan(20);
                break;
            }
            case 0x02:
            case 0x03: {  // P2PK (Compressed PubKey 33 bytes)
                // Format: <33 bytes> OP_CHECKSIG
                // Key is compressed, first byte is 0x02 or 0x03 (stored in size_code)
                // We read 32 bytes X-coord
                if (data.size() < 32) {
                    throw std::runtime_error("DecompressScript: P2PK underflow");
                }
                script.resize(35);
                script[0] = 0x21;                // Push 33 bytes
                script[1] = (uint8_t)size_code;  // 0x02 or 0x03
                std::memcpy(&script[2], data.data(), 32);
                script[34] = 0xac;  // OP_CHECKSIG
                data = data.subspan(32);
                break;
            }
            case 0x04:
            case 0x05: {  // P2WPKH or P2WSH
                // Format: OP_0 <20 or 32 bytes>
                size_t hash_len = (size_code == 0x04) ? 20 : 32;
                if (data.size() < hash_len) {
                    throw std::runtime_error("DecompressScript: SegWit underflow");
                }
                script.resize(2 + hash_len);
                script[0] = 0x00;               // OP_0
                script[1] = (uint8_t)hash_len;  // Push len
                std::memcpy(&script[2], data.data(), hash_len);
                data = data.subspan(hash_len);
                break;
            }
        }
    } else {
        // 通用未压缩脚本
        // size_code = length + 6
        size_t len = static_cast<size_t>(size_code) - 6;
        if (data.size() < len) {
            throw std::runtime_error("DecompressScript: Generic underflow");
        }
        script.resize(len);
        std::memcpy(script.data(), data.data(), len);
        data = data.subspan(len);
    }

    return script;
}

}  // namespace btc::etl