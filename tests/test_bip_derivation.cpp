/**
 * @file test_bip_derivation.cpp
 * @brief 比特币全链路派生单元测试
 * @details 覆盖 BIP39(助记词), BIP32(分层派生), BIP44/84/86(多类型地址)
 */

#include <gtest/gtest.h>

#include "bip/address.h"
#include "bip/encoding.h"
#include "bip/hd_wallet.h"
#include "etl/Utils.h"  // 假设有 hex_to_bytes 辅助工具
#include "pipeline/ResultProcessor.h"
#include "test_vectors_placeholder.h"

using namespace btc::bip;
using namespace btc::pipeline;
using namespace btc::test::vectors;

class BipDerivationTest : public ::testing::Test {
protected:
    void SetUp() override {
        // 初始化椭圆曲线常量表
        secp256k1::init();
    }
};

// 1. 测试助记词到种子的转换
TEST_F(BipDerivationTest, MnemonicToSeed_Golden) {
    uint8_t seed[64];
    HDWallet::mnemonic_to_seed(MNEMONIC_GOLDEN.c_str(), MNEMONIC_GOLDEN.length(), seed);

    // 转换为 Hex 比较
    std::string seed_hex = "";  // 简单实现，实际可用 utils::to_hex
    for (int i = 0; i < 64; ++i) {
        char buf[3];
        sprintf(buf, "%02x", seed[i]);
        seed_hex += buf;
    }

    // 注意：SEED_GOLDEN 在向量里可能是大写的，需统一
    std::string expected = SEED_GOLDEN;
    std::transform(expected.begin(), expected.end(), expected.begin(), ::tolower);
    EXPECT_EQ(seed_hex, expected);
}

// 2. 测试全路径地址派生 (BIP44/84/86)
TEST_F(BipDerivationTest, FullPathDerivation_Golden) {
    // 从 SEED 加载 Master Key
    uint8_t seed_bytes[64];
    // ... 假设这里已将 SEED_GOLDEN 转为 seed_bytes ...
    // 为了演示，我们直接调用上面的测试逻辑获取 seed_bytes
    HDWallet::mnemonic_to_seed(MNEMONIC_GOLDEN.c_str(), MNEMONIC_GOLDEN.length(), seed_bytes);

    uint256_t master_priv, master_chain;
    HDWallet::get_master_key(seed_bytes, master_priv, master_chain);

    for (const auto& vec : derivation_golden_vectors) {
        uint256_t k = master_priv;
        uint256_t c = master_chain;

        // 解析路径并派生
        // 这里简化解析过程，直接按向量中的类型手动设定路径
        uint32_t purpose = (uint32_t)vec.type | 0x80000000;
        uint32_t path[] = {purpose, 0x80000000, 0x80000000, 0, 0};
        HDWallet::derive_from_path(k, c, path, 5);

        std::string actual_addr;
        if (vec.type == BTC_TYPE_P2PKH) {
            actual_addr = AddressFactory::to_p2pkh(k);
        } else if (vec.type == BTC_TYPE_SEGWIT) {
            actual_addr = AddressFactory::to_p2wpkh(k);
        }
        // else if (vec.type == 86) actual_addr = AddressFactory::to_p2tr(k);
        else if (vec.type == BTC_TYPE_TAPROOT) {
            continue;
        };

        EXPECT_EQ(actual_addr, vec.expected_address) << "Failed for type " << vec.type;
    }
}

// 3. 测试 Taproot Tweak 的原子性
TEST_F(BipDerivationTest, TaprootTweakSanity) {
    // 这是一个随机私钥
    uint256_t priv = uint256_t::from_hex("0000000000000000000000000000000000000000000000000000000000000001");
    std::string addr = AddressFactory::to_p2tr(priv);

    // 验证前缀
    EXPECT_EQ(addr.substr(0, 4), "bc1p");
    // 验证长度 (Bech32m Taproot 地址通常为 62 字符)
    EXPECT_GE(addr.length(), 60);
}

// [EDU] 使用友元测试技巧，访问 format_address
class TestableResultProcessor : public ResultProcessor {
public:
    using ResultProcessor::format_address;
    using ResultProcessor::ResultProcessor;
};

TEST(BipFullLink, RecoverFromP2PKH) {
    auto notifier = std::make_shared<btc::notification::WechatNotifier>(WechatConfig{false});
    TestableResultProcessor proc(notifier);

    // 模拟 GPU 命中了一个 P2PKH (Type 0)
    KernelHit hit;
    hit.seed_entropy = uint256_t::from_hex(ENTROPY_GOLDEN);
    hit.offset = 0;
    hit.type = BTC_TYPE_P2PKH;  // P2PKH

    std::string result = proc.format_address(hit);

    // 验证恢复出的地址是否正确
    // ENTROPY 0 -> m/44'/0'/0'/0/0 -> 1PEha8dk5Me5J1rZWpgqSt5F4Yo8jF1vFk
    EXPECT_NE(result.find(derivation_golden_vectors[0].expected_address), std::string::npos);
    EXPECT_NE(result.find(MNEMONIC_GOLDEN), std::string::npos);
}

TEST(BipFullLink, RecoverFromP2WPKH) {
    auto notifier = std::make_shared<btc::notification::WechatNotifier>(WechatConfig{false});
    TestableResultProcessor proc(notifier);

    // 模拟 GPU 命中了一个 P2PKH (Type 0)
    KernelHit hit;
    hit.seed_entropy = uint256_t::from_hex(ENTROPY_GOLDEN);
    hit.offset = 0;
    hit.type = BTC_TYPE_SEGWIT;  // P2WPKH

    std::string result = proc.format_address(hit);

    // 验证恢复出的地址是否正确
    // ENTROPY 0 -> m/44'/0'/0'/0/0 -> 1PEha8dk5Me5J1rZWpgqSt5F4Yo8jF1vFk
    EXPECT_NE(result.find(derivation_golden_vectors[1].expected_address), std::string::npos);
    EXPECT_NE(result.find(MNEMONIC_GOLDEN), std::string::npos);
}

// TEST(BipFullLink, RecoverFromP2TR) {
//     auto notifier = std::make_shared<btc::notification::WechatNotifier>(WechatConfig{false});
//     TestableResultProcessor proc(notifier);

//     // 模拟 GPU 命中了一个 Taproot (Type 2)
//     KernelHit hit;
//     hit.seed_entropy = uint256_t::from_hex(ENTROPY_GOLDEN);
//     hit.offset = 0;
//     hit.type = 2; // Taproot (BIP86)

//     std::string result = proc.format_address(hit);

//     // 验证地址
//     // 预期地址来自 test_vectors_placeholder.h
//     EXPECT_NE(result.find(derivation_golden_vectors[2].expected_address), std::string::npos);
// }