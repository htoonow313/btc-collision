#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "state/OSSSync.h"
#include "state/RocksDBAdapter.h"
#include "state/StateEngine.h"

using namespace btc::state;
using ::testing::_;
using ::testing::Invoke;
using ::testing::NiceMock;
using ::testing::Return;

// 复用 Mock 类 (如果之前的测试在一个文件里，这里需要重复定义或者放在 header 中)
// 为了独立性，这里重新定义简化的 Mock

class MockRocksDB_Refine : public RocksDBAdapter {
public:
    MockRocksDB_Refine() : RocksDBAdapter("") {
    }
    MOCK_METHOD(bool, open, (), ());
    MOCK_METHOD(void, add_pending_range, (const WorkRange&), ());
    MOCK_METHOD(std::vector<WorkRange>, get_pending_ranges, (), ());
    MOCK_METHOD(std::vector<WorkRange>, get_synced_ranges, (), ());
    MOCK_METHOD(void, promote_pending_to_synced, (const std::vector<WorkRange>&, const std::string&), ());
};

class MockOSSSync_Refine : public OSSSync {
public:
    MOCK_METHOD(bool, init, (), ());
    MOCK_METHOD(bool, try_lock, (const std::string&, const std::string&, long), ());
    MOCK_METHOD(bool, unlock, (const std::string&), ());
    MOCK_METHOD(std::optional<std::string>, get_object, (const std::string&), ());
    MOCK_METHOD(bool, put_object, (const std::string&, const std::string&), ());
    MOCK_METHOD(bool, rename_object, (const std::string&, const std::string&), ());
    MOCK_METHOD(std::string, get_object_etag, (const std::string&), ());
};

class StateSyncRefineTest : public ::testing::Test {
protected:
    void SetUp() override {
        db_ = std::make_shared<NiceMock<MockRocksDB_Refine>>();
        oss_ = std::make_shared<NiceMock<MockOSSSync_Refine>>();

        ON_CALL(*db_, open()).WillByDefault(Return(true));
        ON_CALL(*oss_, init()).WillByDefault(Return(true));
        ON_CALL(*db_, get_synced_ranges()).WillByDefault(Return(std::vector<WorkRange>{}));

        engine_ = std::make_unique<StateEngine>(db_, oss_);
        engine_->init();
    }

    std::shared_ptr<MockRocksDB_Refine> db_;
    std::shared_ptr<MockOSSSync_Refine> oss_;
    std::unique_ptr<StateEngine> engine_;
};

