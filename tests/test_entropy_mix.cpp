#include <gtest/gtest.h>

#include "common/Config.h"
#include "state/StateEngine.h"

// 简单测试 RNG 初始化和生成
TEST(EntropyMixTest, BasicGeneration) {
    // 设置 Config
    g_config.state.local_db_path = "test_db_entropy";
    g_config.oss.enabled = false;
    g_config.system.entropy_url = "";  // Skip network to keep test fast/offline

    auto engine = std::make_shared<btc::state::StateEngine>();
    ASSERT_TRUE(engine->init());

    auto e1 = engine->get_clean_entropy(100);
    auto e2 = engine->get_clean_entropy(100);

    // 验证非零
    bool all_zero = true;
    for (int i = 0; i < 8; ++i) {
        if (e1.v[i] != 0) {
            all_zero = false;
        }
    }
    EXPECT_FALSE(all_zero);

    // 验证不同
    bool same = true;
    for (int i = 0; i < 8; ++i) {
        if (e1.v[i] != e2.v[i]) {
            same = false;
        }
    }
    EXPECT_FALSE(same);

    // Cleanup
    std::filesystem::remove_all("test_db_entropy");
}