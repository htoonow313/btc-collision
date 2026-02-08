#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

#include "common/Config.h"
#include "common/Logger.h"
#include "state/OSSSync.h"

// 测试夹具：负责初始化 Config 和 OSSSync
class OSSTest : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        // 加载配置文件（假设运行在 build 目录，config 在上级）
        // 为了保证测试独立性，建议确保 config.toml.example 存在或使用 mock
        // 这里尝试加载真实配置，如果没配 OSS，则跳过所有测试
        g_config = AppConfig::load("../config.example.toml");

        // 强制开启 OSS 配置 (如果环境中设置了 ENV)
        if (g_config.oss.access_key.empty()) {
            // 尝试从环境变量兜底 (CI/CD 环境)
            if (const char* ak = std::getenv("BTC_OSS_AK")) {
                g_config.oss.access_key = ak;
            }
            if (const char* sk = std::getenv("BTC_OSS_SK")) {
                g_config.oss.secret_key = sk;
            }
        }

        // 初始化日志，避免空指针
        btc::log::init("logs_test", true);
    }

    void SetUp() override {
        if (g_config.oss.access_key.empty()) {
            GTEST_SKIP() << "Skipping OSS tests: No credentials found.";
        }

        oss_ = std::make_unique<btc::state::OSSSync>();
        ASSERT_TRUE(oss_->init()) << "Failed to init OSS client";

        // 使用独立的前缀，避免污染生产数据
        test_prefix_ = "test_run_" + std::to_string(std::time(nullptr)) + "/";
    }

    void TearDown() override {
        // 清理测试产生的文件 (Optional, cost time)
        // 实际工程中可能保留以便 Debug，或者起一个 cleanup 线程
    }

    std::unique_ptr<btc::state::OSSSync> oss_;
    std::string test_prefix_;
};

// 1. 基础 IO 测试
TEST_F(OSSTest, BasicLifecycle) {
    std::string key = test_prefix_ + "basic.txt";
    std::string content = "Hello OSS World";

    // Put
    EXPECT_TRUE(oss_->put_object(key, content));

    // Exists
    EXPECT_TRUE(oss_->object_exists(key));

    // Get
    auto res = oss_->get_object(key);
    ASSERT_TRUE(res.has_value());
    EXPECT_EQ(res.value(), content);

    // Delete
    EXPECT_TRUE(oss_->delete_object(key));
    EXPECT_FALSE(oss_->object_exists(key));
}

// 2. 锁机制 - 获取成功
TEST_F(OSSTest, LockAcquireSuccess) {
    std::string key = test_prefix_ + "lock_success.lock";

    // 确保没有锁
    oss_->delete_object(key);

    EXPECT_TRUE(oss_->try_lock(key, "worker_1", 60));
    EXPECT_TRUE(oss_->object_exists(key));

    // 验证内容
    auto res = oss_->get_object(key);
    EXPECT_EQ(res.value(), "worker_1");
}

// 3. 锁机制 - 竞争失败
TEST_F(OSSTest, LockContentionFail) {
    std::string key = test_prefix_ + "lock_contention.lock";

    // 先手动放置一个文件，模拟已被锁定
    EXPECT_TRUE(oss_->put_object(key, "existing_owner"));

    // 尝试抢占
    EXPECT_FALSE(oss_->try_lock(key, "new_intruder", 60));

    // 验证内容未变
    auto res = oss_->get_object(key);
    EXPECT_EQ(res.value(), "existing_owner");
}

// 4. 解锁测试
TEST_F(OSSTest, Unlock) {
    std::string key = test_prefix_ + "unlock.lock";
    oss_->try_lock(key, "owner", 60);
    EXPECT_TRUE(oss_->object_exists(key));

    EXPECT_TRUE(oss_->unlock(key));
    EXPECT_FALSE(oss_->object_exists(key));
}

// 5. 原子重命名
TEST_F(OSSTest, RenameObject) {
    std::string src = test_prefix_ + "temp.json";
    std::string dest = test_prefix_ + "final.json";
    std::string content = "{\"data\": 123}";

    oss_->put_object(src, content);

    EXPECT_TRUE(oss_->rename_object(src, dest));

    EXPECT_FALSE(oss_->object_exists(src));
    EXPECT_TRUE(oss_->object_exists(dest));

    auto res = oss_->get_object(dest);
    EXPECT_EQ(res.value(), content);
}

// 6. 并发抢锁测试
TEST_F(OSSTest, ConcurrencyLock) {
    std::string key = test_prefix_ + "concurrent.lock";
    oss_->delete_object(key);  // Ensure clean

    int thread_count = 10;
    std::vector<std::thread> threads;
    std::atomic<int> success_count{0};

    auto task = [&](int id) {
        // 让线程稍微错开一点点启动，但仍在并发窗口内
        // 纯网络并发取决于 OSS 响应
        if (oss_->try_lock(key, "thread_" + std::to_string(id), 60)) {
            success_count++;
        }
    };

    for (int i = 0; i < thread_count; ++i) {
        threads.emplace_back(task, i);
    }

    for (auto& t : threads) {
        t.join();
    }

    // 断言：只能有一个成功
    EXPECT_EQ(success_count.load(), 1) << "Only one thread should acquire the lock";
}

// 7. TTL 过期抢占测试
TEST_F(OSSTest, LockTTLPreemption) {
    std::string key = test_prefix_ + "ttl_expired.lock";
    std::string old_owner = "dead_process";
    std::string new_owner = "live_process";

    // 1. 模拟一个旧锁
    oss_->put_object(key, old_owner);

    // 2. 确保它在逻辑上是“旧”的
    // 由于我们无法修改 S3 上的 LastModified 时间，
    // 我们只能通过设置一个极短的 TTL (例如 0 或 1秒) 来模拟过期
    // S3 的时间精度通常是秒级，为了稳妥，我们 sleep 2秒
    std::this_thread::sleep_for(std::chrono::seconds(2));

    // 3. 尝试抢锁 (TTL = 1s, 此时文件已存在 > 2s，应判定为过期)
    EXPECT_TRUE(oss_->try_lock(key, new_owner, 1));

    // 4. 验证锁的内容已变更为新拥有者
    auto res = oss_->get_object(key);
    ASSERT_TRUE(res.has_value());
    EXPECT_EQ(res.value(), new_owner);
}

// 8. TTL 未过期互斥测试
TEST_F(OSSTest, LockActiveNoPreemption) {
    std::string key = test_prefix_ + "ttl_active.lock";
    std::string current_owner = "active_process";
    std::string intruder = "intruder";

    // 1. 模拟一个刚创建的锁
    oss_->put_object(key, current_owner);

    // 2. 立即尝试抢锁 (TTL = 60s, 文件刚创建，肯定未过期)
    EXPECT_FALSE(oss_->try_lock(key, intruder, 60));

    // 3. 验证锁的内容未被修改
    auto res = oss_->get_object(key);
    ASSERT_TRUE(res.has_value());
    EXPECT_EQ(res.value(), current_owner);
}