// 1. 测试远程数据合并到本地内存
TEST_F(StateSyncRefineTest, RemoteMergeToLocal) {
    // 准备数据
    WorkRange local_r;
    local_r.start = uint256_t::from_hex("0000000000000000000000000000000000000000000000000000000000000001");
    local_r.count = 100;

    WorkRange remote_r1;
    remote_r1.start = uint256_t::from_hex("0000000000000000000000000000000000000000000000000000000000000002");
    remote_r1.count = 100;

    WorkRange remote_r2;
    remote_r2.start = uint256_t::from_hex("0000000000000000000000000000000000000000000000000000000000000003");
    remote_r2.count = 100;

    // 构造 Remote JSON
    nlohmann::json j_remote = nlohmann::json::array();
    j_remote.push_back(remote_r1.to_json());
    j_remote.push_back(remote_r2.to_json());
    std::string remote_str = j_remote.dump();

    // 设定 Mock 行为
    // 1. 本地有一个 Pending
    EXPECT_CALL(*db_, get_pending_ranges()).WillRepeatedly(Return(std::vector<WorkRange>{local_r}));

    // 2. 加锁成功
    EXPECT_CALL(*oss_, try_lock(_, _, _)).WillOnce(Return(true));

    // 3. 下载到 Remote JSON
    EXPECT_CALL(*oss_, get_object(_)).WillOnce(Return(std::optional<std::string>(remote_str)));

    // 4. 验证上传的 JSON 包含 3 个元素 (2 Remote + 1 Local)
    EXPECT_CALL(*oss_, put_object(_, _)).WillOnce(Invoke([&](std::string key, std::string content) {
        auto j = nlohmann::json::parse(content);
        EXPECT_EQ(j.size(), 3);
        return true;
    }));

    // 5. 其他必要调用
    EXPECT_CALL(*oss_, rename_object(_, _)).WillOnce(Return(true));
    EXPECT_CALL(*oss_, get_object_etag(_)).WillOnce(Return("etag"));
    EXPECT_CALL(*db_, promote_pending_to_synced(_, _)).Times(1);
    EXPECT_CALL(*oss_, unlock(_)).Times(1);

    // 执行
    // 初始状态：1 (Pending already added to processed_starts_ by commit_range usually,
    // but here in test we didn't call commit_range.
    // Wait, get_pending_ranges returns data from DB.
    // StateEngine load_local_index calls get_pending_ranges.
    // So if get_pending_ranges returns 1 item, init() should have loaded it.
    // Let's verify start state.)

    // 手动模拟 init 加载后的状态 (因为 SetUp 中 get_pending_ranges 默认是空的，这里我们在 Test Body 重新设定了
    // behavior) 为了更真实，我们调用 commit_range 来“产生”这个 pending
    engine_->commit_range(local_r);

    EXPECT_EQ(engine_->get_total_ranges(), 1);  // 只有 Local

    // 执行同步
    int ret = engine_->sync_to_oss();
    EXPECT_EQ(ret, 0);

    // 验证：同步后，内存中应该有 3 个 Range
    EXPECT_EQ(engine_->get_total_ranges(), 3);
}

// 2. 测试远程数据损坏
TEST_F(StateSyncRefineTest, CorruptJsonDoesNotCrash) {
    WorkRange local_r;
    EXPECT_CALL(*db_, get_pending_ranges()).WillRepeatedly(Return(std::vector<WorkRange>{local_r}));

    EXPECT_CALL(*oss_, try_lock(_, _, _)).WillOnce(Return(true));

    // 返回非法 JSON
    EXPECT_CALL(*oss_, get_object(_)).WillOnce(Return(std::optional<std::string>("{invalid_json")));

    // 必须解锁
    EXPECT_CALL(*oss_, unlock(_)).Times(1);

    // 不应上传
    EXPECT_CALL(*oss_, put_object(_, _)).Times(0);

    engine_->commit_range(local_r);

    int ret = engine_->sync_to_oss();
    EXPECT_EQ(ret, 3);  // Error

    // 内存数据不应增加 (除了 Local)
    EXPECT_EQ(engine_->get_total_ranges(), 1);
}

// 3. 测试上传时内存已更新
TEST_F(StateSyncRefineTest, MemoryUpdatedBeforeUpload) {
    WorkRange local_r;
    WorkRange remote_r;
    remote_r.start = uint256_t::from_hex("000000000000000000000000000000000000000000000000000000000000000F");

    nlohmann::json j_arr = nlohmann::json::array();
    j_arr.push_back(remote_r.to_json());

    EXPECT_CALL(*db_, get_pending_ranges()).WillRepeatedly(Return(std::vector<WorkRange>{local_r}));
    EXPECT_CALL(*oss_, try_lock(_, _, _)).WillOnce(Return(true));
    EXPECT_CALL(*oss_, get_object(_)).WillOnce(Return(j_arr.dump()));

    // 在 put_object 被调用时，检查 engine 的状态
    EXPECT_CALL(*oss_, put_object(_, _)).WillOnce(Invoke([&](std::string, std::string) {
        // 此时应该已经合并了
        EXPECT_EQ(engine_->get_total_ranges(), 2);
        return true;
    }));

    EXPECT_CALL(*oss_, rename_object(_, _)).WillOnce(Return(true));
    EXPECT_CALL(*oss_, unlock(_)).Times(1);

    engine_->commit_range(local_r);
    engine_->sync_to_oss();
}