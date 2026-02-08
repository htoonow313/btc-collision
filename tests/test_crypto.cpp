#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "crypto/sha256.h"

// [EDU] 这是一个冒烟测试，确保核心库链接正常，且算法结果正确
TEST(CryptoTest, Sha256_Basic) {
    std::string input = "hello";
    uint8_t hash[32];

    // 调用我们的 CUDA/CPU 混合库
    Sha256::hash(reinterpret_cast<const uint8_t*>(input.data()), input.size(), hash);

    // Known hash for "hello": 2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824
    uint8_t expected_first_byte = 0x2c;
    EXPECT_EQ(hash[0], expected_first_byte);
}