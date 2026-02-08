/**
 * @file test_phase2_bip.cpp
 * @brief Phase 2: 比特币协议标准一致性测试
 * @details 覆盖 Base58, Bech32/Bech32m 编码以及地址工厂的高层逻辑。
 *          数据源自 tests/test_vectors_placeholder.h
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "bip/address.h"
#include "bip/encoding.h"
#include "common/LoggerDual.h"
#include "common/Types.h"
#include "crypto/secp256k1.h"
#include "test_vectors_placeholder.h"

using namespace btc;
using namespace btc::bip;
using namespace btc::test::vectors;

// ==========================================
// 1. 底层编码算法测试 (Encoding)
// ==========================================

class EncodingTest : public ::testing::Test {};

// Base58Check 测试
TEST_F(EncodingTest, Base58_Vectors) {
    for (const auto& vec : base58_vectors) {
        std::vector<uint8_t> payload = hex_to_bytes(vec.hex_payload);

        // 编码
        std::string res = base58_encode_check((uint8_t)vec.version_or_witness_ver, payload.data(), payload.size());

        EXPECT_EQ(res, vec.expected_str) << "Failed Vector: " << vec.description;
    }
}

// Bech32 / Bech32m 测试
TEST_F(EncodingTest, Bech32_Vectors) {
    for (const auto& vec : bech32_vectors) {
        std::vector<uint8_t> program = hex_to_bytes(vec.hex_payload);

        // 编码
        std::string res = bech32_encode(vec.hrp.c_str(), vec.version_or_witness_ver, program.data(), program.size());

        EXPECT_EQ(res, vec.expected_str) << "Failed Vector: " << vec.description;
    }
}

// ==========================================
// 2. 地址工厂集成测试 (Address Factory)
// ==========================================

class AddressFactoryTest : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        secp256k1::init();
    }
};

TEST_F(AddressFactoryTest, PrivateKey_To_Address_Vectors) {
    for (const auto& vec : key_to_address_vectors) {
        uint256_t priv = uint256_t::from_hex(vec.priv_key_hex);

        // 1. P2PKH
        if (!vec.expected_p2pkh.empty()) {
            LOG_INFO("pri key hex: %s", priv.to_hex().c_str());
            EXPECT_EQ(AddressFactory::to_p2pkh(priv), vec.expected_p2pkh) << "P2PKH Failed: " << vec.description;
        }

        // 2. P2WPKH
        if (!vec.expected_p2wpkh.empty()) {
            EXPECT_EQ(AddressFactory::to_p2wpkh(priv), vec.expected_p2wpkh) << "P2WPKH Failed: " << vec.description;
        }

        // 3. P2TR
        // 注意：Private Key 2 的 P2TR 向量可能是占位符，这里加个简单的长度判断跳过无效数据
        if (!vec.expected_p2tr.empty() && vec.expected_p2tr.find("Placeholder") == std::string::npos &&
            vec.expected_p2tr.size() > 50) {
            EXPECT_EQ(AddressFactory::to_p2tr(priv), vec.expected_p2tr) << "P2TR Failed: " << vec.description;
        }
    }
}