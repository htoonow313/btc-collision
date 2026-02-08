/**
 * @file test_phase5_kernel_pipeline.cpp
 * @brief Phase 5: 内核逻辑与流水线集成测试
 * @details 验证核心计算内核 (Launcher) 和 整体流水线 (PipelineController)。
 */

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "common/Types.h"
#include "data/BloomFilter.cuh"
#include "device/launcher.h"
#include "etl/Utils.h"
#include "pipeline/PipelineController.h"
#include "state/StateEngine.h"
#include "test_vectors_placeholder.h"

using namespace btc;
using namespace btc::pipeline;
using namespace btc::test::vectors;

// ==========================================
// 1. 内核逻辑白盒测试 (Kernel Logic)
// ==========================================

class KernelLogicTest : public ::testing::Test {
protected:
    void SetUp() override {
        // 必须初始化设备资源 (Secp256k1 Tables, Wordlist)
        init_device();
    }
};

// 测试：已知熵能准确命中 BloomFilter
TEST_F(KernelLogicTest, EntropyToHit_Precision) {
    for (const auto& vec : kernel_vectors) {
        // 1. 准备 BloomFilter，只插入目标 Hash
        // 这是一个极小的 Filter，确保必然命中
        auto bf = std::make_shared<btc::data::BloomFilter>(100, 0.0001);

        std::vector<uint8_t> target_hash = ::hex_to_bytes(vec.expected_p2pkh_hash160);
        bf->insert(target_hash.data());

        // 2. 准备计算任务 Batch
        // 我们的 Kernel 会计算 [start, start + count)
        // 让 batch 直接包含目标熵
        EntropyBatch batch;
        batch.start_entropy = uint256_t::from_hex(vec.entropy_hex);
        batch.count = 10;  // 计算 10 个钱包，目标在第 0 个
        batch.entropy_len = 32;

        // 3. 执行 Kernel
        // 获取参数 (在 CPU 模式下指向 Host 内存，GPU 模式下指向 Device 内存)
        // 注意：如果编译环境是 GPU 但运行环境无 GPU，这里可能需要 fallback logic
        // 但单元测试环境通常配置为 CPU 模式 (USE_CUDA=OFF)
        auto params = bf->get_device_params();

        std::vector<KernelHit> hits;
        WalletKernelOutput debug_out;

        // 调用 Launcher
        launch_compute_kernel_batch(batch, params, hits, debug_out);

        // 4. 验证结果
        ASSERT_GE(hits.size(), 1) << "Should have at least 1 hit for " << vec.description;

        bool found = false;
        for (const auto& hit : hits) {
            // 验证类型 (P2PKH = 0)
            EXPECT_EQ(hit.type, BTC_TYPE_P2PKH);
            // 第 0 个地址 (Derivation path final index)
            EXPECT_EQ(hit.offset, 0);
            // KernelHit.hash160 是 20 bytes array
            std::string hit_hex = bytes_to_hex(hit.hash160, 20);
            // 验证 Hash 是否匹配
            EXPECT_EQ(hit_hex, vec.expected_p2pkh_hash160);
            // 验证熵源记录是否正确
            EXPECT_EQ(hit.seed_entropy.to_hex(), vec.entropy_hex);
            found = true;
        }
        EXPECT_TRUE(found) << "Target hit not found in results";
    }
}

// ==========================================
// 2. 流水线集成测试 (Pipeline Integration)
// ==========================================

class PipelineIntegrationTest : public ::testing::Test {
protected:
    void SetUp() override {
        // 创建临时目录用于 StateEngine DB
        auto temp_path = std::filesystem::temp_directory_path();
        db_path_ = (temp_path / ("btc_integ_" + std::to_string(std::time(nullptr)))).string();

        // 配置全局 Config
        // 重置全局配置，给集成测试一个正常的运行空间
        g_config.entropy.mode = EntropyMode::FIXED;
        // 设置一个安全的、非溢出的起始点
        g_config.entropy.fixed_start_hex = "0000000000000000000000000000000000000000000000000000000000000001";
        // 确保 Assignment 足够大，Batch 足够小，以便能跑完至少一个批次
        g_config.system.assignment_size = 1000;
        g_config.system.batch_size = 10;
        g_config.state.local_db_path = db_path_;
        g_config.oss.enabled = false;  // 关闭 OSS，只测本地逻辑
        g_config.system.gpu_id = 0;
        g_config.system.batch_size = 10;  // 小 Batch 加速测试

        // 1. State Engine
        state_engine_ = std::make_shared<btc::state::StateEngine>();
        ASSERT_TRUE(state_engine_->init());

        // 2. Notifier (Mock or Null)
        // 使用一个真实的 Notifier 但禁用发送，或者 Mock。
        // 这里使用真实对象但配置 enable=false
        WechatConfig wc;
        wc.enabled = false;
        notifier_ = std::make_shared<btc::notification::WechatNotifier>(wc);

        // 3. Controller
        PipelineController::Config p_cfg;
        p_cfg.gpu_id = 0;
        p_cfg.batch_size = 10;

        controller_ = std::make_unique<PipelineController>(state_engine_, notifier_, p_cfg);

        // 4. Bloom Filter (Empty is fine for flow test)
        auto bf = std::make_shared<btc::data::BloomFilter>(1000, 0.01);
        controller_->set_bloom_filter(bf);
    }

