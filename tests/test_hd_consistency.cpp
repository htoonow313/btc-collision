/**
 * @file test_hd_consistency.cpp
 * @brief 验证 HD 钱包不同派生路径的逻辑一致性
 */

#include <gtest/gtest.h>

#include "bip/address.h"
#include "bip/hd_wallet.h"
#include "test_vectors_placeholder.h"

using namespace btc::bip;
using namespace btc::test::vectors;

// 模拟算子，记录派生结果用于对比
struct CaptureFunctor {
    uint8_t last_hash[20];
    HOST_DEVICE void operator()(const uint8_t* h160, int idx, int type) {
        if (idx == 0) {  // 只记录第一个
            for (int i = 0; i < 20; ++i) {
                last_hash[i] = h160[i];
            }
        }
    }
};

// TEST(HDConsistency, Factory_vs_Batch) {
//     secp256k1::init();

//     // 1. 获取 Master Key
//     uint8_t seed[64];
//     HDWallet::mnemonic_to_seed(MNEMONIC_GOLDEN.c_str(), MNEMONIC_GOLDEN.length(), seed);
//     uint256_t m_priv, m_chain;
//     HDWallet::get_master_key(seed, m_priv, m_chain);

//     // 2. 路径派生 m/86'/0'/0'/0 (Taproot)
//     uint256_t k = m_priv; uint256_t c = m_chain;
//     uint32_t path[] = {86|HARDENED_OFFSET, 0|HARDENED_OFFSET, 0|HARDENED_OFFSET, 0};
//     HDWallet::derive_from_path(k, c, path, 4);

//     // 3. 使用 AddressFactory 派生 index 0 的地址
//     uint256_t k0 = k; uint256_t c0 = c;
//     HDWallet::derive_child(k0, c0, 0, false);
//     std::string addr_factory = AddressFactory::to_p2tr(k0);

//     // 4. 使用 HDWallet::derive_batch 派生
//     WalletKernelOutput out;
//     CaptureFunctor func;
//     HDWallet::derive_batch_and_verify(m_priv, m_chain, 1, &out, func);

//     // 5. 最终验证：批量派生出的第一个地址 Pubkey 经过编码后应等于 Factory 结果
//     std::string addr_batch = AddressFactory::xonly_pubkey_to_p2tr(out.taproot_first);

//     EXPECT_EQ(addr_factory, addr_batch);
//     EXPECT_EQ(addr_batch, derivation_golden_vectors[2].expected_address);
// }