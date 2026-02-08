/**
 * @file ScriptToAddress.cpp
 * @brief 脚本转换实现
 */

#include "etl/ScriptToAddress.h"

#include <cstring>
#include <vector>

#include "bip/encoding.h"  // base58_encode_check, bech32_encode
#include "crypto/ripemd160.h"
#include "crypto/sha256.h"  // Hash计算

namespace btc::etl {

// 内部辅助：计算 Hash160 (RIPEMD160(SHA256(data)))
static void calc_hash160(const uint8_t* data, size_t len, uint8_t* out) {
    uint8_t sha[32];
    Sha256::hash(data, len, sha);
    Ripemd160::hash(sha, 32, out);
}

std::string ScriptToAddress(std::span<const uint8_t> script) {
    if (script.empty()) {
        return "";
    }

    // 1. P2PKH (Legacy)
    // 格式: OP_DUP(0x76) OP_HASH160(0xa9) <20-bytes-hash> OP_EQUALVERIFY(0x88) OP_CHECKSIG(0xac)
    if (script.size() == 25 && script[0] == 0x76 && script[1] == 0xa9 && script[2] == 0x14 && script[23] == 0x88 &&
        script[24] == 0xac) {
        return btc::bip::base58_encode_check(0x00, script.data() + 3, 20);
    }

    // 2. P2SH (Legacy)
    // 格式: OP_HASH160(0xa9) <20-bytes-hash> OP_EQUAL(0x87)
    if (script.size() == 23 && script[0] == 0xa9 && script[1] == 0x14 && script[22] == 0x87) {
        return btc::bip::base58_encode_check(0x05, script.data() + 2, 20);
    }

    // 3. SegWit (v0)
    // 格式: OP_0(0x00) <length> <data>
    if (script.size() >= 4 && script[0] == 0x00) {
        uint8_t len = script[1];
        // P2WPKH: 00 14 [20-byte-hash]
        if (len == 0x14 && script.size() == 22) {
            return btc::bip::bech32_encode("bc", 0, script.data() + 2, 20);
        }
        // P2WSH: 00 20 [32-byte-hash]
        if (len == 0x20 && script.size() == 34) {
            return btc::bip::bech32_encode("bc", 0, script.data() + 2, 32);
        }
    }

    // 4. Taproot (v1, OP_1)
    // 格式: OP_1(0x51) <32-byte-pubkey> (Length is implicit 0x20 usually, but script format is OP_1 PUSH_32 <32-bytes>)
    // Hex: 51 20 [32-byte-pubkey]
    if (script.size() == 34 && script[0] == 0x51 && script[1] == 0x20) {
        return btc::bip::bech32_encode("bc", 1, script.data() + 2, 32);
    }

    // 5. P2PK (Pay to PubKey - Very Old)
    // 格式: <pubkey> OP_CHECKSIG(0xac)
    if (script.size() >= 34 && script.back() == 0xac) {
        const uint8_t* pubkey = nullptr;
        size_t pk_len = 0;

        // 0x41 = Push 65 bytes (Uncompressed)
        if (script[0] == 0x41 && script.size() == 67) {
            pubkey = script.data() + 1;
            pk_len = 65;
        }
        // 0x21 = Push 33 bytes (Compressed)
        else if (script[0] == 0x21 && script.size() == 35) {
            pubkey = script.data() + 1;
            pk_len = 33;
        }

        if (pubkey) {
            // P2PK 转换为 P2PKH 地址显示
            uint8_t h160[20];
            calc_hash160(pubkey, pk_len, h160);
            return btc::bip::base58_encode_check(0x00, h160, 20);
        }
    }

    return "";
}

}  // namespace btc::etl