    void TearDown() override {
        if (controller_) {
            controller_->stop();
        }
        // 清理 DB
        // StateEngine 析构会释放 DB 指针，但 RocksDBAdapter 需要显式 close 或者等待析构
        // 为了安全删除文件，稍微等待
        state_engine_.reset();
        std::filesystem::remove_all(db_path_);
    }

    std::string db_path_;
    std::shared_ptr<btc::state::StateEngine> state_engine_;
    std::shared_ptr<btc::notification::WechatNotifier> notifier_;
    std::unique_ptr<PipelineController> controller_;
};

TEST_F(PipelineIntegrationTest, FullLifecycleRun) {
    // 记录初始状态
    uint64_t initial_ranges = state_engine_->get_total_keys_covered();

    // 1. 启动流水线
    controller_->start();

    // 2. 运行一段时间 (确保至少处理完一个 Batch)
    // 生产者线程会生成任务 -> 放入 Pool -> 消费者取出 -> 计算 -> 提交状态
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    // 3. 停止流水线
    controller_->stop();

    // 4. 验证副作用
    // StateEngine 中的 Range 数量应该增加了 (表示有任务被处理并 Commit)
    uint64_t final_ranges = state_engine_->get_total_keys_covered();
    EXPECT_GT(final_ranges, initial_ranges) << "Pipeline did not process any ranges";

    // 验证本地 DB 文件是否存在
    EXPECT_TRUE(std::filesystem::exists(db_path_));
}

// 模拟碰撞恢复流程测试
// 这是一个端到端的逻辑验证：如果 Kernel 发现碰撞，ResultProcessor 能否正确写入文件
TEST_F(PipelineIntegrationTest, ResultFileGeneration) {
    // 手动构造一个 Hit，直接推送到 ResultProcessor 的队列中
    // 绕过 GPU 计算部分，单独测试 "后处理" 环节

    // 这里的 controller_ 内部有 ResultProcessor，但它是 private 的。
    // 然而，ResultProcessor 会写 "found.txt"。我们可以检查这个文件。

    // 我们需要一种方式将 Hit 注入进去。
    // PipelineController 没有 public 的 push_hit 接口。
    // 但在集成测试中，我们通常测试 public 接口。

    // 替代方案：
    // 我们实例化一个独立的 ResultProcessor 进行测试，这在 Phase 4 中可能做过了。
    // 但为了这里的集成完整性，我们模拟一次写入。

    auto rp = std::make_shared<btc::pipeline::ResultProcessor>(notifier_, nullptr);
    rp->start();

    KernelHit hit;
    // 使用 Vector 1 的数据
    hit.seed_entropy = uint256_t::from_hex(kernel_vectors[0].entropy_hex);
    hit.offset = 0;
    hit.type = BTC_TYPE_P2PKH;  // P2PKH
    // Hash is mostly for debug, logic re-derives it.

    std::vector<KernelHit> hits = {hit};
    rp->push_hits(hits);

    // 等待处理
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    rp->stop();

    // 验证 found.txt
    std::ifstream ifs("found.txt");
    ASSERT_TRUE(ifs.good());

    std::stringstream buffer;
    buffer << ifs.rdbuf();
    std::string content = buffer.str();

    // 验证文件内容包含目标地址 (24 单词版本)
    // 1KBdbBJRVYffWHWWZ1moECfdVBSEnDpLHi
    EXPECT_NE(content.find("1KBdbBJRVYffWHWWZ1moECfdVBSEnDpLHi"), std::string::npos);
}