/**
 * @file WechatNotifier.h
 * @brief 企业微信通知客户端
 * @details 
 * 封装企业微信应用消息 API。
 * 特性：
 * 1. 自动管理 Access Token (缓存+过期刷新)。
 * 2. 异步发送 (Detach Thread)，不阻塞主业务。
 * 3. 支持两个通道：Status (普通汇报) 和 Alert (高危报警)。
 *
 * @author htoonow
 */

#pragma once
#include <chrono>
#include <mutex>
#include <string>

#include "common/Config.h"

namespace btc::notification {

enum class Channel {
    STATUS,  ///< 状态汇报通道 (Low Priority)
    ALERT    ///< 碰撞报警通道 (High Priority)
};

/**
 * @brief Token 缓存结构
 */
struct TokenCache {
    std::string access_token;
    std::chrono::steady_clock::time_point expire_time;
};

class WechatNotifier {
public:
    explicit WechatNotifier(const WechatConfig& config);
    virtual ~WechatNotifier();

    /**
     * @brief 异步发送文本消息
     * @details 启动一个 detach 线程执行网络请求。
     * @param channel 发送通道
     * @param message 消息内容
     */
    virtual void send(Channel channel, const std::string& message);

protected:
    WechatConfig config_;

    // 两个通道的 Token 独立缓存
    TokenCache status_token_;
    TokenCache alert_token_;
    std::mutex token_mutex_;  ///< 保护 Token 刷新逻辑

    /**
     * @brief 获取有效 Token
     * @details 如果本地 Token 不存在或已过期，则发起 HTTP 请求刷新。
     */
    std::string get_valid_token(Channel channel);

    // [Refactored] 拆分为 GET 和 POST，方便 Mock 测试和逻辑复用

    /**
     * @brief 执行 HTTP GET
     * @return 响应体字符串
     */
    virtual std::string perform_http_get(const std::string& url);

    /**
     * @brief 执行 HTTP POST
     * @details 用于发送消息 Payload
     */
    virtual void perform_http_post(const std::string& url, const std::string& json_body);
};

}  // namespace btc::notification