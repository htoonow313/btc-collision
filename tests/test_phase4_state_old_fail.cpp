/**
 * @file test_phase4_state.cpp
 * @brief Phase 4: 状态管理与分布式协同测试
 * @details 覆盖 RocksDB 本地持久化原子性、WorkRange 序列化、StateEngine 同步逻辑。
 */

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <string>
#include <vector>

#include "common/Types.h"
#include "state/OSSSync.h"
#include "state/RocksDBAdapter.h"
#include "state/StateEngine.h"
#include "test_vectors_placeholder.h"

using namespace btc;
using namespace btc::state;
using namespace btc::test::vectors;
using ::testing::_;
using ::testing::Invoke;
using ::testing::NiceMock;
using ::testing::Return;
// ... existing includes ...
#include "state/RocksDBAdapter.h"

// 1. 大数运算测试
TEST(UInt256Test, Arithmetic) {
    uint256_t a = uint256_t::from_hex("0000000000000000000000000000000000000000000000000000000000000010");
    uint256_t b = uint256_t::from_hex("0000000000000000000000000000000000000000000000000000000000000001");

    // Add
    uint256_t sum = a + b;
    EXPECT_EQ(sum.to_hex(), "0000000000000000000000000000000000000000000000000000000000000011");

    // Sub
    uint256_t diff = a - b;
    EXPECT_EQ(diff.to_hex(), "000000000000000000000000000000000000000000000000000000000000000f");

    // Sub (Large)
    // 0x100 - 0x01 = 0xFF
    uint256_t c = uint256_t::from_hex("0000000000000000000000000000000000000000000000000000000000000100");
    uint256_t d = c - b;
    EXPECT_EQ(d.to_hex(), "00000000000000000000000000000000000000000000000000000000000000ff");

    // Comparison
    EXPECT_TRUE(a > b);
    EXPECT_TRUE(b < a);
    EXPECT_TRUE(a == a);
}

// 2. RocksDB Batch 测试
class RocksDBBatchTest : public ::testing::Test {
protected:
    void SetUp() override {
        auto temp_path = std::filesystem::temp_directory_path();
        db_path_ = (temp_path / ("btc_test_batch_" + std::to_string(std::time(nullptr)))).string();
        adapter_ = std::make_unique<btc::state::RocksDBAdapter>(db_path_);
        adapter_->open();
    }
    void TearDown() override {
        adapter_->close();
        std::filesystem::remove_all(db_path_);
    }
    std::string db_path_;
    std::unique_ptr<btc::state::RocksDBAdapter> adapter_;
};

TEST_F(RocksDBBatchTest, ApplyChangeSet) {
    // Initial Insert
    btc::state::DBChangeSet set1;
    WorkRange r1;
    r1.start.v[7] = 10;
    r1.count = 5;
    set1.intervals_to_put.push_back(r1);
    adapter_->apply_change_set(set1);

    auto loaded = adapter_->load_all_intervals();
    EXPECT_EQ(loaded.size(), 1);
    EXPECT_EQ(loaded[0].start.v[7], 10);

    // Merge Operation: Delete [10,15), Add [10, 20)
    btc::state::DBChangeSet set2;
    set2.intervals_to_remove.push_back(r1.start);

    WorkRange r2;
    r2.start.v[7] = 10;
    r2.count = 10;
    set2.intervals_to_put.push_back(r2);
    set2.meta_updates.push_back({"test_meta", "updated"});

    adapter_->apply_change_set(set2);

    loaded = adapter_->load_all_intervals();
    EXPECT_EQ(loaded.size(), 1);
    EXPECT_EQ(loaded[0].count, 10);
    EXPECT_EQ(adapter_->get_meta("test_meta"), "updated");
}