#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "state/OSSSync.h"
#include "state/RocksDBAdapter.h"
#include "state/StateEngine.h"

using namespace btc::state;
using ::testing::_;
using ::testing::NiceMock;
using ::testing::Return;

// --- Mocks ---

class MockRocksDB : public RocksDBAdapter {
public:
    MockRocksDB() : RocksDBAdapter("") {
    }  // Dummy path
    MOCK_METHOD(bool, open, (), ());
    MOCK_METHOD(void, add_pending_range, (const WorkRange&), ());
    MOCK_METHOD(std::vector<WorkRange>, get_pending_ranges, (), ());
    MOCK_METHOD(std::vector<WorkRange>, get_synced_ranges, (), ());
    MOCK_METHOD(void, promote_pending_to_synced, (const std::vector<WorkRange>&, const std::string&), ());
};

class MockOSSSync : public OSSSync {
public:
    MOCK_METHOD(bool, init, (), ());
    MOCK_METHOD(bool, try_lock, (const std::string&, const std::string&, long), ());
    MOCK_METHOD(bool, unlock, (const std::string&), ());
    MOCK_METHOD(std::optional<std::string>, get_object, (const std::string&), ());
    MOCK_METHOD(bool, put_object, (const std::string&, const std::string&), ());
    MOCK_METHOD(bool, rename_object, (const std::string&, const std::string&), ());
    MOCK_METHOD(std::string, get_object_etag, (const std::string&), ());
};

// --- Tests ---

class StateEngineTest : public ::testing::Test {
protected:
    void SetUp() override {
        db_ = std::make_shared<NiceMock<MockRocksDB>>();
        oss_ = std::make_shared<NiceMock<MockOSSSync>>();

        // 默认 DB open 成功
        ON_CALL(*db_, open()).WillByDefault(Return(true));
        // 默认 OSS init 成功
        ON_CALL(*oss_, init()).WillByDefault(Return(true));

        engine_ = std::make_unique<StateEngine>(db_, oss_);
    }

    std::shared_ptr<MockRocksDB> db_;
    std::shared_ptr<MockOSSSync> oss_;
    std::unique_ptr<StateEngine> engine_;
};

// 1. 初始化加载测试
TEST_F(StateEngineTest, InitLoadLocalIndex) {
    WorkRange r1;
    r1.start.v[7] = 1;
    WorkRange r2;
    r2.start.v[7] = 2;

    EXPECT_CALL(*db_, get_synced_ranges()).WillOnce(Return(std::vector<WorkRange>{r1}));
    EXPECT_CALL(*db_, get_pending_ranges()).WillOnce(Return(std::vector<WorkRange>{r2}));

    ASSERT_TRUE(engine_->init());
    EXPECT_EQ(engine_->get_total_ranges(), 2);
}

// 2. 查重逻辑测试 (Logic Only, no mock calls needed for RNG part)
// 这是一个概率测试，我们只验证逻辑路径。
// 我们可以手动插入一个 range，然后 verify get_clean_entropy 不会返回它。
// 但由于 generate_random 是内部私有且不可控的，这里我们主要测试 init 流程。

// 3. Sync: 无 Pending
TEST_F(StateEngineTest, Sync_NoPending) {
    EXPECT_CALL(*db_, get_pending_ranges()).WillOnce(Return(std::vector<WorkRange>{}));
    // 预期：不尝试加锁
    EXPECT_CALL(*oss_, try_lock(_, _, _)).Times(0);

    EXPECT_EQ(engine_->sync_to_oss(), 1);
}

// 4. Sync: 锁失败
TEST_F(StateEngineTest, Sync_LockFail) {
    WorkRange r1;
    EXPECT_CALL(*db_, get_pending_ranges()).WillOnce(Return(std::vector<WorkRange>{r1}));

    // 模拟锁被占用
    EXPECT_CALL(*oss_, try_lock(_, _, _)).WillOnce(Return(false));

    // 预期：不下载，不上传
    EXPECT_CALL(*oss_, get_object(_)).Times(0);

    EXPECT_EQ(engine_->sync_to_oss(), 2);
}

// 5. Sync: 成功路径 (Happy Path)
TEST_F(StateEngineTest, Sync_HappyPath) {
    WorkRange r1;
    std::vector<WorkRange> pending = {r1};

    EXPECT_CALL(*db_, get_pending_ranges()).WillRepeatedly(Return(pending));

    // 1. Lock Success
    EXPECT_CALL(*oss_, try_lock(_, _, _)).WillOnce(Return(true));

    // 2. Get Remote (Empty)
    EXPECT_CALL(*oss_, get_object(_)).WillOnce(Return(std::nullopt));

    // 3. Put Temp
    EXPECT_CALL(*oss_, put_object(_, _)).WillOnce(Return(true));

    // 4. Rename
    EXPECT_CALL(*oss_, rename_object(_, _)).WillOnce(Return(true));

    // 5. Get ETag
    EXPECT_CALL(*oss_, get_object_etag(_)).WillOnce(Return("new_etag"));

    // 6. Promote DB
    EXPECT_CALL(*db_, promote_pending_to_synced(_, "new_etag")).Times(1);

    // 7. Unlock
    EXPECT_CALL(*oss_, unlock(_)).Times(1);

    engine_->init();
    EXPECT_EQ(engine_->sync_to_oss(), 0);
}

// 6. Sync: 网络上传失败
TEST_F(StateEngineTest, Sync_NetworkFail_Upload) {
    WorkRange r1;
    EXPECT_CALL(*db_, get_pending_ranges()).WillRepeatedly(Return(std::vector<WorkRange>{r1}));

    EXPECT_CALL(*oss_, try_lock(_, _, _)).WillOnce(Return(true));
    EXPECT_CALL(*oss_, get_object(_)).WillOnce(Return(std::nullopt));

    // 模拟上传失败
    EXPECT_CALL(*oss_, put_object(_, _)).WillOnce(Return(false));

    // 预期：不 Rename，不 Promote，但必须 Unlock
    EXPECT_CALL(*oss_, rename_object(_, _)).Times(0);
    EXPECT_CALL(*db_, promote_pending_to_synced(_, _)).Times(0);
    EXPECT_CALL(*oss_, unlock(_)).Times(1);

    engine_->init();
    EXPECT_EQ(engine_->sync_to_oss(), 3);
}