/**
 * @file test_vectors_sanity.cpp
 * @brief 验证测试向量头文件的基本结构和数据格式
 */

#include <gtest/gtest.h>

#include <algorithm>

#include "tests/test_vectors_placeholder.h"

using namespace btc::test::vectors;

// 辅助：检查是否是有效的 Hex 字符串
static bool is_hex(const std::string& str) {
    if (str.empty()) {
        return false;  // 我们假设测试向量不为空
    }
    return std::all_of(str.begin(), str.end(), [](unsigned char c) {
        return std::isxdigit(c);
    });
}

TEST(VectorSanity, HashVectors) {
    ASSERT_FALSE(sha256_vectors.empty());
    for (const auto& v : sha256_vectors) {
        // SHA256 output must be 64 hex chars (32 bytes)
        EXPECT_EQ(v.expected_sha256.length(), 64);
        EXPECT_TRUE(is_hex(v.expected_sha256));

        // RIPEMD160 output must be 40 hex chars (20 bytes)
        EXPECT_EQ(v.expected_ripemd160.length(), 40);
        EXPECT_TRUE(is_hex(v.expected_ripemd160));
    }
}

TEST(VectorSanity, Bip39Vectors) {
    ASSERT_FALSE(bip39_vectors.empty());
    for (const auto& v : bip39_vectors) {
        // Entropy (12 words) -> 128 bits -> 16 bytes -> 32 hex chars
        EXPECT_EQ(v.entropy_hex.length(), 32);

        // Seed -> 512 bits -> 64 bytes -> 128 hex chars
        EXPECT_EQ(v.expected_seed_hex.length(), 128);
        EXPECT_TRUE(is_hex(v.expected_seed_hex));
    }
}

TEST(VectorSanity, DerivationVectors) {
    ASSERT_FALSE(derivation_vectors.empty());
    for (const auto& v : derivation_vectors) {
        EXPECT_TRUE(v.path_len > 0);
        EXPECT_TRUE(v.path_len <= 10);

        // 检查是否有未填充的占位符
        if (v.expected_address.find("PLACEHOLDER") != std::string::npos) {
            SUCCEED() << "Warning: Found placeholder in address, needs update.";
        } else {
            // 如果填了地址，验证基本前缀
            if (v.address_type == 0) {
                EXPECT_EQ(v.expected_address[0], '1');
            }
            if (v.address_type == 1) {
                EXPECT_EQ(v.expected_address.substr(0, 4), "bc1q");
            }
            if (v.address_type == 2) {
                EXPECT_EQ(v.expected_address.substr(0, 4), "bc1p");
            }
        }
    }
}