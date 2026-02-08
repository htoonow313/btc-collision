/**
 * @file test_hd_performance.cpp
 * @brief 验证重构后的 HDWallet 性能与 Checksum 逻辑
 */

#include <gtest/gtest.h>

#include "bip/address.h"
#include "bip/hd_wallet.h"
#include "common/LoggerDual.h"
#include "common/Types.h"
#include "test_vectors_placeholder.h"

using namespace btc::bip;
using namespace btc::test::vectors;

// 模拟布隆过滤器算子
struct MockFunctor {
    int hit_count = 0;
    HOST_DEVICE void operator()(const uint8_t* hash160, int idx, int type) {
        // Do nothing
    }
};

TEST(HDPerformance, Checksum_And_Consistency) {
    secp256k1::init();
    uint8_t seed[64];
    HDWallet::mnemonic_to_seed(MNEMONIC_GOLDEN.c_str(), MNEMONIC_GOLDEN.length(), seed);
    LOG_HEX_INFO("seed key hex: ", seed, 64);

    uint256_t master_priv, master_chain;
    HDWallet::get_master_key(seed, master_priv, master_chain);

    WalletKernelOutput output;
    MockFunctor func;

    // 执行批量派生 (100个)
    HDWallet::derive_batch_and_verify(master_priv, master_chain, 100, &output, func);

    // 验证 P2PKH 校验和不为 0
    bool all_zero = true;
    for (int i = 0; i < 33; ++i) {
        if (output.p2pkh_checksum[i] != 0) {
            all_zero = false;
        }
    }
    EXPECT_FALSE(all_zero);

    // 验证第一个地址是否与 test_vectors_placeholder.h 匹配
    std::string addr = AddressFactory::pubkey_to_p2pkh(output.p2pkh_first);
    EXPECT_EQ(addr, derivation_golden_vectors[0].expected_address);

    std::string addr_segwit = AddressFactory::pubkey_to_p2wpkh(output.segwit_first);
    EXPECT_EQ(addr_segwit, derivation_golden_vectors[1].expected_address);
}