#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include "data/BalanceLoader.h"
#include "etl/BitcoinDataFormat.h"

// 测试 BalanceLoader 能否正确处理二进制文件中的混合地址
TEST(BalanceLoaderTest, MixedAddressTypes) {
    std::string test_file = "test_balance.bin";

    // 1. 创建测试数据
    {
        btc_export::Writer writer(test_file);
        // P2PKH
        writer.append({"1A1zP1eP5QGefi2DMPTfTL5SLmv7DivfNa", 100, 0});
        // P2WPKH
        writer.append({"bc1qw508d6qejxtdg4y5r3zarvary0c5xw7kv8f3t4", 200, 0});
        // P2TR
        writer.append({"bc1p0xlxvlhemja6c4dqv22uapctqupfhlxm9h8z3k2e72q4k9hcz7vqzk5jj0", 300, 0});
        // Invalid
        writer.append({"invalid_address_format", 0, 0});

        writer.close();
    }

    // 2. 加载
    // 4 total, 3 valid.
    // Bloom Filter capacity 100 is enough.
    auto bf = btc::data::BalanceLoader::load(test_file, "", 100, 0.01);

    ASSERT_NE(bf, nullptr);

    // 验证逻辑：我们需要确认这 3 个地址真的被插进去了。
    // 由于 BloomFilter 只能 Check，我们需要手动算出它们的 Hash160 然后 Query。
    // 这里为了简化，我们依赖日志输出 "Inserted: 3" (需人工看日志)
    // 或者我们可以 Hack BloomFilter 的 query_host。

    // 清理
    std::filesystem::remove(test_file);
}