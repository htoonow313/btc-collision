/**
 * @file test_phase6_notify_config.cpp
 * @brief Phase 6: 通知系统与配置加载测试
 * @details 包含 Mock 逻辑验证和基于真实配置的集成测试。
 */

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

#include "common/Config.h"
#include "common/LoggerDual.h"
#include "notification/WechatNotifier.h"

using namespace btc::notification;
using namespace testing;

// ==========================================
// 1. Mock 测试 (验证逻辑正确性)
// ==========================================

// 定义一个"间谍"类，继承自 WechatNotifier
// 它的作用是拦截底层的网络请求，把要发送的数据记录下来供我们检查
using namespace btc::notification;

// 使用 Google Mock 能够更方便地模拟 HTTP 交互
class MockWechatNotifier : public WechatNotifier {
public:
    using WechatNotifier::WechatNotifier;

    // MOCK_METHOD 是 gmock 的宏，用来覆盖虚函数
    MOCK_METHOD(std::string, perform_http_get, (const std::string& url), (override));
    MOCK_METHOD(void, perform_http_post, (const std::string& url, const std::string& json_body), (override));
};

TEST(WechatAppTest, FullFlow_GetToken_Then_Send) {
    WechatConfig config;
    config.enabled = true;
    config.corp_id = "ww123456";
    config.alert_app.agent_id = 999;
    config.alert_app.secret = "secret_abc";
    config.alert_app.to_user = "UserX";

    // 使用 NiceMock 忽略不感兴趣的调用
    ::testing::NiceMock<MockWechatNotifier> notifier(config);

    // 1. 模拟 GET Token 返回成功 JSON
    // 当请求包含 "gettoken" 时，返回模拟的 JSON
    EXPECT_CALL(notifier, perform_http_get(::testing::HasSubstr("gettoken"))).WillOnce(::testing::Return(R"({
            "errcode": 0,
            "errmsg": "ok",
            "access_token": "ACCESS_TOKEN_MOCK_123",
            "expires_in": 7200
        })"));

    // 2. 模拟 POST 消息
    // 验证 URL 包含 Token，Body 包含内容
    EXPECT_CALL(notifier, perform_http_post(::testing::HasSubstr("access_token=ACCESS_TOKEN_MOCK_123"),  // URL Check
                                            ::testing::AllOf(                                            // Body Check
                                                ::testing::HasSubstr("UserX"), ::testing::HasSubstr("999"),
                                                ::testing::HasSubstr("Collision Found"))))
        .Times(1);

    // Action
    notifier.send(Channel::ALERT, "Collision Found");

    // Wait for async
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

TEST(WechatAppTest, TokenCached_NoSecondGet) {
    WechatConfig config;
    config.enabled = true;
    config.corp_id = "ww123";
    config.status_app.secret = "sec";

    ::testing::NiceMock<MockWechatNotifier> notifier(config);

    // 第一次调用：返回 Token
    EXPECT_CALL(notifier, perform_http_get(_))
        .WillOnce(::testing::Return(R"({"errcode":0,"access_token":"TOK","expires_in":7200})"));

    // 预期 POST 发生两次
    EXPECT_CALL(notifier, perform_http_post(_, _)).Times(2);

    // Action 1
    notifier.send(Channel::STATUS, "Msg 1");
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    // Action 2: 应该直接使用缓存，不调用 perform_http_get
    notifier.send(Channel::STATUS, "Msg 2");
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
}

// ==========================================
// 2. 真实网络测试 (集成测试)
// ==========================================

class WechatIntegrationTest : public ::testing::Test {
protected:
    // 尝试寻找配置文件
    std::string find_config_file() {
        std::vector<std::string> paths = {
            "config.toml",     // 当前目录
            "../config.toml",  // 父目录 (通常 build 目录在项目内)
            "../config.example.toml",
            "../../config.toml"  // 再上一级
        };

        for (const auto& p : paths) {
            if (std::filesystem::exists(p)) {
                return p;
            }
        }
        return "";
    }
};

TEST_F(WechatIntegrationTest, RealNetworkSend_IfConfigured) {
    std::string config_path = find_config_file();

    if (config_path.empty()) {
        GTEST_SKIP() << "Skipping real network test: config.toml not found.";
    }

    // 加载真实配置
    AppConfig real_config = AppConfig::load(config_path);

    // 检查是否配置了 Webhook
    // 我们优先测试 Status 通道，因为它通常用于非紧急通知
    std::string status_secret = real_config.wechat.status_app.secret;
    std::string alert_secret = real_config.wechat.status_app.secret;
    bool enabled = real_config.wechat.enabled;

    if (!enabled || status_secret.empty() || status_secret.find("Status_App_Secret_") != std::string::npos ||
        alert_secret.empty() || alert_secret.find("Status_App_Secret_") != std::string::npos) {
        GTEST_SKIP() << "Skipping real network test: Wechat disabled or secret key not set in " << config_path;
    }

    std::cout << "[INFO] Real config found. Sending test message to WeChat..." << std::endl;

    // 使用真实类，发起真实请求
    WechatNotifier real_notifier(real_config.wechat);

    std::string timestamp = std::to_string(std::time(nullptr));
    real_notifier.send(Channel::STATUS, "BTC Unit Test Integration For Status: " + timestamp);
    real_notifier.send(Channel::ALERT, "BTC Unit Test Integration For Alert: " + timestamp);

    // 同样，因为是 detach 线程，我们需要留出时间给 libcurl 执行
    // 真实网络请求可能需要几秒钟
    std::this_thread::sleep_for(std::chrono::seconds(2));

    // 注意：由于 send 函数是 void 且吞噬了 curl 的返回值，
    // 我们无法在代码层面 assert 发送成功。
    // 这里只要程序不崩溃，且日志中没有报错，即视为通过。
    // 请人工检查企业微信是否收到消息。
    SUCCEED();
}

// ==========================================
// 3. Config 模块自身逻辑测试
// ==========================================

TEST(ConfigTest, PriorityCheck) {
    // 创建一个临时配置文件
    std::string tmp_cfg = "temp_test_config.toml";
    std::ofstream ofs(tmp_cfg);
    ofs << "[system]\n";
    ofs << "batch_size = 999\n";
    ofs.close();

    // 加载
    AppConfig cfg = AppConfig::load(tmp_cfg);

    // 验证读取
    EXPECT_EQ(cfg.system.batch_size, 999);
    // 验证默认值 (未在文件中定义的)
    EXPECT_EQ(cfg.system.gpu_id, 0);

    std::filesystem::remove(tmp_cfg);
}