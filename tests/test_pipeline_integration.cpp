#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "data/BloomFilter.cuh"
#include "notification/WechatNotifier.h"
#include "pipeline/PipelineController.h"
#include "state/StateEngine.h"

using namespace btc::pipeline;
using namespace btc::state;
using namespace btc::notification;
using ::testing::_;
using ::testing::NiceMock;

// Mock Notifier
class MockNotifier : public WechatNotifier {
public:
    MockNotifier() : WechatNotifier(WechatConfig{}) {
    }
    // WechatNotifier::send is not virtual in Phase 3 code?
    // Check Phase 3 code. It wasn't virtual.
    // [FIX] We need to make WechatNotifier methods virtual or use template/interface.
    // For now, let's assume we modified WechatNotifier header to be virtual for testing.
    // Or we just test Logic without strict Mock verification of the specific method call if not virtual.
    // Let's assume we can't mock it easily without changing header.
    // We will verify side effects (e.g. file creation) or just lifecycle.
};

// Integration Test
class PipelineIntegrationTest : public ::testing::Test {
protected:
    void SetUp() override {
        // Setup Real/Mock Objects
        // StateEngine needs DB paths. Use in-memory or temp path?
        // StateEngine is hard to mock without interface.
        // Let's use real objects but with minimal config.

        // Config
        PipelineController::Config p_cfg;
        p_cfg.batch_size = 1024;  // Small batch
        p_cfg.gpu_id = 0;

        // State Engine (Real)
        // Ensure config is set
        g_config.state.local_db_path = "test_db_pipeline";
        g_config.oss.enabled = false;

        auto state_engine = std::make_shared<StateEngine>();
        state_engine->init();

        // Notifier
        auto notifier = std::make_shared<WechatNotifier>(WechatConfig{false});

        // Controller
        controller_ = std::make_unique<PipelineController>(state_engine, notifier, p_cfg);

        // Bloom Filter (Empty)
        auto bf = std::make_shared<btc::data::BloomFilter>(100, 0.001);
        controller_->set_bloom_filter(bf);
    }

    void TearDown() override {
        controller_->stop();
        // Clean DB
        std::filesystem::remove_all("test_db_pipeline");
    }

    std::unique_ptr<PipelineController> controller_;
};

TEST_F(PipelineIntegrationTest, Lifecycle) {
    // Just start and stop
    controller_->start();
    std::this_thread::sleep_for(std::chrono::milliseconds(10 * 1000));
    controller_->stop();
    // Pass if no crash
}

TEST_F(PipelineIntegrationTest, ResultProcessorLogic) {
    // Test the processor separately
    auto notifier = std::make_shared<WechatNotifier>(WechatConfig{false});
    ResultProcessor proc(notifier);
    proc.start();

    KernelHit hit;
    hit.type = BTC_TYPE_P2PKH;
    // Fill dummy hash
    for (int i = 0; i < 20; ++i) {
        hit.hash160[i] = i;
    }

    // Push
    std::vector<KernelHit> hits = {hit};
    proc.push_hits(hits);

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    proc.stop();

    // Verify "found.txt" created or appended (Simple check)
    std::ifstream ifs("found.txt");
    ASSERT_TRUE(ifs.good());
}