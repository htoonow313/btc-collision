/**
 * @file test_etl_parser.cpp
 * @brief ETL 核心解析逻辑单元测试
 * @details 覆盖：解密、VarInt读取、流式哈希、地址派生、区块头解析。
 */

#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

#include "crypto/sha256.h"  // 用于验证流式哈希
#include "etl/BlockParser.h"
#include "etl/Utils.h"

using namespace btc::parser;
using namespace btc::utils;

// ==========================================
// 1. 基础解密逻辑测试
// ==========================================
TEST(ETLParser, DecryptSpan_ZeroOffset) {
    std::vector<uint8_t> data(16, 0);
    // XOR Key = {0xA4, 0x01, 0x76, 0x50, 0xBF, 0x4D, 0x6F, 0xBE}
    std::vector<uint8_t> expected_cipher = {0xA4, 0x01, 0x76, 0x50, 0xBF, 0x4D, 0x6F, 0xBE,
                                            0xA4, 0x01, 0x76, 0x50, 0xBF, 0x4D, 0x6F, 0xBE};

    // Encrypt (XOR)
    BlockParser::decrypt_span(data, 0);
    EXPECT_EQ(data, expected_cipher);

    // Decrypt (XOR again) -> Plaintext
    BlockParser::decrypt_span(data, 0);
    std::vector<uint8_t> zeros(16, 0);
    EXPECT_EQ(data, zeros);
}

TEST(ETLParser, DecryptSpan_WithOffset) {
    // Offset 1 means data[0] is XORed with KEY[1] (0x01)
    std::vector<uint8_t> data(1, 0);
    BlockParser::decrypt_span(data, 1);
    EXPECT_EQ(data[0], 0x01);
}

// ==========================================
// 2. SpanReader & VarInt 测试
// ==========================================
TEST(ETLUtils, SpanReader_VarInt) {
    // Case A: 1 byte (< 0xFD) -> 100
    std::vector<uint8_t> d1 = {100};
    SpanReader r1(d1);
    EXPECT_EQ(r1.read_varint(), 100);

    // Case B: 3 bytes (0xFD + 2 bytes) -> 500 (0x01F4 -> LE: F4 01)
    std::vector<uint8_t> d2 = {0xFD, 0xF4, 0x01};
    SpanReader r2(d2);
    EXPECT_EQ(r2.read_varint(), 500);

    // Case C: 5 bytes (0xFE + 4 bytes) -> 100000 (0x186A0 -> LE: A0 86 01 00)
    std::vector<uint8_t> d3 = {0xFE, 0xA0, 0x86, 0x01, 0x00};
    SpanReader r3(d3);
    EXPECT_EQ(r3.read_varint(), 100000);
}

TEST(ETLUtils, SpanReader_HashSideEffect) {
    // 测试读取的同时进行 Hash 更新
    std::vector<uint8_t> data = {0x01, 0x02, 0x03};  // read 1, 2, 3 sequentially
    SpanReader r(data);

    Sha256 hasher;
    hasher.init();

    // Read byte 1
    uint64_t v1 = r.read_varint_and_hash_size(&hasher);
    EXPECT_EQ(v1, 1);

    // Read byte 2
    uint64_t v2 = r.read_varint_and_hash_size(&hasher);
    EXPECT_EQ(v2, 2);

    // Read byte 3
    uint64_t v3 = r.read_varint_and_hash_size(&hasher);
    EXPECT_EQ(v3, 3);

    // Finalize
    uint8_t digest[32];
    hasher.final(digest);

    // Expected: SHA256(01 02 03)
    // 039058c6f2c0cb492c533b0a4d14ef77cc0f78abccced5287d84a1a2011cfb81
    EXPECT_EQ(digest[0], 0x03);
    EXPECT_EQ(digest[31], 0x81);
}

