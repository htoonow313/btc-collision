/**
 * @file WechatNotifier.cpp
 * @brief 企业微信通知客户端实现
 * @details 使用 libcurl 执行 HTTP 请求。
 */

#include "notification/WechatNotifier.h"

#include <curl/curl.h>

#include <iostream>
#include <nlohmann/json.hpp>
#include <thread>

#include "common/LoggerDual.h"

namespace btc::notification {

// Curl 写入回调 (Buffer -> String)
static size_t write_string_cb(void* contents, size_t size, size_t nmemb, std::string* s) {
    size_t newLength = size * nmemb;
    try {
        s->append((char*)contents, newLength);
    } catch (...) {
        return 0;
    }
    return newLength;
}

WechatNotifier::WechatNotifier(const WechatConfig& config) : config_(config) {
    // 全局初始化 Curl (非线程安全，应在主线程早期调用，这里假定单例或已初始化)
    curl_global_init(CURL_GLOBAL_ALL);
}

WechatNotifier::~WechatNotifier() {
    curl_global_cleanup();
}

void WechatNotifier::send(Channel channel, const std::string& message) {
    if (!config_.enabled) {
        LOG_DEBUG("wechat notifier disabled, msg: %s", message.c_str());
        return;
    }

    // 1. 异步执行，防止网络阻塞主计算流水线
    std::thread([this, channel, message]() {
        try {
            // 2. 获取 Token (可能会触发 HTTP GET)
            std::string token = this->get_valid_token(channel);
            if (token.empty()) {
                LOG_WARN("Wechat: Failed to get access token.");
                return;
            }

            // 3. 准备参数
            const auto& app_conf = (channel == Channel::STATUS) ? config_.status_app : config_.alert_app;

            // 4. 构造应用消息 JSON
            nlohmann::json j;
            j["touser"] = app_conf.to_user;
            j["msgtype"] = "text";
            j["agentid"] = app_conf.agent_id;
            j["text"]["content"] = message;
            // j["safe"] = 0;

            std::string url = "https://qyapi.weixin.qq.com/cgi-bin/message/send?access_token=" + token;

            // 5. 发送
            this->perform_http_post(url, j.dump());

        } catch (const std::exception& e) {
            LOG_ERROR("Wechat send exception: %s", e.what());
        }
    }).detach();
}

std::string WechatNotifier::get_valid_token(Channel channel) {
    std::lock_guard<std::mutex> lock(token_mutex_);

    TokenCache& cache = (channel == Channel::STATUS) ? status_token_ : alert_token_;
    const auto& app_conf = (channel == Channel::STATUS) ? config_.status_app : config_.alert_app;

    auto now = std::chrono::steady_clock::now();

    // 如果 Token 存在且未过期 (预留 200秒 缓冲时间)
    if (!cache.access_token.empty() && now < cache.expire_time) {
        return cache.access_token;
    }

    // 需要刷新 Token
    if (config_.corp_id.empty() || app_conf.secret.empty()) {
        LOG_ERROR("Wechat Config Missing: CorpID or Secret is empty.");
        return "";
    }

    std::string url =
        "https://qyapi.weixin.qq.com/cgi-bin/gettoken?corpid=" + config_.corp_id + "&corpsecret=" + app_conf.secret;

    std::string resp = perform_http_get(url);
    if (resp.empty()) {
        return "";
    }

    try {
        auto j = nlohmann::json::parse(resp);
        if (j.contains("errcode") && j["errcode"].get<int>() != 0) {
            LOG_ERROR("Wechat Token Error: %s", resp.c_str());
            return "";
        }

        std::string token = j["access_token"];
        int expires_in = j["expires_in"];  // 通常 7200秒

        cache.access_token = token;
        // 设置过期时间：当前时间 + 有效期 - 200秒缓冲
        cache.expire_time = now + std::chrono::seconds(expires_in - 200);

        LOG_INFO("Wechat Token Refreshed for Channel %d. Token: %s, Expires in %ds", (int)channel, token.c_str(),
                 expires_in);

        return token;
    } catch (const std::exception& e) {
        LOG_ERROR("Parse Token Failed: %s", e.what());
        return "";
    }
}

std::string WechatNotifier::perform_http_get(const std::string& url) {
    CURL* curl = curl_easy_init();
    std::string response;
    if (curl) {
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_string_cb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
        // SSL Verify (开发环境可选关闭，生产环境建议开启)
        // curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);

        CURLcode res = curl_easy_perform(curl);
        if (res != CURLE_OK) {
            LOG_WARN("HTTP GET Failed: %s", curl_easy_strerror(res));
        }
        curl_easy_cleanup(curl);
    }
    return response;
}

void WechatNotifier::perform_http_post(const std::string& url, const std::string& json_body) {
    LOG_WARN("HTTP POST body: %s", json_body.c_str());
    CURL* curl = curl_easy_init();
    if (curl) {
        struct curl_slist* headers = NULL;
        headers = curl_slist_append(headers, "Content-Type: application/json");

        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json_body.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);

        // 捕获响应，虽然我们通常不处理成功的响应体
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_string_cb);
        std::string dummy;
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &dummy);

        // SSL
        // curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
        // curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);

        LOG_WARN("[Checking] About to perform...");
        CURLcode res = curl_easy_perform(curl);
        if (res != CURLE_OK) {
            LOG_WARN("HTTP POST Failed: %s", curl_easy_strerror(res));
        } else {
            // Optional: Check dummy for errcode from WeChat response
            LOG_WARN("Wechat Response: %s", dummy.c_str());
        }

        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
    } else {
        LOG_WARN("curl init fail");
    }
}

}  // namespace btc::notification