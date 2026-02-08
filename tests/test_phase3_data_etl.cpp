/**
 * @file test_phase3_data_etl.cpp
 * @brief Phase 3: 数据结构与 ETL 逻辑测试
 * @details 覆盖 BloomFilter (增删查改) 和 BlockParser (脚本解析)。
 */

#include <gtest/gtest.h>

#include <filesystem>
#include <string>
#include <vector>

#include "common/LoggerDual.h"
#include "common/Types.h"
#include "data/BloomFilter.cuh"
#include "etl/BlockParser.h"
#include "etl/Utils.h"
#include "test_vectors_placeholder.h"

using namespace btc;
using namespace btc::test::vectors;

// ==========================================
// 1. 布隆过滤器测试 (BloomFilter)
// ==========================================

class BloomFilterTest : public ::testing::Test {
protected:
    void SetUp() override {
        // 创建一个小型布隆过滤器 (100 items, 0.01% error)
        // 这样可以确保 k_ > 1，触发多哈希逻辑测试
        // filter_ = std::make_unique<data::BloomFilter>(100, 0.0001);
        filter_ = std::make_unique<data::BloomFilter>(50000000, 0.0001);
    }

    std::unique_ptr<data::BloomFilter> filter_;
};

// 验证 Host Insert 与 Device Query 的一致性
// 这是最核心的测试，确保我们在 CPU 上构建的过滤器在 GPU 上能被正确读取
TEST_F(BloomFilterTest, HostDeviceConsistency) {
    std::vector<uint8_t> h1(20, 0xAA);  // 模拟 Hash A
    std::vector<uint8_t> h2(20, 0xBB);  // 模拟 Hash B (未插入)

    // 1. Host Insert
    filter_->insert(h1.data());

    // 2. 获取参数包 (此时指向 Host 内存)
    auto params = filter_->get_device_params();
    ASSERT_NE(params.bits, nullptr);
    EXPECT_TRUE(params.enabled);

    // 3. 模拟 Device Query (使用 params.query)
    // 应该查到 A
    EXPECT_TRUE(params.query(h1.data()));

    // 应该查不到 B
    EXPECT_FALSE(params.query(h2.data()));
}

// 验证 Hash160 是否可以验证通过
TEST_F(BloomFilterTest, Hash160Verify) {
    std::vector<uint8_t> h1(20, 0xAA);  // 模拟 Hash A
    std::vector<uint8_t> h2(20, 0xBB);  // 模拟 Hash B (未插入)
    std::string hex = "75cdecd4bab9b8428d385d070eefe183378ab828";
    std::vector<uint8_t> hash = ::hex_to_bytes(hex);
    LOG_HEX_INFO("hash160 hex: ", hash.data(), 20);

    // 1. Host Insert
    filter_->insert(hash.data());

    // 2. 获取参数包 (此时指向 Host 内存)
    auto params = filter_->get_device_params();
    ASSERT_NE(params.bits, nullptr);
    EXPECT_TRUE(params.enabled);

    // 3. 模拟 Device Query (使用 params.query)
    // 应该查到 A
    EXPECT_TRUE(params.query(hash.data()));
}

// 验证序列化与反序列化
TEST_F(BloomFilterTest, Serialization) {
    std::vector<uint8_t> h1(20, 0xCC);
    filter_->insert(h1.data());

    std::string path = "test_bloom.dat";

    // Save
    ASSERT_TRUE(filter_->save_to_file(path));

    // Load to new instance
    auto new_filter = std::make_unique<data::BloomFilter>(100, 0.0001);
    ASSERT_TRUE(new_filter->load_from_file(path));

    // Verify using query_host (which internally calls params.query)
    EXPECT_TRUE(new_filter->query_host(h1.data()));

    // Cleanup
    std::filesystem::remove(path);
}

// ==========================================
// 2. 脚本解析与地址派生测试 (BlockParser)
// ==========================================

class BlockParserTest : public ::testing::Test {};

// 遍历标准测试向量
TEST_F(BlockParserTest, DeriveAddress_Vectors) {
    for (const auto& vec : script_vectors) {
        // Hex String -> Bytes
        std::vector<uint8_t> script = ::hex_to_bytes(vec.script_hex);

        // 执行解析
        std::string addr = btc::parser::BlockParser::derive_address(script);

        EXPECT_EQ(addr, vec.expected_address) << "Failed Script Type: " << vec.description;
    }
}

// 边界条件测试
TEST_F(BlockParserTest, DeriveAddress_EdgeCases) {
    // 1. 空脚本
    std::vector<uint8_t> empty;
    EXPECT_EQ(btc::parser::BlockParser::derive_address(empty), "empty_script");

    // 2. 未知类型 (OP_RETURN)
    // 6a 04 deadbeef
    std::vector<uint8_t> op_return = {0x6a, 0x04, 0xde, 0xad, 0xbe, 0xef};
    std::string res = btc::parser::BlockParser::derive_address(op_return);
    EXPECT_TRUE(res.starts_with("unk_"));
}

// P2PK (Pay To PubKey) 测试
// ETL 解析器需要能识别这种古老的交易输出并将其转换为 P2PKH 地址方便检索
TEST_F(BlockParserTest, DeriveAddress_P2PK) {
    // 构造 P2PK 脚本: <33-byte-pubkey> OP_CHECKSIG(ac)
    // 使用 Private Key 1 的公钥 (0279...)
    // 已知其 P2PKH 地址: 1BgGZ9tcN4rm9KBzDn7KprQz87SZ26SAMH

    std::string pubkey_hex = "0279be667ef9dcbbac55a06295ce870b07029bfcdb2dce28d959f2815b16f81798";
    std::vector<uint8_t> pubkey = ::hex_to_bytes(pubkey_hex);

    std::vector<uint8_t> script;
    script.push_back(33);  // PushData op (0x21)
    script.insert(script.end(), pubkey.begin(), pubkey.end());
    script.push_back(0xac);  // OP_CHECKSIG

    std::string addr = btc::parser::BlockParser::derive_address(script);

    EXPECT_EQ(addr, "1BgGZ9tcN4rm9KBzDn7KprQz87SZ26SAMH");
}