// ==========================================
// 3. 地址派生测试 (Script -> Address)
// ==========================================
// 这部分测试验证 src/etl/BlockParser.cpp 中的 derive_address
// 以及底层 src/etl/Crypto.cpp 是否正确调用了 src/crypto 库

TEST(ETLParser, DeriveAddress_P2PKH) {
    // Script: OP_DUP OP_HASH160 <20-byte-hash> OP_EQUALVERIFY OP_CHECKSIG
    // Hex: 76 a9 14 [20 bytes] 88 ac
    std::vector<uint8_t> script;
    script.push_back(0x76);
    script.push_back(0xa9);
    script.push_back(0x14);
    // Fake Hash160 (20 bytes of 0x11)
    for (int i = 0; i < 20; ++i) {
        script.push_back(0x11);
    }
    script.push_back(0x88);
    script.push_back(0xac);

    std::string addr = BlockParser::derive_address(script);
    // P2PKH start with '1'
    EXPECT_EQ(addr[0], '1');
    // Base58Check(0x00 + 20bytes)
    // 001111... -> 12c6DSiU4Rq3P4ZxziKxzrL5LmM (Example format)
    EXPECT_FALSE(addr.empty());
    EXPECT_NE(addr, "empty_script");
}

TEST(ETLParser, DeriveAddress_P2SH) {
    // Script: OP_HASH160 <20-byte-hash> OP_EQUAL
    // Hex: a9 14 [20 bytes] 87
    std::vector<uint8_t> script;
    script.push_back(0xa9);
    script.push_back(0x14);
    for (int i = 0; i < 20; ++i) {
        script.push_back(0x22);
    }
    script.push_back(0x87);

    std::string addr = BlockParser::derive_address(script);
    // P2SH start with '3'
    EXPECT_EQ(addr[0], '3');
}

TEST(ETLParser, DeriveAddress_SegWit_V0) {
    // Script: 00 14 [20 bytes] (P2WPKH)
    std::vector<uint8_t> script;
    script.push_back(0x00);
    script.push_back(0x14);
    for (int i = 0; i < 20; ++i) {
        script.push_back(0x33);
    }

    std::string addr = BlockParser::derive_address(script);
    // Bech32 start with 'bc1q' for v0
    EXPECT_EQ(addr.substr(0, 4), "bc1q");
}

// ==========================================
// 4. 区块头解析测试 (Parse Header)
// ==========================================
TEST(ETLParser, ParseHeader_Mock) {
    // 构造一个 80 字节的 Block Header
    std::vector<uint8_t> header(80, 0);

    // Version (4 bytes)
    header[0] = 1;
    // Prev Hash (32 bytes) - All 0xAA
    for (int i = 4; i < 36; ++i) {
        header[i] = 0xAA;
    }
    // Merkle Root (32 bytes)
    // Time, Bits, Nonce...

    // 为了模拟真实场景，我们必须先对 header 进行“加密” (XOR)，
    // 因为 parse_header_only 内部会执行解密。
    // 由于 decrypt_span 是 XOR 操作，它是对称的 (A ^ K ^ K = A)。
    // 所以我们在 parse 之前调用一次 decrypt_span 即可模拟加密后的数据。
    BlockParser::decrypt_span(header, 0);

    // 解析
    std::array<uint8_t, 32> hash, prev;
    bool res = BlockParser::parse_header_only(header, 0, hash, prev);

    ASSERT_TRUE(res);

    // 验证 Prev Hash 提取是否正确 (注意：parser 内部会进行反转)
    // 原始数据是 0xAA...AA
    // 如果内部进行了反转，结果仍然是 0xAA...AA (全一样的字节反转不变)
    EXPECT_EQ(prev[0], 0xAA);
    EXPECT_EQ(prev[31], 0xAA);

    // 验证 Block Hash 计算 (不为空)
    bool all_zero = true;
    for (auto b : hash) {
        if (b != 0) {
            all_zero = false;
        }
    }
    EXPECT_FALSE(all_zero);
}